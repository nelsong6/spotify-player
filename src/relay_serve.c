// The relay's answers on the session's PC (relay/session.rs's handle and forward). See relay_serve.h.
#include "relay_serve.h"

#include "decl.h"
#include "cast_serve.h"
#include "platform/secret.h"
#include "relay.h"
#include "utils.h"

// The mute's JSON body, as spt_relay_mute writes it.
#define RELAY_MUTE_FIELDS(X)                                                                                           \
    X(string, pc, "pc")                                                                                                \
    X(bool, muted, "muted")
DECL_RECORD(spt_relay_mute_body, RELAY_MUTE_FIELDS);
DECL_DESCRIBE(spt_relay_mute_body, RELAY_MUTE_FIELDS);

struct relay_reply {
    int64_t status;
    struct buf line, body;
    bool has_retry_after; // Spotify's, or the session's own budget's: the PC waits it out
    uint64_t retry_after_s;
};

static void relay_says(struct relay_reply *r, int64_t status, const char *line, str body) {
    r->status = status;
    buf_clear(&r->line);
    buf_put(&r->line, str_from(line));
    buf_clear(&r->body);
    buf_put(&r->body, body);
}

// librespot's Web API call fails with "Response status code: 404 Not Found" when Spotify answered so.
void spt_relay_web_status(str why, int64_t *status, struct buf *line) {
    const str said = STR("Response status code: ");
    size_t at = str_find(why, said);
    if (at < why.len) {
        str rest = str_slice(why, at + said.len, why.len - at - said.len);
        int64_t code = 0;
        size_t digits = 0;
        while (digits < rest.len && digits < 3 && rest.ptr[digits] >= '0' && rest.ptr[digits] <= '9') {
            code = code * 10 + (rest.ptr[digits] - '0');
            digits++;
        }
        if (digits == 3 && code >= 400) {
            size_t end = 0;
            while (end < rest.len && rest.ptr[end] != '\n' && rest.ptr[end] != ':') end++;
            *status = code;
            buf_put(line, str_slice(rest, 0, end));
            return;
        }
    }
    *status = 502;
    buf_put(line, STR("502 Bad Gateway"));
}

static void relay_forward(const struct spt_relay_hooks *h, const struct spt_relay_ask *ask, str endpoint,
                          struct relay_reply *reply) {
    const str json = ask->json.some ? buf_str(&ask->json.value) : (str){0};
    struct error why = {0};
    struct librespot_web_refusal refusal = {0};
    if (h->web(h->ctx, buf_str(&ask->method), endpoint, ask->json.some ? &json : nullptr, &reply->body, &refusal,
               &why) == status_ok) {
        reply->status = 200;
        buf_put(&reply->line, STR("200 OK"));
        return;
    }
    buf_clear(&reply->body);
    spt_relay_web_status(error_text(&why), &reply->status, &reply->line);
    reply->has_retry_after = refusal.has_retry_after;
    reply->retry_after_s = refusal.retry_after_s;
    buf_put(&reply->body, error_text(&why));
    spt_log(spt_log_warn, "Relay: %.*s /v1/%.*s failed: %s", (int)ask->method.len, ask->method.ptr, (int)endpoint.len,
            endpoint.ptr, why.text);
}

static void relay_mute_pc(const struct spt_relay_hooks *h, const struct spt_relay_ask *ask, struct relay_reply *reply) {
    struct spt_relay_mute_body mute = {0};
    struct error why = {0};
    if (!ask->json.some ||
        decl_json_read(&spt_relay_mute_body_decl, buf_str(&ask->json.value), &mute, h->a, &why) != status_ok) {
        relay_says(reply, 400, "400 Bad Request", STR("the mute takes {\"pc\", \"muted\"}"));
        return;
    }
    if (h->mute(h->ctx, buf_str(&mute.pc), mute.muted)) {
        relay_says(reply, 200, "200 OK", STR(""));
    } else {
        struct buf text;
        buf_init(&text, h->a);
        buf_format(&text, "%.*s isn't playing the session", (int)mute.pc.len, mute.pc.ptr);
        relay_says(reply, 502, "502 Bad Gateway", buf_str(&text));
        buf_drop(&text);
    }
    decl_drop(&spt_relay_mute_body_decl, &mute);
}

static void relay_approve(const struct spt_relay_hooks *h, const struct spt_relay_ask *ask, struct relay_reply *reply) {
    struct spt_approval approval = {0};
    struct error why = {0};
    if (!ask->json.some || decl_json_read(&spt_approval_decl, buf_str(&ask->json.value), &approval, platform_secret_heap(),
                                          &why) != status_ok) {
        relay_says(reply, 400, "400 Bad Request", STR("the approval takes {\"code\", \"redirect_uri\", \"verifier\"}"));
        return;
    }
    if (h->approve(h->ctx, &approval, &why) == status_ok) {
        relay_says(reply, 200, "200 OK", STR(""));
    } else {
        relay_says(reply, 502, "502 Bad Gateway", error_text(&why));
    }
    decl_drop(&spt_approval_decl, &approval);
}

str spt_relay_steered(enum spt_steered how) {
    switch (how) {
    case spt_steered_done: return STR("done");
    case spt_steered_nothing: return STR("nothing");
    case spt_steered_unheard: return STR("unheard");
    }
    return STR("");
}

static void relay_steer(const struct spt_relay_hooks *h, str what, struct relay_reply *reply) {
    struct error why = {0};
    enum spt_steered how = spt_steered_done;
    if (h->steer(h->ctx, what, &how, &why) == status_ok) {
        relay_says(reply, 200, "200 OK", spt_relay_steered(how));
    } else {
        relay_says(reply, 502, "502 Bad Gateway", error_text(&why));
    }
}

typedef enum status relay_asks_fn(void *ctx, str what, struct buf *out, struct error *err);

// One of the session's own asked: its answer, or 502 with why.
static void relay_answer_with(const struct spt_relay_hooks *h, relay_asks_fn *asks, str what,
                              struct relay_reply *reply) {
    struct error why = {0};
    if (asks(h->ctx, what, &reply->body, &why) == status_ok) {
        reply->status = 200;
        buf_put(&reply->line, STR("200 OK"));
    } else {
        relay_says(reply, 502, "502 Bad Gateway", error_text(&why));
    }
}

// The session's own endpoints (handle's).
static void relay_own(const struct spt_relay_hooks *h, const struct spt_relay_ask *ask, struct relay_reply *reply) {
    const str path = buf_str(&ask->path);
    const bool post = str_eq(buf_str(&ask->method), STR("POST"));
    const str lyrics = STR("/spt/lyrics/"), radio = STR("/spt/radio/"), image = STR("/spt/image?");
    const str steer = STR("/spt/steer/"), artist = STR("/spt/artist/"), list = STR("/spt/list/");
    if (str_starts_with(path, lyrics)) {
        relay_answer_with(h, h->lyrics, str_slice(path, lyrics.len, path.len - lyrics.len), reply);
    } else if (str_starts_with(path, radio)) {
        relay_answer_with(h, h->radio, str_slice(path, radio.len, path.len - radio.len), reply);
    } else if (str_starts_with(path, artist)) {
        relay_answer_with(h, h->artist, str_slice(path, artist.len, path.len - artist.len), reply);
    } else if (str_starts_with(path, list)) {
        relay_answer_with(h, h->list, str_slice(path, list.len, path.len - list.len), reply);
    } else if (str_starts_with(path, image)) {
        relay_answer_with(h, h->image, str_slice(path, image.len, path.len - image.len), reply);
    } else if (post && str_starts_with(path, steer)) {
        relay_steer(h, str_slice(path, steer.len, path.len - steer.len), reply);
    } else if (post && str_eq(path, STR("/spt/refresh"))) {
        h->refresh(h->ctx);
        relay_says(reply, 200, "200 OK", STR(""));
    } else if (post && str_eq(path, STR("/spt/approval"))) {
        relay_approve(h, ask, reply);
    } else if (post && str_eq(path, STR("/spt/mute"))) {
        relay_mute_pc(h, ask, reply);
    } else if (post && str_eq(path, STR("/spt/resume"))) {
        struct error why = {0};
        if (h->resume(h->ctx, &why) == status_ok) {
            relay_says(reply, 200, "200 OK", STR(""));
        } else {
            relay_says(reply, 502, "502 Bad Gateway", error_text(&why));
        }
    } else {
        relay_says(reply, 404, "404 Not Found", STR(""));
    }
}

STATUS static enum status relay_asked(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    const struct spt_relay_hooks *h = ctx;
    if (!h->live(h->ctx)) {
        error_set(err, SPT_CAST_NOT_HERE);
        return status_failed;
    }
    struct spt_relay_ask ask = {0};
    if (decl_json_read(&spt_relay_ask_decl, q->body, &ask, h->a, err) != status_ok) return status_failed;
    struct relay_reply reply = {0};
    buf_init(&reply.line, h->a);
    buf_init(&reply.body, h->a);
    const str path = buf_str(&ask.path);
    if (str_starts_with(path, STR("/v1/"))) {
        relay_forward(h, &ask, str_slice(path, 4, path.len - 4), &reply);
    } else {
        relay_own(h, &ask, &reply);
    }
    // it stopped running here as the call came, or while the call waited its turn: the PC asks the next holder
    const str why = buf_str(&reply.body);
    if (reply.status == 502 &&
        (str_find(why, STR(SPT_CAST_NOT_HERE)) < why.len || str_find(why, STR(SPT_STOPPED_HERE)) < why.len)) {
        error_set(err, SPT_CAST_NOT_HERE);
        decl_drop(&spt_relay_ask_decl, &ask);
        buf_drop(&reply.line);
        buf_drop(&reply.body);
        return status_failed;
    }
    struct spt_relay_head head = {.status = reply.status};
    head.retry_after.some = reply.has_retry_after;
    head.retry_after.value = reply.retry_after_s < INT64_MAX ? (int64_t)reply.retry_after_s : INT64_MAX;
    buf_init(&head.status_line, h->a);
    buf_put(&head.status_line, buf_str(&reply.line));
    struct buf out;
    buf_init(&out, h->a);
    decl_json_write(&spt_relay_head_decl, &head, decl_json_compact, &out);
    buf_put_byte(&out, '\n');
    buf_put(&out, buf_str(&reply.body));
    (void)authclient_link_part(q, buf_str(&out));
    buf_drop(&out);
    decl_drop(&spt_relay_head_decl, &head);
    decl_drop(&spt_relay_ask_decl, &ask);
    buf_drop(&reply.line);
    buf_drop(&reply.body);
    return status_ok;
}

void spt_relay_serve(struct authclient_link *link, struct spt_relay_hooks *hooks) {
    authclient_link_answer(link, STR(SPT_RELAY_KIND), relay_asked, hooks);
}

void spt_relay_unserve(struct authclient_link *link) {
    authclient_link_answer(link, STR(SPT_RELAY_KIND), nullptr, nullptr);
}

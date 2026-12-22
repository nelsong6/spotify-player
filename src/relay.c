// The relay (relay/pc.rs): each request a call to the PC the session is on (relay_serve.c answers it).
#include "relay.h"

#include "base/codec.h"
#include "cast_serve.h"
#include "library.h"
#include "platform/core.h"
#include "utils.h"
#include "yyjson.h"

#include <string.h>

DECL_DESCRIBE(spt_radio_ids, SPT_RADIO_IDS_FIELDS);
DECL_DESCRIBE(spt_relay_ask, SPT_RELAY_ASK_FIELDS);
DECL_DESCRIBE(spt_relay_head, SPT_RELAY_HEAD_FIELDS);

// How long a request may take: the session holds one for its turn under the budget (budget.h's hold_ms), which
// outlasts rspotify's own 10 s.
#define RELAY_TIMEOUT_MS ((uint64_t)3 * 60 * 1000)
#define RELAY_RECONNECT_MS ((uint64_t)30 * 1000)
#define RELAY_RECONNECT_INTERVAL_MS ((uint64_t)1000)

void spt_relay_init(struct spt_relay *r, struct spt_cast_session session, struct allocator *a) {
    *r = (struct spt_relay){
        .a = a,
        .session = session,
        .reconnect_ms = RELAY_RECONNECT_MS,
        .reconnect_interval_ms = RELAY_RECONNECT_INTERVAL_MS,
        .stop = retry_stop_new(),
    };
}

void spt_relay_stop(struct spt_relay *r) {
    retry_stop_now(r->stop);
}

void spt_relay_drop(struct spt_relay *r) {
    if (r->stop != nullptr) retry_stop_free(r->stop);
    *r = (struct spt_relay){0};
}

void spt_relay_answer_drop(struct spt_relay_answer *answer) {
    buf_drop(&answer->status_line);
    buf_drop(&answer->body);
    *answer = (struct spt_relay_answer){0};
}

// The call's answer: the head's line, then the body.
STATUS static enum status relay_read_answer(struct allocator *a, str got, struct spt_relay_answer *out,
                                            struct error *err) {
    size_t end = str_find(got, STR("\n"));
    if (end >= got.len) {
        error_set(err, "the session's answer has no head");
        return status_failed;
    }
    struct spt_relay_head head = {0};
    if (decl_json_read(&spt_relay_head_decl, str_slice(got, 0, end), &head, a, err) != status_ok) {
        return status_failed;
    }
    if (head.status < 100 || head.status > 999) {
        error_set(err, "the session answered the status %lld", (long long)head.status);
        decl_drop(&spt_relay_head_decl, &head);
        return status_failed;
    }
    *out = (struct spt_relay_answer){.status = (uint16_t)head.status,
                                     .has_retry_after = head.retry_after.some && head.retry_after.value >= 0};
    if (out->has_retry_after) out->retry_after_s = (uint64_t)head.retry_after.value;
    buf_init(&out->status_line, a);
    buf_put(&out->status_line, buf_str(&head.status_line));
    buf_init(&out->body, a);
    buf_put(&out->body, str_slice(got, end + 1, got.len - end - 1));
    decl_drop(&spt_relay_head_decl, &head);
    return status_ok;
}

// One try of a send, for ix/retry.
struct relay_try {
    struct spt_relay *r;
    str body;
    bool get;
    struct spt_relay_answer *out;
};

// The session's PC isn't there, or runs it no more: what a handover or a restart passes through.
static enum retry_try relay_unreached(const struct error *why) {
    spt_log(spt_log_info, "The session is out of reach; trying again: %s", why->text);
    return retry_again;
}

static enum retry_try relay_try_once(void *context, uint32_t attempt, struct error *err) {
    (void)attempt;
    const struct relay_try *t = context;
    const struct spt_cast_session *s = &t->r->session;
    if (s->link == nullptr) {
        error_set(err, "this ix has no link to the PCs");
        return retry_refused;
    }
    struct buf holder;
    buf_init(&holder, t->r->a);
    buf_put(&holder, s->where(s->ctx, t->r->stop));
    enum retry_try result = retry_done;
    if (holder.len == 0) {
        error_set(err, "no PC holds the session");
        result = relay_unreached(err);
    } else if (!authclient_link_up(s->link, buf_str(&holder))) {
        error_set(err, "%.*s, which holds the session, is out of reach", (int)holder.len, holder.ptr);
        result = relay_unreached(err);
    } else {
        struct buf got;
        buf_init(&got, t->r->a);
        struct authclient_link_call call = {.pc = buf_str(&holder),
                                            .kind = STR(SPT_RELAY_KIND),
                                            .body = t->body,
                                            .answer = &got,
                                            .timeout_ms = RELAY_TIMEOUT_MS,
                                            .stop = t->r->stop};
        if (authclient_link_ask(s->link, &call, err) != status_ok) {
            // refused by a PC that no longer holds it, it did nothing; any other failure may have done it
            const bool undone = str_find(error_text(err), STR(SPT_CAST_NOT_HERE)) < error_text(err).len;
            if (undone || t->get) {
                result = relay_unreached(err);
            } else {
                const struct error why = *err;
                error_set(err, SPT_RELAY_UNANSWERED "%s", why.text);
                result = retry_refused;
            }
        } else if (relay_read_answer(t->r->a, buf_str(&got), t->out, err) != status_ok) {
            result = retry_refused;
        }
        buf_drop(&got);
    }
    buf_drop(&holder);
    return result;
}

STATUS enum status spt_relay_send(struct spt_relay *r, str method, str path, const str *json,
                                  struct spt_relay_answer *out, struct error *err) {
    const bool get = method.len == 0 || str_eq(method, STR("GET"));
    struct spt_relay_ask ask = {.json.some = json != nullptr};
    buf_init(&ask.method, r->a);
    buf_put(&ask.method, get ? STR("GET") : method);
    buf_init(&ask.path, r->a);
    buf_put(&ask.path, path);
    if (json != nullptr) {
        buf_init(&ask.json.value, r->a);
        buf_put(&ask.json.value, *json);
    }
    struct buf body;
    buf_init(&body, r->a);
    decl_json_write(&spt_relay_ask_decl, &ask, decl_json_compact, &body);
    decl_drop(&spt_relay_ask_decl, &ask);
    struct relay_try t = {.r = r, .body = buf_str(&body), .get = get, .out = out};
    const struct retry_plan plan = {.what = STR("the session"),
                                    .limit_ms = r->reconnect_ms,
                                    .first_pause_ms = r->reconnect_interval_ms,
                                    .steady = true};
    enum status result = retry_run(&plan, r->stop, relay_try_once, &t, err);
    buf_drop(&body);
    return result;
}

// --- The session's own endpoints ---------------------------------------------------------------

// A relay answer that isn't a success, as an error. A 502 carries the session's own reason, which is
// the one worth showing.
STATUS static enum status relay_answered(const struct spt_relay_answer *answer, struct error *err) {
    if (answer->status == 502) {
        error_set(err, "%.*s", (int)answer->body.len, answer->body.ptr);
        return status_failed;
    }
    if (answer->status < 200 || answer->status > 299) {
        error_set(err, "the music session answered %.*s: %.*s", (int)answer->status_line.len, answer->status_line.ptr,
                  (int)answer->body.len, answer->body.ptr);
        return status_failed;
    }
    return status_ok;
}

// Sends and checks; out holds the answer on success.
STATUS static enum status relay_call(struct spt_relay *r, str method, str path, const str *json,
                                     struct spt_relay_answer *out, struct error *err) {
    if (spt_relay_send(r, method, path, json, out, err) != status_ok) return status_failed;
    if (relay_answered(out, err) != status_ok) {
        spt_relay_answer_drop(out);
        return status_failed;
    }
    return status_ok;
}

STATUS enum status spt_relay_lyrics(struct spt_relay *r, str track_id, struct spt_lyrics *out, struct error *err) {
    *out = (struct spt_lyrics){0};
    struct buf path;
    buf_init(&path, r->a);
    buf_format(&path, "/spt/lyrics/%.*s", (int)track_id.len, track_id.ptr);
    struct spt_relay_answer answer;
    enum status result = relay_call(r, STR("GET"), buf_str(&path), nullptr, &answer, err);
    buf_drop(&path);
    if (result != status_ok) return result;
    // [[milliseconds, line], ...], or null without any
    yyjson_doc *doc = yyjson_read(answer.body.ptr, answer.body.len, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_null(root)) {
        out->none = true;
    } else if (yyjson_is_arr(root)) {
        size_t i = 0, max = 0;
        yyjson_val *pair = nullptr;
        yyjson_arr_foreach(root, i, max, pair) {
            yyjson_val *at = yyjson_arr_get(pair, 0);
            yyjson_val *words = yyjson_arr_get(pair, 1);
            if (!yyjson_is_int(at) || !yyjson_is_str(words)) {
                result = status_failed;
                break;
            }
            struct spt_lyrics_line *line = DECL_PUSH(out->lines, r->a);
            line->start_ms = yyjson_get_sint(at);
            buf_init(&line->words, r->a);
            buf_put(&line->words, (str){yyjson_get_str(words), yyjson_get_len(words)});
        }
    } else {
        result = status_failed;
    }
    if (result != status_ok) {
        error_set(err, "the session's lyrics aren't [[ms, line], ...]");
        decl_drop(&spt_lyrics_decl, out);
    }
    yyjson_doc_free(doc);
    spt_relay_answer_drop(&answer);
    return result;
}

STATUS enum status spt_relay_radio(struct spt_relay *r, str seed_uri, struct spt_radio_ids *out, struct error *err) {
    *out = (struct spt_radio_ids){0};
    struct buf path;
    buf_init(&path, r->a);
    buf_format(&path, "/spt/radio/%.*s", (int)seed_uri.len, seed_uri.ptr);
    struct spt_relay_answer answer;
    enum status result = relay_call(r, STR("GET"), buf_str(&path), nullptr, &answer, err);
    buf_drop(&path);
    if (result != status_ok) return result;
    struct buf wrapped;
    buf_init(&wrapped, r->a);
    buf_put(&wrapped, STR("{\"ids\":"));
    buf_put(&wrapped, buf_str(&answer.body));
    buf_put_byte(&wrapped, '}');
    result = decl_json_read(&spt_radio_ids_decl, buf_str(&wrapped), out, r->a, err);
    buf_drop(&wrapped);
    spt_relay_answer_drop(&answer);
    return result;
}

STATUS enum status spt_relay_resume(struct spt_relay *r, struct error *err) {
    struct spt_relay_answer answer;
    if (relay_call(r, STR("POST"), STR("/spt/resume"), nullptr, &answer, err) != status_ok) return status_failed;
    spt_relay_answer_drop(&answer);
    return status_ok;
}

STATUS enum status spt_relay_refresh(struct spt_relay *r, struct error *err) {
    struct spt_relay_answer answer;
    if (relay_call(r, STR("POST"), STR("/spt/refresh"), nullptr, &answer, err) != status_ok) return status_failed;
    spt_relay_answer_drop(&answer);
    return status_ok;
}

STATUS enum status spt_relay_mute(struct spt_relay *r, str pc, bool muted, struct error *err) {
    struct buf body;
    buf_init(&body, r->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &body, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("pc"));
    decl_json_string(&w, pc);
    decl_json_key(&w, STR("muted"));
    decl_json_bool(&w, muted);
    decl_json_object_end(&w);
    str json = buf_str(&body);
    struct spt_relay_answer answer;
    enum status result = relay_call(r, STR("POST"), STR("/spt/mute"), &json, &answer, err);
    if (result == status_ok) spt_relay_answer_drop(&answer);
    buf_drop(&body);
    return result;
}

STATUS enum status spt_relay_image(struct spt_relay *r, str url, struct buf *out, struct error *err) {
    struct buf path;
    buf_init(&path, r->a);
    buf_put(&path, STR("/spt/image?url="));
    spt_form_encode(&path, url);
    struct spt_relay_answer answer;
    enum status result = relay_call(r, STR("GET"), buf_str(&path), nullptr, &answer, err);
    buf_drop(&path);
    if (result != status_ok) return result;
    buf_put(out, buf_str(&answer.body));
    spt_relay_answer_drop(&answer);
    return status_ok;
}

void spt_form_encode(struct buf *out, str s) {
    for (size_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '*' ||
                     c == '-' || c == '.' || c == '_';
        if (plain) {
            buf_put_byte(out, (char)c);
        } else if (c == ' ') {
            buf_put_byte(out, '+');
        } else {
            buf_put_byte(out, '%');
            hex_encode_upper(out, str_slice(s, i, 1));
        }
    }
}

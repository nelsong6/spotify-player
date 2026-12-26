// The relay (relay/pc.rs): the session's address and the key, sent with every request.
#include "relay.h"

#include <retry.h>
#include <secrets/declare.h>

#include "approval.h"
#include "base/codec.h"
#include "cast_serve.h"
#include "changes.h"
#include "library.h"
#include "netclient.h"
#include "relay_serve.h"
#include "spotify_player.h"
#include "spt_doors.h"
#include "platform/core.h"
#include "platform/secret.h"
#include "utils.h"
#include "yyjson.h"

#include <string.h>

DECL_DESCRIBE(spt_radio_ids, SPT_RADIO_IDS_FIELDS);
DECL_DESCRIBE(spt_list_songs, SPT_LIST_SONGS_FIELDS);
DECL_DESCRIBE(spt_relay_ask, SPT_RELAY_ASK_FIELDS);
DECL_DESCRIBE(spt_relay_head, SPT_RELAY_HEAD_FIELDS);

// The secret spt reads (ix/secrets' declaration, secrets/declare.h).
#define SPT_SECRETS(ONE, EACH) ONE(relay_key, "spotify-player/relay-key")
SECRETS_DECLARE(spt, "spotify-player", SPT_SECRETS);

struct secrets_one spt_relay_key_secret(void) {
    return spt_secret_relay_key;
}

struct secrets_app spt_relay_secrets(void) {
    return spt_secrets;
}

// How long a request may take: the session holds one while Spotify has asked it to wait, which
// outlasts rspotify's own 10 s.
#define RELAY_TIMEOUT_MS ((uint64_t)3 * 60 * 1000)
#define RELAY_RECONNECT_MS ((uint64_t)30 * 1000)
#define RELAY_RECONNECT_INTERVAL_MS ((uint64_t)1000)
// ix's own session moves with each update of ix, for a second or so: it is asked again this soon.
#define RELAY_OWN_INTERVAL_MS ((uint64_t)100)
#define RELAY_KEY_HEADER "x-spt-key"

void spt_relay_base_url(struct buf *out, str cast_server) {
    // cast_server's port is Snapcast's
    str host = cast_server;
    for (size_t i = cast_server.len; i > 0; i--) {
        if (cast_server.ptr[i - 1] == ':') {
            host = str_slice(cast_server, 0, i - 1);
            break;
        }
    }
    buf_format(out, "http://%.*s:%d", (int)host.len, host.ptr, SPT_RELAY_PORT);
}

void spt_relay_init(struct spt_relay *r, str base, struct allocator *a) {
    *r = (struct spt_relay){
        .a = a,
        .reconnect_ms = RELAY_RECONNECT_MS,
        .reconnect_interval_ms = RELAY_RECONNECT_INTERVAL_MS,
    };
    // one try a send, bounded by the 3-minute wait for the session's answer: spt_relay_send says
    // what is tried again
    r->http = netclient_client_new(&(struct netclient_options){.headers_ms = RELAY_TIMEOUT_MS, .no_retry = true});
    r->cancel = netclient_cancel_new();
    buf_init(&r->base, a);
    buf_put(&r->base, base);
    buf_init(&r->key, a);
    platform_mutex_init(&r->lock);
}

void spt_relay_init_own(struct spt_relay *r, struct spt_cast_session session, struct allocator *a) {
    *r = (struct spt_relay){
        .a = a,
        .own = true,
        .session = session,
        .reconnect_ms = RELAY_RECONNECT_MS,
        .reconnect_interval_ms = RELAY_OWN_INTERVAL_MS,
        .answer_ms = RELAY_TIMEOUT_MS,
        .stop = retry_stop_new(),
    };
}

void spt_relay_stop(struct spt_relay *r) {
    if (r->own) {
        retry_stop_now(r->stop);
        return;
    }
    netclient_cancel_cancel(r->cancel);
}

void spt_relay_drop(struct spt_relay *r) {
    if (r->own) {
        retry_stop_free(r->stop);
        *r = (struct spt_relay){0};
        return;
    }
    netclient_cancel_unref(r->cancel);
    netclient_client_free(r->http);
    buf_drop(&r->base);
    buf_drop(&r->key);
    platform_mutex_finish(&r->lock);
    *r = (struct spt_relay){0};
}

void spt_relay_answer_drop(struct spt_relay_answer *answer) {
    buf_drop(&answer->status_line);
    buf_drop(&answer->body);
    *answer = (struct spt_relay_answer){0};
}

static bool relay_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

// Reads the key from ix/secrets, trimmed (it was relay.key's text), and keeps it; out gets a copy.
STATUS static enum status relay_read_key(struct spt_relay *r, struct buf *out, struct error *err) {
    struct secrets_value value;
    struct error why;
    if (secrets_read(spt_secret_relay_key, &value, &why) != status_ok) {
        error_set(err, "read the relay's key: %s", why.text);
        secrets_value_drop(&value);
        return status_failed;
    }
    str text = buf_str(&value.text);
    size_t start = 0, end = text.len;
    while (start < end && relay_is_space(text.ptr[start])) start++;
    while (end > start && relay_is_space(text.ptr[end - 1])) end--;
    str key = str_slice(text, start, end - start);
    platform_mutex_lock(&r->lock);
    buf_clear(&r->key);
    buf_put(&r->key, key);
    r->has_key = true;
    platform_mutex_unlock(&r->lock);
    buf_clear(out);
    buf_put(out, key);
    secrets_value_drop(&value);
    return status_ok;
}

// One try of a send (relay_send_once's), for ix/retry.
struct relay_try {
    struct spt_relay *r;
    const struct netclient_request *request;
    bool get;
    struct spt_relay_answer *out;
};

// Said once a request: what comes of the tries, the request's end says.
static void relay_unreached_said(uint32_t attempt, str why) {
    if (attempt == 1) {
        spt_log(spt_log_info, "The session is out of reach; trying again: %.*s", (int)why.len, why.ptr);
    }
}

static enum retry_try relay_try_once(void *context, uint32_t attempt, struct error *err) {
    struct relay_try *t = context;
    struct spt_relay *r = t->r;
    struct netclient_response *response = nullptr;
    struct netclient_error failure;
    struct decl_door_test test; // a test's relay, on loopback
    const struct decl_door_test *stand_in = decl_door_stand_in(t->request->url, &test) ? &test : nullptr;
    if (spt_door_relay(stand_in, r->http, t->request, &response, &failure) == status_ok) { // its door (doors.h)
        struct spt_relay_answer *out = t->out;
        *out = (struct spt_relay_answer){.status = netclient_response_status(response)};
        buf_init(&out->status_line, r->a);
        buf_put(&out->status_line, netclient_response_status_line(response));
        buf_init(&out->body, r->a);
        str retry_after = {0};
        if (netclient_response_header(response, STR("retry-after"), &retry_after) && retry_after.len > 0) {
            uint64_t seconds = 0;
            bool digits = true;
            for (size_t i = 0; i < retry_after.len; i++) {
                if (retry_after.ptr[i] < '0' || retry_after.ptr[i] > '9') digits = false;
                else seconds = seconds * 10 + (uint64_t)(retry_after.ptr[i] - '0');
            }
            out->has_retry_after = digits;
            out->retry_after_s = seconds;
        }
        enum status read = netclient_response_read_all(response, &out->body, &failure);
        netclient_response_free(response);
        if (read != status_ok) {
            str why = netclient_error_text(&failure);
            error_set(err, SPT_RELAY_UNANSWERED "%.*s", (int)why.len, why.ptr);
            spt_relay_answer_drop(out);
            return retry_refused;
        }
        return retry_done;
    }
    enum netclient_fault fault = failure.fault;
    bool unsent = fault == netclient_fault_dial || fault == netclient_fault_lookup || fault == netclient_fault_tls ||
                  fault == netclient_fault_tls_timeout;
    bool dropped = t->get && (fault == netclient_fault_eof || fault == netclient_fault_unexpected_eof ||
                              fault == netclient_fault_io || fault == netclient_fault_header_timeout);
    str why = netclient_error_text(&failure);
    error_set(err, "%s%.*s", unsent ? "" : SPT_RELAY_UNANSWERED, (int)why.len, why.ptr);
    if (!unsent && !dropped) return retry_refused;
    relay_unreached_said(attempt, why);
    return retry_again;
}

// One send of the request with the key, again while the session is out of reach: every
// reconnect_interval_ms, for reconnect_ms.
STATUS static enum status relay_send_once(struct spt_relay *r, const struct netclient_request *base, str key,
                                          struct spt_relay_answer *out, struct error *err) {
    struct netclient_header headers[2] = {{STR(RELAY_KEY_HEADER), key}};
    size_t header_count = 1;
    if (base->has_body && base->body.len > 0) headers[header_count++] = (struct netclient_header){
        STR("content-type"), STR("application/json")};
    struct netclient_request request = *base;
    request.headers = headers;
    request.header_count = header_count;
    struct relay_try t = {
        .r = r, .request = &request, .get = request.method.len == 0 || str_eq(request.method, STR("GET")), .out = out};
    const struct retry_plan plan = {.what = STR("the session"),
                                    .limit_ms = r->reconnect_ms,
                                    .first_pause_ms = r->reconnect_interval_ms,
                                    .steady = true};
    return retry_run(&plan, netclient_cancel_stop(r->cancel), relay_try_once, &t, err);
}

// --- ix's own session: a call to the PC it is on (relay_serve.c answers it) -----------------------------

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
struct relay_own_try {
    struct spt_relay *r;
    str body;
    bool twice; // asked again when its answer is lost: once more does no harm
    const struct spt_relay_unheard *unheard; // nullptr: nobody
    struct spt_relay_answer *out;
};

static void relay_unheard_tell(const struct spt_relay_unheard *u, bool certain) {
    if (u != nullptr) u->tell(u->ctx, certain);
}

// The session's PC isn't there, or runs it no more: what a handover or a restart passes through.
static enum retry_try relay_unreached(const struct relay_own_try *t, uint32_t attempt, const struct error *why) {
    relay_unreached_said(attempt, error_text(why));
    relay_unheard_tell(t->unheard, true);
    return retry_again;
}

static enum retry_try relay_own_try_once(void *context, uint32_t attempt, struct error *err) {
    const struct relay_own_try *t = context;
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
        result = relay_unreached(t, attempt, err);
    } else if (!authclient_link_up(s->link, buf_str(&holder))) {
        error_set(err, "%.*s, which holds the session, is out of reach", (int)holder.len, holder.ptr);
        result = relay_unreached(t, attempt, err);
    } else {
        struct buf got;
        buf_init(&got, t->r->a);
        struct authclient_link_call call = {.pc = buf_str(&holder),
                                            .kind = STR(SPT_RELAY_KIND),
                                            .body = t->body,
                                            .answer = &got,
                                            .timeout_ms = t->r->answer_ms,
                                            .stop = t->r->stop};
        relay_unheard_tell(t->unheard, false);
        if (authclient_link_ask(s->link, &call, err) != status_ok) {
            // refused by a PC that no longer holds it, or whose ix has just started or is about to end (the link's own
            // words), it did nothing; any other failure may have done it
            const str says = error_text(err);
            const bool undone = str_find(says, STR(SPT_CAST_NOT_HERE)) < says.len ||
                                str_find(says, STR("ix doesn't answer " SPT_RELAY_KIND " now")) < says.len;
            if (undone || t->twice) {
                result = relay_unreached(t, attempt, err);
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

static bool relay_reads(str method) { return method.len == 0 || str_eq(method, STR("GET")); }

STATUS static enum status relay_own_send(struct spt_relay *r, str method, str path, const str *json, bool twice,
                                         const struct spt_relay_unheard *unheard, struct spt_relay_answer *out,
                                         struct error *err) {
    struct spt_relay_ask ask = {.json.some = json != nullptr};
    buf_init(&ask.method, r->a);
    buf_put(&ask.method, relay_reads(method) ? STR("GET") : method);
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
    struct relay_own_try t = {.r = r, .body = buf_str(&body), .twice = twice, .unheard = unheard, .out = out};
    const struct retry_plan plan = {.what = STR("the session"),
                                    .limit_ms = r->reconnect_ms,
                                    .first_pause_ms = r->reconnect_interval_ms,
                                    .steady = true};
    enum status result = retry_run(&plan, r->stop, relay_own_try_once, &t, err);
    buf_drop(&body);
    return result;
}

// --- The session on the home cluster --------------------------------------------------------------------

STATUS enum status spt_relay_send(struct spt_relay *r, str method, str path, const str *json,
                                  struct spt_relay_answer *out, struct error *err) {
    if (r->own) return relay_own_send(r, method, path, json, relay_reads(method), nullptr, out, err);
    struct buf url;
    buf_init(&url, r->a);
    buf_put(&url, buf_str(&r->base));
    buf_put(&url, path);
    // a POST without a body still says so (Content-Length: 0), as reqwest's does
    bool post_like = !str_eq(method, STR("GET")) && method.len > 0;
    struct netclient_request request = {
        .method = method,
        .url = buf_str(&url),
        .has_body = json != nullptr || post_like,
        .body = json != nullptr ? *json : (str){0},
        .replay = netclient_replay_never,
        .cancel = r->cancel,
    };
    struct buf key;
    buf_init(&key, r->a);
    platform_mutex_lock(&r->lock);
    bool known = r->has_key;
    if (known) buf_put(&key, buf_str(&r->key));
    platform_mutex_unlock(&r->lock);
    enum status result = status_ok;
    if (!known) result = relay_read_key(r, &key, err);
    if (result == status_ok) result = relay_send_once(r, &request, buf_str(&key), out, err);
    if (result == status_ok && out->status == 401) {
        // the session made a new key: read it again, once
        struct buf fresh;
        buf_init(&fresh, r->a);
        if (relay_read_key(r, &fresh, err) != status_ok) {
            spt_relay_answer_drop(out);
            result = status_failed;
        } else if (!str_eq(buf_str(&fresh), buf_str(&key))) {
            spt_relay_answer_drop(out);
            result = relay_send_once(r, &request, buf_str(&fresh), out, err);
        }
        buf_drop(&fresh);
    }
    buf_drop(&key);
    buf_drop(&url);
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

STATUS enum status spt_relay_artist(struct spt_relay *r, str artist_id, struct buf *out, struct error *err) {
    struct buf path;
    buf_init(&path, r->a);
    buf_format(&path, "/spt/artist/%.*s", (int)artist_id.len, artist_id.ptr);
    struct spt_relay_answer answer;
    const enum status result = relay_call(r, STR("GET"), buf_str(&path), nullptr, &answer, err);
    buf_drop(&path);
    if (result != status_ok) return result;
    buf_put(out, buf_str(&answer.body));
    spt_relay_answer_drop(&answer);
    return status_ok;
}

STATUS enum status spt_relay_list(struct spt_relay *r, str playlist_id, struct spt_list_songs *out, struct error *err) {
    *out = (struct spt_list_songs){0};
    struct buf path;
    buf_init(&path, r->a);
    buf_format(&path, "/spt/list/%.*s", (int)playlist_id.len, playlist_id.ptr);
    struct spt_relay_answer answer;
    enum status result = relay_call(r, STR("GET"), buf_str(&path), nullptr, &answer, err);
    buf_drop(&path);
    if (result != status_ok) return result;
    result = decl_json_read(&spt_list_songs_decl, buf_str(&answer.body), out, r->a, err);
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

STATUS enum status spt_relay_approve(struct spt_relay *r, const struct spt_approval *approval, struct error *err) {
    struct buf json;
    buf_init(&json, platform_secret_heap());
    decl_json_write(&spt_approval_decl, approval, decl_json_compact, &json);
    const str body = buf_str(&json);
    struct spt_relay_answer answer;
    const enum status st = relay_call(r, STR("POST"), STR("/spt/approval"), &body, &answer, err);
    buf_drop(&json);
    if (st == status_ok) spt_relay_answer_drop(&answer);
    return st;
}

STATUS enum status spt_relay_resume(struct spt_relay *r, struct error *err) {
    struct spt_relay_answer answer;
    if (relay_call(r, STR("POST"), STR("/spt/resume"), nullptr, &answer, err) != status_ok) return status_failed;
    spt_relay_answer_drop(&answer);
    return status_ok;
}

STATUS enum status spt_relay_steer(struct spt_relay *r, str what, const struct spt_relay_unheard *unheard,
                                   enum spt_steered *how, struct error *err) {
    struct buf path;
    buf_init(&path, r->a);
    buf_format(&path, "/spt/steer/%.*s", (int)what.len, what.ptr);
    struct spt_relay_answer answer;
    enum status st =
        relay_own_send(r, STR("POST"), buf_str(&path), nullptr, spt_changes_twice(what), unheard, &answer, err);
    if (st == status_ok && relay_answered(&answer, err) != status_ok) {
        spt_relay_answer_drop(&answer);
        st = status_failed;
    }
    if (st == status_ok) {
        *how = spt_steered_done;
        while (*how < spt_steered_unheard && !str_eq(buf_str(&answer.body), spt_relay_steered(*how))) (*how)++;
        if (!str_eq(buf_str(&answer.body), spt_relay_steered(*how))) {
            error_set(err, "the session's answer has a word this ix doesn't know");
            st = status_failed;
        }
        spt_relay_answer_drop(&answer);
    }
    buf_drop(&path);
    return st;
}

STATUS enum status spt_steer(str what, enum spt_steered *how, struct error *err) {
    struct spt_relay r;
    spt_relay_init_own(&r, spt_cast_session_ix(), alloc_heap());
    // a person waits for it, and music that starts half a minute late is worse than none
    r.reconnect_ms = SPT_STEER_MS;
    r.answer_ms = SPT_STEER_MS;
    const enum status st = spt_relay_steer(&r, what, nullptr, how, err);
    spt_relay_drop(&r);
    return st;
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

// The session's own Web API client (spotify-player 0.25.8's AppClient, its rspotify AuthCodePkceSpotify; SES-1020's
// P12b).
//
// Where it departs from rspotify: the token is read from ix/secrets at each call and renewed there (sign_in.h; no
// {client_id}_token.json beside the session); a 401 refreshes it once, as rspotify's refetch does, and any other
// failure is the HTTP side's (ix/librespot's) or the budget's.
#include "web_session.h"

#include "base/dates.h"
#include "platform/core.h"
#include "platform/secret.h"
#include "problem.h"
#include "sign_in.h"
#include "utils.h"

DECL_DESCRIBE(spt_web_token, SPT_WEB_TOKEN_FIELDS);

// What the token endpoint answers.
#define SPT_WEB_ANSWER_FIELDS(X)                                                                                       \
    X(string, access_token, "access_token")                                                                            \
    X(i64, expires_in, "expires_in", .flags = DECL_DEFAULT)                                                            \
    X(opt(string), refresh_token, "refresh_token")                                                                     \
    X(opt(string), scope, "scope")
DECL_RECORD(spt_web_answer, SPT_WEB_ANSWER_FIELDS);
DECL_DESCRIBE(spt_web_answer, SPT_WEB_ANSWER_FIELDS);

// --- The token

bool spt_web_token_expired(const struct spt_web_token *t, int64_t now_ms) {
    struct date_moment at;
    if (!t->expires_at.some || !date_rfc3339_parse(buf_str(&t->expires_at.value), &at)) {
        return true;
    }
    const int64_t at_ms = at.unix * 1000 + at.nanos / 1000000;
    return now_ms + 10000 >= at_ms;
}

static void web_set(struct buf *b, str value) {
    buf_clear(b);
    buf_put(b, value);
}

// An opt(string) given a value: its buf made first when it had none.
static void web_set_opt(bool *some, struct buf *b, str value, struct allocator *a) {
    if (!*some) {
        buf_init(b, a);
        *some = true;
    }
    web_set(b, value);
}

STATUS enum status spt_web_token_refreshed(struct spt_web_token *t, str answer, int64_t now_ms, struct allocator *a,
                                           struct error *err) {
    struct spt_web_answer got = {};
    struct error why;
    if (decl_json_read(&spt_web_answer_decl, answer, &got, a, &why) != status_ok) {
        // why can quote the token, and what is said here is logged
        error_set(err, "Spotify's answer with the Web API's token can't be read");
        return status_failed;
    }
    enum status result = status_ok;
    if (buf_str(&got.access_token).len == 0) {
        error_set(err, "the Web API's token was refreshed without an access token");
        result = status_failed;
    } else {
        web_set(&t->access_token, buf_str(&got.access_token));
        t->expires_in = got.expires_in;
        struct buf at;
        buf_init(&at, a);
        date_format(&at, date_of_ms(now_ms + got.expires_in * 1000), DATE_RFC3339);
        web_set_opt(&t->expires_at.some, &t->expires_at.value, buf_str(&at), a);
        buf_drop(&at);
        if (got.refresh_token.some) {
            web_set_opt(&t->refresh_token.some, &t->refresh_token.value, buf_str(&got.refresh_token.value), a);
        }
        if (got.scope.some) {
            web_set(&t->scope, buf_str(&got.scope.value));
        }
    }
    decl_drop(&spt_web_answer_decl, &got);
    return result;
}

// --- Over the sign-in kept (sign_in.h) and the doors

// The token to send with, into t: the one kept, renewed first when it has expired, or when it is still stale, the one
// Spotify refused (empty: none was).
STATUS static enum status web_token_now(const struct spt_web_session *w, str stale, struct spt_web_token *t,
                                        struct allocator *a, struct error *err) {
    enum status result = spt_sign_in_token(t, a, err);
    if (result == status_ok && (spt_web_token_expired(t, platform_unix_ms()) ||
                                (stale.len > 0 && str_eq(buf_str(&t->access_token), stale)))) {
        result = spt_sign_in_renew(w->sign_in, stale, w->stop, err);
        if (result == status_ok) {
            decl_drop(&spt_web_token_decl, t);
            *t = (struct spt_web_token){};
            result = spt_sign_in_token(t, a, err);
        }
    }
    // refetch_token's word for it, for every PC's window; a session that stops says nothing of the sign-in
    if (result == status_ok) {
        spt_session_problem_clear(spt_problem_sign_in);
        spt_session_problem_clear(spt_problem_approval);
    } else if (spt_sign_in_over(w->sign_in)) {
        spt_session_problem_clear(spt_problem_sign_in);
        spt_session_problem_set(spt_problem_approval,
                                STR("Spotify asks for your approval again, as every six months: S opens its page. Until then "
                                    "ix plays, but has no library, pages or search"));
        // as Spotify's own refusals are said, for the page that asked (relay_serve.c, client.c)
        error_set(err, "Response status code: 401 Unauthorized: S opens Spotify's page, to approve ix again");
    } else if (w->stop == nullptr || !retry_stopped(w->stop)) {
        struct buf text;
        buf_init(&text, a);
        buf_format(&text, "Can't renew the Spotify sign-in: %s", error_text(err).ptr);
        spt_session_problem_set(spt_problem_sign_in, buf_str(&text));
        buf_drop(&text);
    }
    return result;
}

struct web_sending {
    struct librespot_http *http;
    str access_token;
};

// One request, its turn come.
STATUS static enum status web_send(void *ctx, const struct spt_budget_ask *q, struct buf *out,
                                   struct librespot_web_refusal *refusal, struct error *err) {
    const struct web_sending *s = ctx;
    return librespot_web_api_request(s->http, s->access_token, q->method, q->endpoint, q->has_body, q->body, out,
                                     refusal, err);
}

STATUS enum status spt_web_session_call(const struct spt_web_session *w, str method, str endpoint, bool has_body,
                                        str body, struct buf *out, struct librespot_web_refusal *refusal,
                                        struct error *err) {
    struct allocator *a = platform_secret_heap(); // the token's copies: in no crash dump
    *refusal = (struct librespot_web_refusal){};
    struct spt_web_token t = {};
    enum status result = web_token_now(w, STR(""), &t, a, err);
    // again once, with a new token, when Spotify refuses this one
    for (int tries = 0; result == status_ok; tries++) {
        struct web_sending s = {.http = w->http, .access_token = buf_str(&t.access_token)};
        const struct spt_budget_ask q = {
            .method = method, .endpoint = endpoint, .has_body = has_body, .body = body, .at_once = w->at_once, .ctx = &s,
            .send = web_send};
        result = spt_budget_call(w->budget, &q, w->stop, out, refusal, err);
        if (result == status_ok || refusal->status != 401 || tries > 0) break;
        struct spt_web_token fresh = {};
        result = web_token_now(w, buf_str(&t.access_token), &fresh, a, err);
        decl_drop(&spt_web_token_decl, &t);
        t = fresh;
    }
    decl_drop(&spt_web_token_decl, &t);
    return result;
}

STATUS enum status spt_web_session_accepted(const struct spt_web_session *w, str method, str endpoint, bool has_body,
                                            str body, struct buf *out, struct error *err) {
    for (;;) {
        struct librespot_web_refusal refusal;
        if (spt_web_session_call(w, method, endpoint, has_body, body, out, &refusal, err) == status_ok) return status_ok;
        if (refusal.status != 429) return status_failed;
        const uint64_t seconds = spt_web_held_s(refusal.has_retry_after, refusal.retry_after_s);
        spt_log(spt_log_warn, "Spotify's rate limit holds %.*s %.*s; it is sent again in %llu s", (int)method.len,
                method.ptr, (int)endpoint.len, endpoint.ptr, (unsigned long long)seconds);
        spt_session_problem_wait(spt_problem_waiting, STR("Spotify's rate limit holds the session's requests"),
                                 seconds * 1000);
        if (!retry_pause(w->stop, seconds * 1000)) {
            error_set(err, SPT_STOPPED_HERE);
            return status_failed;
        }
    }
}

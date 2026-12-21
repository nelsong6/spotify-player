// The session's own Web API client (spotify-player 0.25.8's AppClient, its rspotify AuthCodePkceSpotify; SES-1020's
// P12b).
//
// Where it departs from rspotify: the token is read from ix/secrets at each call and written back when refreshed (no
// {client_id}_token.json beside the session); a 401 refreshes it once, as rspotify's refetch does, and any other
// failure is the HTTP side's (ix/librespot's, a 429's short wait taken there).
#include "web_session.h"

#include "base/dates.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "utils.h"

#include <secrets/declare.h>

DECL_DESCRIBE(spt_web_token, SPT_WEB_TOKEN_FIELDS);

// What the token endpoint answers.
#define SPT_WEB_ANSWER_FIELDS(X)                                                                                       \
    X(string, access_token, "access_token")                                                                            \
    X(i64, expires_in, "expires_in", .flags = DECL_DEFAULT)                                                            \
    X(opt(string), refresh_token, "refresh_token")                                                                     \
    X(opt(string), scope, "scope")
DECL_RECORD(spt_web_answer, SPT_WEB_ANSWER_FIELDS);
DECL_DESCRIBE(spt_web_answer, SPT_WEB_ANSWER_FIELDS);

// The Web API's token (ix/secrets' list: spotify-player/web-api-token), from the wad and made here at each refresh.
#define SPT_WEB_SECRETS(ONE, EACH) ONE(token, "spotify-player/web-api-token")
SECRETS_DECLARE(spt_web, "spotify-player", SPT_WEB_SECRETS);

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
    if (decl_json_read(&spt_web_answer_decl, answer, &got, a, err) != status_ok) {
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

// --- Over ix/secrets and the doors

// The token kept, read; false (err saying why) when there is none or it doesn't read.
STATUS static enum status web_token_read(struct spt_web_token *t, struct allocator *a, struct error *err) {
    struct secrets_value value;
    enum status result = secrets_read(spt_web_secret_token, &value, err);
    if (result == status_ok) {
        result = decl_json_read(&spt_web_token_decl, buf_str(&value.text), t, a, err);
    }
    secrets_value_drop(&value);
    return result;
}

// The token refreshed at accounts.spotify.com and kept again.
STATUS static enum status web_token_refresh(struct librespot_http *h, str client_id, struct spt_web_token *t,
                                            struct allocator *a, struct error *err) {
    if (!t->refresh_token.some) {
        error_set(err, "the Web API's token has no refresh token: it needs a sign-in in a browser (D2), not here yet");
        return status_failed;
    }
    struct buf answer;
    buf_init(&answer, a);
    enum status result = librespot_web_api_refresh(h, client_id, buf_str(&t->refresh_token.value), &answer, err);
    if (result == status_ok) {
        result = spt_web_token_refreshed(t, buf_str(&answer), platform_unix_ms(), a, err);
    }
    buf_drop(&answer);
    if (result == status_ok) {
        struct buf json;
        buf_init(&json, a);
        decl_json_write(&spt_web_token_decl, t, decl_json_compact, &json);
        struct error why;
        if (secrets_write(spt_web_secret_token, buf_str(&json), 0, &why) != status_ok) {
            spt_log(spt_log_warn, "The Web API's refreshed token wasn't kept: %s", error_text(&why).ptr);
        }
        buf_drop(&json);
    } else {
        spt_log(spt_log_warn, "The Web API's token wasn't refreshed: %s", error_text(err).ptr);
    }
    return result;
}

// One call at a time reads and refreshes the token: the PCs' requests come several at once, and a refresh ends the
// refresh token before it, so two at once would lose the sign-in.
static struct platform_mutex web_token_lock = PLATFORM_MUTEX_INIT;

// The token to send with, into t: the one kept, refreshed first when it has expired, or when it is still stale, the
// one Spotify refused (empty: none was).
STATUS static enum status web_token_now(struct librespot_http *h, str client_id, str stale, struct spt_web_token *t,
                                        struct allocator *a, struct error *err) {
    platform_mutex_lock(&web_token_lock);
    enum status result = web_token_read(t, a, err);
    if (result == status_ok && (spt_web_token_expired(t, platform_unix_ms()) ||
                                (stale.len > 0 && str_eq(buf_str(&t->access_token), stale)))) {
        result = web_token_refresh(h, client_id, t, a, err);
    }
    platform_mutex_unlock(&web_token_lock);
    return result;
}

STATUS enum status spt_web_session_ready(struct librespot_http *h, str client_id, struct error *err) {
    struct allocator *a = alloc_heap();
    struct spt_web_token t = {};
    enum status result = web_token_now(h, client_id, STR(""), &t, a, err);
    decl_drop(&spt_web_token_decl, &t);
    return result;
}

STATUS enum status spt_web_session_call(struct librespot_http *h, str client_id, str method, str endpoint, bool has_body,
                                        str body, struct buf *out, struct error *err) {
    struct allocator *a = alloc_heap();
    struct spt_web_token t = {};
    enum status result = web_token_now(h, client_id, STR(""), &t, a, err);
    if (result == status_ok) {
        const size_t had = out->len;
        bool unauthorized = false;
        result = librespot_web_api_request(h, buf_str(&t.access_token), method, endpoint, has_body, body, out,
                                           &unauthorized, err);
        if (result != status_ok && unauthorized) {
            struct spt_web_token fresh = {};
            result = web_token_now(h, client_id, buf_str(&t.access_token), &fresh, a, err);
            decl_drop(&spt_web_token_decl, &t);
            t = fresh;
            if (result == status_ok) {
                out->len = had;
                result = librespot_web_api_request(h, buf_str(&t.access_token), method, endpoint, has_body, body, out,
                                                   &unauthorized, err);
            }
        }
    }
    decl_drop(&spt_web_token_decl, &t);
    return result;
}

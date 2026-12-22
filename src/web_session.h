// The session's own Web API client (SES-1020's P12b): spotify-player 0.25.8's rspotify AuthCodePkceSpotify under the
// account's client_id (the hub's D2), its token rspotify's {client_id}_token.json, kept in ix/secrets
// (spotify-player/web-api-token, which the wad brings from spt-session's cache and the session writes again at each
// refresh). The requests go through ix/librespot's web_api and accounts doors (librespot_web_api_*).
//
// When Spotify ends the refresh token (after about six months), the sign-in in a browser is D2's loopback_given door,
// which isn't here: until then each call fails, saying so.
#ifndef SPT_WEB_SESSION_H
#define SPT_WEB_SESSION_H

#include "base.h"
#include "budget.h"
#include "decl.h"
#include "librespot.h"

// rspotify's Token, field for field as it writes it: expires_in in seconds, expires_at RFC 3339 in UTC, scope the
// scopes space-separated.
#define SPT_WEB_TOKEN_FIELDS(X)                                                                                        \
    X(string, access_token, "access_token")                                                                            \
    X(i64, expires_in, "expires_in")                                                                                   \
    X(opt(string), expires_at, "expires_at")                                                                           \
    X(opt(string), refresh_token, "refresh_token")                                                                     \
    X(string, scope, "scope", .flags = DECL_DEFAULT)
DECL_RECORD(spt_web_token, SPT_WEB_TOKEN_FIELDS);

// Token::is_expired: no expires_at, one that doesn't read, or within 10 s of now (unix ms).
bool spt_web_token_expired(const struct spt_web_token *t, int64_t now_ms);
// The token as a refresh answered it (Spotify's JSON: access_token, expires_in, and refresh_token and scope when
// it gives them): expires_at now + expires_in; the refresh token and scopes kept when the answer has none. Fails on
// an answer without an access token.
STATUS enum status spt_web_token_refreshed(struct spt_web_token *t, str answer, int64_t now_ms, struct allocator *a,
                                           struct error *err);

// What the session's requests go through: its HTTP side, the account's client id, the budget they all share and what
// ends their waits.
struct spt_web_session {
    struct librespot_http *http;
    str client_id;
    struct spt_budget *budget;
    struct retry_stop *stop;
    bool at_once; // its requests are refused, rather than held here, when their turn isn't now
};
// A Web API request as the session sends it, under the budget (budget.h): the token read from ix/secrets, refreshed
// first when it has expired (and kept again), and once more when Spotify answers 401; its answer's body appended to
// out. endpoint is after /v1/. *refusal says what a refused one was answered (a 429's Retry-After: the caller's to
// wait out).
STATUS enum status spt_web_session_call(const struct spt_web_session *w, str method, str endpoint, bool has_body,
                                        str body, struct buf *out, struct librespot_web_refusal *refusal,
                                        struct error *err);
// until_accepted: the same, sent again once each refusal for the rate limit has passed, for as long as it takes; it
// ends by its answer, any other failure, or w->stop.
STATUS enum status spt_web_session_accepted(const struct spt_web_session *w, str method, str endpoint, bool has_body,
                                            str body, struct buf *out, struct error *err);
// lib.rs's refresh_token at the session's start: the token refreshed when it has expired, and kept.
STATUS enum status spt_web_session_ready(struct librespot_http *h, str client_id, struct error *err);

#endif

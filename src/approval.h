// A new approval, asked of the account's owner on Spotify's page in this PC's browser (SES-1020's D2). Spotify ends one
// six months after it was given: the Web API's token (sign_in.h) is renewed no more then, so the library, the pages, the
// search and the likes are away. Playing goes on, as it has a sign-in of its own (spotify-player/credentials).
//
// The page sends the browser back to this PC with a code, which only who opened the page can trade (PKCE): the PC gives
// both to the session (relay.h's spt_relay_approve), which trades them and keeps the new token for every PC.
#ifndef SPT_APPROVAL_H
#define SPT_APPROVAL_H

#include "base.h"
#include "decl.h"

#include <retry.h>

// The account's own app at Spotify, whose Web API token spotify-player/web-api-token is (spt-session's app.toml's
// client_id): it names the app, and is no secret.
#define SPT_WEB_CLIENT_ID "ef314e67c1d6463cad275eb0ace58c2b"

// What the page sent the browser back with, the address it was sent to, and the verifier of the page's challenge.
#define SPT_APPROVAL_FIELDS(X)                                                                                         \
    X(string, code, "code")                                                                                            \
    X(string, redirect_uri, "redirect_uri")                                                                            \
    X(string, verifier, "verifier")
DECL_RECORD(spt_approval, SPT_APPROVAL_FIELDS);

// How long the page is waited for.
#define SPT_APPROVAL_MS ((uint64_t)10 * 60 * 1000)

// Opens the page in this PC's browser and waits until it has sent the browser back. *out is the approval, its memory
// platform_secret_heap()'s; with no code in it, another one asked for later has taken this one's place, which opened the
// page anew. Fails when the owner didn't agree, the page didn't come back, or stop is stopped.
STATUS enum status spt_approval_ask(struct spt_approval *out, struct retry_stop *stop, struct error *err);

#endif

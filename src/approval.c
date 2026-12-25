// A new approval, asked of the account's owner on Spotify's page (approval.h).
#include "approval.h"

#include "base/codec.h"
#include "relay.h"
#include "spt_doors.h"

#include <platform/core.h>
#include <platform/process.h>
#include <platform/secret.h>
#include <platform/thread.h>
#include <serve.h>
#include <stdatomic.h>

// Where the page sends the browser back to: the one address the app has at Spotify.
#define APPROVAL_PORT 8989
#define APPROVAL_PATH "/login"
#define APPROVAL_BACK "http://127.0.0.1:8989" APPROVAL_PATH
// What the session asks of the Web API: the old program's (spotify-player 0.25.8's client/mod.rs).
#define APPROVAL_SCOPES                                                                                                \
    "user-read-playback-state user-modify-playback-state user-read-currently-playing app-remote-control streaming "    \
    "playlist-read-private playlist-read-collaborative playlist-modify-private playlist-modify-public "                \
    "user-follow-modify user-follow-read user-read-playback-position user-top-read user-read-recently-played "         \
    "user-library-modify user-library-read"

DECL_DESCRIBE(spt_approval, SPT_APPROVAL_FIELDS);

struct approval_wait {
    uint64_t number;
    struct buf state;           // the page's own: a browser without it isn't back from it
    struct platform_mutex lock; // guards what follows
    bool back;                  // the browser is, with
    struct buf code;            // the code, or
    struct buf why;             // Spotify's word for why there is none ("access_denied")
};

static struct retry_ready *_Atomic approval_ready; // told as a browser is back or another ask begins; the process's
static atomic_uint_fast64_t approval_asks;         // the newest is the one waited for
static struct platform_mutex approval_turn = PLATFORM_MUTEX_INIT; // one has the port at a time

static struct retry_ready *approval_told(void) {
    struct retry_ready *r = atomic_load(&approval_ready);
    if (r == nullptr) {
        struct retry_ready *made = retry_ready_new_on(alloc_process());
        r = atomic_compare_exchange_strong(&approval_ready, &r, made) ? made : r;
    }
    return r;
}

static bool approval_over(void *ctx) {
    struct approval_wait *w = ctx;
    platform_mutex_lock(&w->lock);
    const bool back = w->back;
    platform_mutex_unlock(&w->lock);
    return back || atomic_load(&approval_asks) != w->number;
}

static void approval_page(struct serve_request *req, uint16_t status, const char *says) {
    struct buf page;
    buf_init(&page, alloc_heap());
    buf_format(&page,
               "<!doctype html><meta charset=utf-8><title>ix</title>"
               "<body style=\"font:16px system-ui;margin:4em auto;max-width:32em\"><p>%s</p>",
               says);
    const struct serve_field nothing_loaded = {STR("Content-Security-Policy"),
                                               STR("default-src 'none'; style-src 'unsafe-inline'")};
    serve_reply(req, status, STR("text/html; charset=utf-8"), buf_str(&page), &nothing_loaded, 1);
    buf_drop(&page);
}

// One request to the port, on a thread of its connection's.
static void approval_came(void *ctx, struct serve_request *req) {
    struct approval_wait *w = ctx;
    if (!str_eq(req->method, STR("GET")) || !str_eq(req->path, STR(APPROVAL_PATH))) {
        approval_page(req, 404, "There is nothing here."); // the browser's ask for an icon
        return;
    }
    struct buf state, code, why;
    buf_init(&state, alloc_heap());
    buf_init(&code, platform_secret_heap());
    buf_init(&why, alloc_heap());
    if (!serve_query_get(req->query, STR("state"), &state) || !str_eq(buf_str(&state), buf_str(&w->state))) {
        approval_page(req, 400, "This page is of an earlier try, which ix no longer waits for. The newer one counts.");
    } else {
        const bool agreed = serve_query_get(req->query, STR("code"), &code) && code.len > 0;
        if (!agreed) (void)serve_query_get(req->query, STR("error"), &why);
        platform_mutex_lock(&w->lock);
        if (!w->back) {
            buf_put(&w->code, buf_str(&code));
            buf_put(&w->why, buf_str(&why));
            w->back = true;
        }
        platform_mutex_unlock(&w->lock);
        approval_page(req, 200, agreed ? "ix has what it needs. You can close this page."
                                       : "Spotify sent no approval. S in ix's music opens its page again.");
        retry_ready_tell(approval_told());
    }
    buf_drop(&why);
    buf_drop(&code);
    buf_drop(&state);
}

// 256 bits nobody can guess, as text a URL takes as it is, appended.
STATUS static enum status approval_random(struct buf *out, struct error *err) {
    uint8_t bytes[32];
    if (platform_random(bytes, sizeof bytes, err) != status_ok) return status_failed;
    base64_encode(out, base64_url_raw, (str){(const char *)bytes, sizeof bytes});
    return status_ok;
}

static void approval_url(struct buf *out, str verifier, str state) {
    const struct sha256_digest digest = sha256_str(verifier);
    struct buf challenge;
    buf_init(&challenge, alloc_heap());
    base64_encode(&challenge, base64_url_raw, (str){(const char *)digest.bytes, sizeof digest.bytes});
    buf_put(out, STR("https://accounts.spotify.com/authorize?response_type=code&client_id=" SPT_WEB_CLIENT_ID
                     "&code_challenge_method=S256&code_challenge="));
    buf_put(out, buf_str(&challenge));
    buf_put(out, STR("&state="));
    buf_put(out, state);
    buf_put(out, STR("&redirect_uri="));
    spt_form_encode(out, STR(APPROVAL_BACK));
    buf_put(out, STR("&scope="));
    spt_form_encode(out, STR(APPROVAL_SCOPES));
    buf_drop(&challenge);
}

// The browser's coming back waited for, once the page is open.
STATUS static enum status approval_wait_for(struct approval_wait *w, str verifier, struct retry_stop *stop,
                                            struct error *err) {
    struct decl_door_open door;
    if (spt_door_approval(nullptr, APPROVAL_PORT, &door, err) != status_ok) return status_failed;
    struct serve_server server;
    const struct serve_options options = {
        .max_head = 8U << 10, .head_ms = 10'000, .write_ms = 10'000, .max_open = 16, .thread = "spt approval"};
    if (serve_start(&server, &door, &options, approval_came, w, err) != status_ok) return status_failed;
    struct buf url;
    buf_init(&url, alloc_heap());
    approval_url(&url, verifier, buf_str(&w->state));
    enum status st = platform_open_outside_args(buf_str(&url), nullptr, 0, STR(""), err);
    if (st == status_ok) {
        st = retry_ready_wait(approval_told(), STR("Spotify's page"), SPT_APPROVAL_MS, stop, approval_over, w, err);
        if (st != status_ok && !retry_stopped(stop)) error_set(err, "the page was open for ten minutes without an answer");
    }
    buf_drop(&url);
    serve_stop(&server); // none of its threads is in w any more
    return st;
}

STATUS enum status spt_approval_ask(struct spt_approval *out, struct retry_stop *stop, struct error *err) {
    *out = (struct spt_approval){};
    buf_init(&out->code, platform_secret_heap());
    buf_init(&out->redirect_uri, platform_secret_heap());
    buf_init(&out->verifier, platform_secret_heap());
    struct approval_wait w = {.number = atomic_fetch_add(&approval_asks, 1) + 1};
    platform_mutex_init(&w.lock);
    buf_init(&w.state, alloc_heap());
    buf_init(&w.code, platform_secret_heap());
    buf_init(&w.why, alloc_heap());
    retry_ready_tell(approval_told()); // the one before lets go of the port
    platform_mutex_lock(&approval_turn);
    enum status st = approval_random(&out->verifier, err);
    if (st == status_ok) st = approval_random(&w.state, err);
    if (st == status_ok && !approval_over(&w)) { // else a later ask came meanwhile, which opens the page
        st = approval_wait_for(&w, buf_str(&out->verifier), stop, err);
    }
    platform_mutex_unlock(&approval_turn);
    if (st == status_ok && w.back && w.code.len == 0) {
        error_set(err, "it wasn't given (%.*s)", (int)w.why.len, w.why.ptr);
        st = status_failed;
    }
    buf_put(&out->redirect_uri, STR(APPROVAL_BACK));
    buf_put(&out->code, buf_str(&w.code));
    buf_drop(&w.why);
    buf_drop(&w.code);
    buf_drop(&w.state);
    platform_mutex_finish(&w.lock);
    if (st != status_ok) decl_drop(&spt_approval_decl, out);
    return st;
}

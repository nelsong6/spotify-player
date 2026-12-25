// The Spotify sign-in's renewal (src/sign_in.c, SES-1020), against a stand-in for Spotify's token endpoint on loopback that
// answers when it is let, and a stand-in for home. Every token is made up. What would lose the sign-in for good:
// - a stop while Spotify's answer is on its way: the caller goes at once, the new token is kept all the same, and the job
//   isn't let go before home has it;
// - a renewal begun once the job may go, or from a token another PC has renewed already;
// - an approval Spotify has ended, taken for a fault that passes, or a new one's token not kept in its place.
// And the requests sent with it (web_session.c), refused: a 401 renews it and asks again; Spotify's reason comes with a
// refusal that has one; and after a 429 nothing more is sent until its Retry-After has passed.
#include "check.h"
#include "platform.h"
#include "sign_in.h"
#include "web_session.h"

#include <platform/core.h>
#include <platform/ipc.h>
#include <platform/thread.h>
#include <secrets/declare.h>
#include <stdatomic.h>
#include <string.h>

#define TEST_SECRETS(ONE, EACH) ONE(token, "spotify-player/web-api-token")
SECRETS_DECLARE(test, "spotify-player", TEST_SECRETS);

// ---- what stands in for Spotify

static struct {
    struct platform_tcp_listener listener;
    uint16_t port;
    atomic_uint asked;
    atomic_bool answers; // else an ask waits
    atomic_bool over;    // the approval is: a renewal is refused, a code still trades
    struct retry_ready *ready;
} spotify;

static bool spotify_answers(void *ctx) {
    (void)ctx;
    return atomic_load(&spotify.answers);
}

static bool has(str s, str part) { return str_find(s, part) < s.len; }

// What the Web API answers its next requests, in order.
static const char *const web_answers[] = {
    "401 Unauthorized\r\nContent-Length: 0",
    "200 OK\r\nContent-Length: 2\r\n\r\n{}",
    "403 Forbidden\r\nContent-Length: 38\r\n\r\n{\"error\":{\"message\":\"Made-up reason\"}}",
    "403 Forbidden\r\nContent-Length: 0",
    "429 Too Many Requests\r\nRetry-After: 700\r\nContent-Length: 0",
};
static atomic_uint web_asked;

static void web_answer(struct platform_stream s) {
    const unsigned n = atomic_fetch_add(&web_asked, 1);
    CHECK(n < sizeof web_answers / sizeof *web_answers);
    if (n >= sizeof web_answers / sizeof *web_answers) return;
    const char *answer = web_answers[n];
    struct buf out;
    struct error err;
    buf_init(&out, alloc_heap());
    const size_t body = str_find(str_from(answer), STR("\r\n\r\n"));
    buf_format(&out, "HTTP/1.1 %.*s\r\nConnection: close\r\n\r\n%s", (int)body, answer,
               body < strlen(answer) ? &answer[body + 4] : "");
    (void)platform_stream_write_all(s, buf_str(&out), &err);
    buf_drop(&out);
}

// One ask at a time: read to its form's end (its client id is the last), and answered with the next made-up token.
static void spotify_run(void *arg) {
    (void)arg;
    struct platform_stream s;
    struct error err;
    while (platform_tcp_accept(&spotify.listener, &s, &err) == status_ok) {
        struct buf in;
        buf_init(&in, alloc_heap());
        char chunk[2048];
        size_t got = 1;
        enum platform_stream_failure why;
        while (got > 0 && !has(buf_str(&in), STR("client_id=made-up-app")) &&
               platform_stream_read_within(s, chunk, sizeof chunk, 5000, &got, &why, &err) == status_ok) {
            buf_put(&in, (str){chunk, got});
            if (has(buf_str(&in), STR(" /v1/")) && has(buf_str(&in), STR("\r\n\r\n"))) break;
        }
        if (has(buf_str(&in), STR(" /v1/"))) {
            web_answer(s);
            buf_drop(&in);
            platform_stream_close(&s);
            continue;
        }
        const unsigned n = atomic_fetch_add(&spotify.asked, 1) + 1;
        CHECK(has(buf_str(&in), STR("POST /api/token ")));
        const bool trades = has(buf_str(&in), STR("grant_type=authorization_code&code=made-up-code&redirect_uri=http%3A%2F%2F"
                                                  "127.0.0.1%3A8989%2Flogin&code_verifier=made-up-verifier&"));
        retry_ready_tell(spotify.ready);
        CHECK(retry_ready_wait(spotify.ready, STR("the test"), 10000, nullptr, spotify_answers, nullptr, &err) == status_ok);
        struct buf body, out;
        buf_init(&body, alloc_heap());
        buf_init(&out, alloc_heap());
        const bool refuses = atomic_load(&spotify.over) && !trades;
        if (refuses) {
            buf_put(&body, STR("{\"error\":\"invalid_grant\",\"error_description\":\"Made-up words\"}"));
        } else {
            buf_format(&body, "{\"access_token\":\"made-up-%u\",\"expires_in\":3600,\"refresh_token\":\"made-up-next-%u\"}", n, n);
        }
        buf_format(&out, "HTTP/1.1 %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                   refuses ? "400 Bad Request" : "200 OK", body.len);
        buf_put(&out, buf_str(&body));
        (void)platform_stream_write_all(s, buf_str(&out), &err);
        buf_drop(&out);
        buf_drop(&body);
        buf_drop(&in);
        platform_stream_close(&s);
    }
}

// ---- what stands in for home, and the World

static atomic_bool home_down;
static atomic_bool home_newer; // home has a token another PC renewed
static atomic_int losing;

static void keep(const char *access, const char *refresh, const char *expires_at) {
    struct buf json;
    struct error err;
    buf_init(&json, alloc_heap());
    buf_format(&json, "{\"access_token\":\"%s\",\"expires_in\":3600,\"expires_at\":\"%s\",\"refresh_token\":\"%s\",\"scope\":\"\"}",
               access, expires_at, refresh);
    CHECK(secrets_write(test_secret_token, buf_str(&json), 0, &err) == status_ok);
    buf_drop(&json);
}

STATUS static enum status home_same(void *ctx, struct error *err) {
    (void)ctx;
    if (atomic_load(&home_down)) {
        error_set(err, "no PC answered");
        return status_failed;
    }
    if (atomic_exchange(&home_newer, false)) {
        keep("made-up-other", "made-up-other-next", "2126-01-01T00:00:00Z");
    }
    return status_ok;
}

static void world_busy(void *ctx, str what) {
    (void)ctx;
    CHECK(str_eq(what, STR("the Spotify sign-in")));
    atomic_fetch_add(&losing, 1);
}

static void world_done(void *ctx) {
    (void)ctx;
    atomic_fetch_sub(&losing, 1);
}

static void door_post(void *ctx, struct lang_envelope *e) {
    (void)ctx;
    lang_envelope_free(e);
}

// ---- the tests

static bool kept_is(const char *access) {
    struct spt_web_token t = {};
    struct error err;
    const bool is = spt_sign_in_token(&t, alloc_heap(), &err) == status_ok &&
                    str_eq(buf_str(&t.access_token), str_from(access));
    decl_drop(&spt_web_token_decl, &t);
    return is;
}

struct caller {
    struct spt_sign_in *s;
    struct retry_stop *stop;
    enum status came;
    struct error err;
};

static void caller_run(void *arg) {
    struct caller *c = arg;
    c->came = spt_sign_in_renew(c->s, STR(""), c->stop, &c->err);
}

static bool within(bool (*cond)(struct spt_sign_in *s), struct spt_sign_in *s, struct retry_stop *pause) {
    for (const uint64_t end = platform_timer_ms() + 10000; platform_timer_ms() < end;) {
        if (cond(s)) return true;
        (void)retry_pause(pause, 10);
    }
    return cond(s);
}

static bool asked_once(struct spt_sign_in *s) { return (void)s, atomic_load(&spotify.asked) == 1; }
static bool kept_first(struct spt_sign_in *s) { return (void)s, kept_is("made-up-1"); }
static bool nothing_to_lose(struct spt_sign_in *s) { return (void)s, atomic_load(&losing) == 0; }

static void refused(struct spt_sign_in *s, const struct librespot_http_stand_in *stand_in, struct retry_stop *stop) {
    struct error err;
    const struct librespot_http_config config = {.device_id = STR("made-up-device"), .stand_in = stand_in};
    const struct spt_web_session w = {.http = librespot_http_new(&config),
                                      .sign_in = s,
                                      .budget = spt_budget_new(alloc_heap(), &spt_budget_pace_spotify),
                                      .stop = stop};
    struct librespot_web_refusal refusal;
    struct buf out;
    buf_init(&out, alloc_heap());
    // refused for its token: renewed, and asked again
    CHECK(spt_web_session_call(&w, STR("GET"), STR("one"), false, STR(""), &out, &refusal, &err) == status_ok);
    CHECK(str_eq(buf_str(&out), STR("{}")) && atomic_load(&web_asked) == 2 && kept_is("made-up-3"));
    // refused with a reason, and with nothing
    CHECK(spt_web_session_call(&w, STR("GET"), STR("two"), false, STR(""), &out, &refusal, &err) == status_failed);
    CHECK(refusal.status == 403 && has(error_text(&err), STR("Made-up reason")));
    CHECK(spt_web_session_call(&w, STR("GET"), STR("three"), false, STR(""), &out, &refusal, &err) == status_failed);
    CHECK(refusal.status == 403 && has(error_text(&err), STR("403")));
    // refused for the rate limit: the next one isn't sent
    CHECK(spt_web_session_call(&w, STR("GET"), STR("four"), false, STR(""), &out, &refusal, &err) == status_failed);
    CHECK(refusal.status == 429 && refusal.has_retry_after && refusal.retry_after_s == 700);
    CHECK(spt_web_session_call(&w, STR("GET"), STR("five"), false, STR(""), &out, &refusal, &err) == status_failed);
    CHECK(refusal.status == 429 && refusal.has_retry_after && atomic_load(&web_asked) == 5);
    buf_drop(&out);
    spt_budget_free(w.budget);
    librespot_http_free(w.http);
}

static void put(struct buf *b, const char *text) {
    buf_init(b, alloc_heap());
    buf_put(b, str_from(text));
}

// Spotify ends the approval: it is asked once, and says so; a new approval's token takes the old one's place.
static void approval_over(struct spt_sign_in *s, struct retry_stop *stop) {
    struct error err;
    const unsigned asked = atomic_load(&spotify.asked);
    atomic_store(&spotify.over, true);
    keep("made-up-old", "made-up-ended", "2020-01-01T00:00:00Z");
    CHECK(!spt_sign_in_over(s));
    CHECK(spt_sign_in_renew(s, STR(""), stop, &err) == status_failed && spt_sign_in_over(s));
    CHECK(spt_sign_in_renew(s, STR(""), stop, &err) == status_failed && spt_sign_in_over(s));
    CHECK(atomic_load(&spotify.asked) == asked + 1 && kept_is("made-up-old"));
    struct spt_approval approval;
    put(&approval.code, "another-code");
    put(&approval.redirect_uri, "http://127.0.0.1:8989/login");
    put(&approval.verifier, "made-up-verifier");
    CHECK(spt_sign_in_approve(s, &approval, stop, &err) == status_failed); // refused as no code it gave
    CHECK(atomic_load(&spotify.asked) == asked + 2 && kept_is("made-up-old"));
    buf_clear(&approval.code);
    buf_put(&approval.code, STR("made-up-code"));
    CHECK(spt_sign_in_approve(s, &approval, stop, &err) == status_ok && !spt_sign_in_over(s));
    CHECK(atomic_load(&spotify.asked) == asked + 3 && !kept_is("made-up-old"));
    CHECK(spt_sign_in_renew(s, STR(""), stop, &err) == status_ok); // the new one is good
    CHECK(atomic_load(&spotify.asked) == asked + 3);
    decl_drop(&spt_approval_decl, &approval);
    atomic_store(&spotify.over, false);
}

int main(void) {
    alloc_heap_set_default(alloc_process()); // the sign-in lasts as long as its ix
    platform_saves_dir_for_test();
    secrets_for_test();
    struct error err;
    struct retry_stop *pause = retry_stop_new();
    spotify.ready = retry_ready_new_on(alloc_process());
    bool in_use = false;
    struct platform_thread *serving = nullptr;
    CHECK(platform_tcp_listen(0, &spotify.listener, &spotify.port, &in_use, &err) == status_ok);
    CHECK(platform_thread_start(spotify_run, nullptr, 0, "stand-in", &serving, &err) == status_ok);
    struct lang_door *door = lang_door_new(alloc_process(), door_post, nullptr);
    struct lang_world *world = nullptr;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(alloc_process(), door, nullptr, &world, &werr) == status_ok);
    lang_world_on_busy(world, &(struct lang_world_busy_calls){.busy = world_busy, .done = world_done});
    const struct librespot_http_stand_in stand_in = {.port = spotify.port};
    struct spt_sign_in *s = spt_sign_in_new(&(struct spt_sign_in_config){.a = alloc_process(),
                                                                         .client_id = STR("made-up-app"),
                                                                         .stand_in = &stand_in,
                                                                         .world = world,
                                                                         .same = home_same});
    struct caller c = {.s = s, .stop = retry_stop_new()};

    // No session here: none begins.
    keep("made-up-old", "made-up-refresh", "2020-01-01T00:00:00Z");
    CHECK(spt_sign_in_renew(s, STR(""), c.stop, &err) == status_failed);
    spt_sign_in_opens(s);
    // Home out of reach: this PC's token may be an old one, so Spotify isn't asked.
    atomic_store(&home_down, true);
    CHECK(spt_sign_in_renew(s, STR(""), c.stop, &err) == status_failed);
    CHECK(atomic_load(&spotify.asked) == 0 && kept_is("made-up-old"));
    // Another PC renewed it: that one is used, and Spotify isn't asked.
    atomic_store(&home_down, false);
    atomic_store(&home_newer, true);
    CHECK(spt_sign_in_renew(s, STR(""), c.stop, &err) == status_ok);
    CHECK(atomic_load(&spotify.asked) == 0 && kept_is("made-up-other"));

    // A stop between the ask and its answer.
    keep("made-up-old", "made-up-refresh", "2020-01-01T00:00:00Z");
    struct platform_thread *calling = nullptr;
    CHECK(platform_thread_start(caller_run, &c, 0, "caller", &calling, &err) == status_ok);
    CHECK(within(asked_once, s, pause));
    CHECK(!spt_sign_in_may_end(s) && atomic_load(&losing) == 1);
    spt_sign_in_closes(s);
    retry_stop_now(c.stop);
    platform_thread_join(calling);
    CHECK(c.came == status_failed);
    atomic_store(&home_down, true);
    atomic_store(&spotify.answers, true);
    retry_ready_tell(spotify.ready);
    CHECK(within(kept_first, s, pause));
    CHECK(!spt_sign_in_may_end(s) && atomic_load(&losing) == 1); // here alone
    atomic_store(&home_down, false);
    CHECK(within(spt_sign_in_may_end, s, pause));
    CHECK(within(nothing_to_lose, s, pause));

    // Once the job may go none begins, though Spotify refused this token; the next session here renews it.
    struct retry_stop *stop = retry_stop_new();
    CHECK(spt_sign_in_renew(s, STR("made-up-1"), stop, &err) == status_failed);
    CHECK(atomic_load(&spotify.asked) == 1);
    spt_sign_in_opens(s);
    CHECK(spt_sign_in_renew(s, STR("made-up-1"), stop, &err) == status_ok);
    CHECK(atomic_load(&spotify.asked) == 2 && kept_is("made-up-2"));
    refused(s, &stand_in, stop);
    approval_over(s, stop);
    CHECK(spt_sign_in_end(s, 5000));
    CHECK(spt_sign_in_renew(s, STR("made-up-2"), stop, &err) == status_failed); // ix ends

    platform_tcp_listener_stop(&spotify.listener);
    platform_thread_join(serving);
    platform_tcp_listener_close(&spotify.listener);
    retry_stop_free(stop);
    retry_stop_free(c.stop);
    retry_stop_free(pause);
    secrets_for_test(); // its save closed
    return check_end("sign_in_test");
}

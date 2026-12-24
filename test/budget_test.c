// The session's budget for Spotify's Web API (src/budget.c, SES-1020's P14), on a pace of its own small enough to
// wait for (3 requests in 300 ms), Spotify made up:
// - identical GETs at once are one request, and one just answered answers the next; another's failure is shared too,
//   but a refusal of the token isn't: that one is sent again;
// - each request waits its turn, and one whose turn is too far off is refused with the time to it;
// - a Retry-After holds every request until it has passed, each refused with the time left;
// - the library's answers are kept until a refresh or a change to them.
#include "budget.h"
#include "check.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "problem.h"

#include <stdatomic.h>

static struct {
    _Atomic int sent;
    uint64_t takes_ms; // how long an answer takes
    uint16_t refuses;  // the status the next one is refused with, or 0
    bool cut;          // the next one's answer never comes
    uint64_t retry_after_s;
} spotify;
static struct retry_stop *stop;

STATUS static enum status spotify_send(void *ctx, const struct spt_budget_ask *q, struct buf *out,
                                       struct librespot_web_refusal *refusal, struct error *err) {
    (void)ctx, (void)q;
    const int n = atomic_fetch_add(&spotify.sent, 1) + 1;
    if (spotify.takes_ms > 0) (void)retry_pause(stop, spotify.takes_ms);
    if (spotify.cut) {
        error_set(err, "made up: the connection was cut");
        return status_failed;
    }
    if (spotify.refuses != 0) {
        *refusal = (struct librespot_web_refusal){
            .status = spotify.refuses, .has_retry_after = spotify.refuses == 429, .retry_after_s = spotify.retry_after_s};
        error_set(err, "Response status code: %u", (unsigned)spotify.refuses);
        return status_failed;
    }
    buf_format(out, "answer %d", n);
    return status_ok;
}

// The request's outcome: its answer, or "status wait".
static void ask(struct spt_budget *b, str method, str endpoint, bool at_once, struct buf *out) {
    const struct spt_budget_ask q = {.method = method, .endpoint = endpoint, .at_once = at_once, .send = spotify_send};
    struct librespot_web_refusal refusal;
    struct error err;
    buf_clear(out);
    if (spt_budget_call(b, &q, stop, out, &refusal, &err) != status_ok) {
        buf_clear(out);
        buf_format(out, "%u %llu", (unsigned)refusal.status, (unsigned long long)refusal.retry_after_s);
    }
}

#define ASK(b, method, endpoint, want)                                                                                 \
    do {                                                                                                               \
        ask((b), STR(method), STR(endpoint), false, &out);                                                             \
        CHECK(str_eq(buf_str(&out), STR(want)));                                                                       \
    } while (0)

struct asker {
    struct spt_budget *b;
    struct buf out;
};

static void ask_run(void *arg) {
    struct asker *k = arg;
    ask(k->b, STR("GET"), STR("me/player"), false, &k->out);
}

static const struct spt_budget_pace wide = {
    .per_window = 100, .window_ms = 1000, .per_hour = 200, .hour_ms = 1000, .same_ms = 100, .hold_ms = 5000};

static void identical_ones(void) {
    struct spt_budget *b = spt_budget_new(alloc_heap(), &wide);
    struct buf out;
    buf_init(&out, alloc_heap());
    struct asker askers[4];
    struct platform_thread *threads[4] = {0};
    struct error err;
    atomic_store(&spotify.sent, 0);
    spotify.takes_ms = 200;
    for (size_t i = 0; i < 4; i++) {
        askers[i].b = b;
        buf_init(&askers[i].out, alloc_heap());
        CHECK(platform_thread_start(ask_run, &askers[i], 0, "asker", &threads[i], &err) == status_ok);
    }
    for (size_t i = 0; i < 4; i++) {
        platform_thread_join(threads[i]);
        CHECK(str_eq(buf_str(&askers[i].out), STR("answer 1")));
        buf_drop(&askers[i].out);
    }
    spotify.takes_ms = 0;
    CHECK(atomic_load(&spotify.sent) == 1);
    (void)retry_pause(stop, 120);
    ASK(b, "GET", "me/player", "answer 2");
    ASK(b, "GET", "search?q=a&type=track", "answer 3");
    ASK(b, "GET", "search?type=track&q=a", "answer 3"); // its query in another order
    ASK(b, "POST", "me/player/next", "answer 4");
    ASK(b, "POST", "me/player/next", "answer 5"); // a press is a press
    spotify.refuses = 404;
    ASK(b, "GET", "me/none", "404 0");
    ASK(b, "GET", "me/none", "404 0");
    CHECK(atomic_load(&spotify.sent) == 6);
    spotify.refuses = 401;
    ASK(b, "GET", "me/", "401 0");
    spotify.refuses = 0;
    ASK(b, "GET", "me/", "answer 8");
    buf_drop(&out);
    spt_budget_free(b);
}

static void the_turns(void) {
    const struct spt_budget_pace pace = {
        .per_window = 3, .window_ms = 300, .per_hour = 5, .hour_ms = 60'000, .same_ms = 1, .hold_ms = 1000};
    struct spt_budget *b = spt_budget_new(alloc_heap(), &pace);
    struct buf out;
    buf_init(&out, alloc_heap());
    atomic_store(&spotify.sent, 0);
    const uint64_t start = platform_timer_ms();
    ASK(b, "POST", "a", "answer 1");
    ASK(b, "POST", "b", "answer 2");
    ASK(b, "POST", "c", "answer 3");
    CHECK(platform_timer_ms() - start < 250);
    ask(b, STR("GET"), STR("d"), true, &out); // not worth a wait: refused with the second it is
    CHECK(str_eq(buf_str(&out), STR("429 1")));
    ASK(b, "POST", "d", "answer 4"); // the fourth waits for the window
    CHECK(platform_timer_ms() - start >= 290);
    ASK(b, "POST", "e", "answer 5");
    ask(b, STR("POST"), STR("f"), false, &out); // the hour's are spent: refused, with about a minute to wait
    CHECK(str_starts_with(buf_str(&out), STR("429 ")) && out.len == 6 && atomic_load(&spotify.sent) == 5);
    struct spt_problems now = {0};
    spt_session_problems_current(&now, alloc_heap());
    CHECK(now.items.len == 1 && now.items.items[0].kind.kind == spt_problem_waiting && now.items.items[0].until_ms.some);
    decl_drop(&spt_problems_decl, &now);
    buf_drop(&out);
    spt_budget_free(b);
}

static void spotify_refuses(void) {
    struct spt_budget *b = spt_budget_new(alloc_heap(), &wide);
    struct buf out;
    buf_init(&out, alloc_heap());
    atomic_store(&spotify.sent, 0);
    ASK(b, "GET", "me/playlists?limit=50&offset=0", "answer 1");
    spotify.refuses = 429;
    spotify.retry_after_s = 1;
    ASK(b, "GET", "me/player", "429 1");
    spotify.refuses = 0;
    ask(b, STR("POST"), STR("me/player/next"), false, &out); // not sent: 1 s and a second more
    CHECK(str_eq(buf_str(&out), STR("429 2")) && atomic_load(&spotify.sent) == 2);
    ASK(b, "GET", "me/playlists?offset=0&limit=50", "answer 1"); // kept
    CHECK(spt_web_held_s(true, 1) == 2 && spt_web_held_s(false, 0) == 6);
    (void)retry_pause(stop, spt_web_held_s(true, 1) * 1000);
    ASK(b, "POST", "me/player/next", "answer 3");
    buf_drop(&out);
    spt_budget_free(b);
}

static void the_library(void) {
    struct spt_budget_pace pace = wide;
    pace.same_ms = 0;
    struct spt_budget *b = spt_budget_new(alloc_heap(), &pace);
    struct buf out;
    buf_init(&out, alloc_heap());
    atomic_store(&spotify.sent, 0);
    CHECK(spt_budget_is_library(STR("me/tracks?limit=50")) && spt_budget_is_library(STR("playlists/a/items")));
    CHECK(!spt_budget_is_library(STR("me/player")) && !spt_budget_is_library(STR("search?q=a")));
    ASK(b, "GET", "me/tracks", "answer 1");
    ASK(b, "GET", "playlists/one/items", "answer 2");
    ASK(b, "GET", "playlists/two/items", "answer 3");
    ASK(b, "GET", "me/tracks", "answer 1");
    ASK(b, "POST", "playlists/one/items", "answer 4"); // a change to one playlist forgets that one's
    ASK(b, "GET", "playlists/two/items", "answer 3");
    ASK(b, "GET", "playlists/one/items", "answer 5");
    spotify.cut = true; // a change whose answer never came may have been made
    ASK(b, "POST", "playlists/one/items", "0 0");
    spotify.cut = false;
    ASK(b, "GET", "playlists/one/items", "answer 7");
    ASK(b, "PUT", "me/library?uris=spotify%3Atrack%3Aa", "answer 8"); // a like, and the liked songs
    ASK(b, "GET", "me/tracks", "answer 9");
    ASK(b, "GET", "playlists/two/items", "answer 3");
    spt_budget_refresh(b);
    ASK(b, "GET", "playlists/two/items", "answer 10");
    buf_drop(&out);
    spt_budget_free(b);
}

int main(void) {
    stop = retry_stop_new();
    identical_ones();
    the_turns();
    spotify_refuses();
    the_library();
    // a stopped session waits for nothing
    retry_stop_now(stop);
    spt_session_problems_finish();
    retry_stop_free(stop);
    return check_end("budget_test");
}

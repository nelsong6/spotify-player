// A PC's side of the shared screen, against a fake session on a loopback port: what the PC sends
// the session, what it shows from the session's messages, and the requests those make. The data is
// synthetic; nothing calls Spotify.
#include "../src/app_state.h"
#include "../src/client.h"
#include "../src/screen_pc.h"

#include "check.h"
#include "platform/core.h"
#include "platform/ipc.h"
#include "platform/thread.h"

#include <stdio.h>
#include <string.h>

static struct spt_configs configs;
static struct spt_state state;
static struct spt_client client;

static void world_up(void) {
    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, alloc_heap());
    buf_init(&configs.config_folder, alloc_heap());
    buf_init(&configs.cache_folder, alloc_heap());
    // nothing is read or written there: no request is handled
    buf_put(&configs.cache_folder, STR("spt-screen-test-unused"));
    spt_state_init(&state, &configs, alloc_heap());
    spt_client_init_at(&client, &state, STR("http://127.0.0.1:9"), STR("unused-key"), alloc_heap());
    // no workers: what's sent waits in the queue for the test to look at
    struct error err;
    CHECK(spt_client_start(&client, 0, &err) == status_ok);
}

static void world_down(void) {
    struct spt_client_request *r = nullptr;
    while (platform_queue_try_recv(client.queue, (void *)&r)) {
        decl_drop(&spt_client_request_decl, r);
        alloc_c_free(client.a, r, ALLOC_SITE);
    }
    spt_client_drop(&client);
    spt_state_drop(&state);
    spt_app_config_drop(&configs.app);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
}

// The next request the client was sent, as its JSON, or "" when there is none.
static void next_request(struct buf *out) {
    buf_clear(out);
    struct spt_client_request *r = nullptr;
    if (!platform_queue_try_recv(client.queue, (void *)&r)) return;
    decl_json_write(&spt_client_request_decl, r, decl_json_compact, out);
    decl_drop(&spt_client_request_decl, r);
    alloc_c_free(client.a, r, ALLOC_SITE);
}

static bool request_is(const char *expected) {
    struct buf got;
    buf_init(&got, alloc_heap());
    next_request(&got);
    bool same = str_eq(buf_str(&got), str_from(expected));
    if (!same) (void)fprintf(stderr, "request: %.*s\nexpected: %s\n", (int)got.len, got.ptr, expected);
    buf_drop(&got);
    return same;
}

// Waits, at most 10 s, for a condition another thread makes true.
#define WAIT_FOR(condition)                                                                                            \
    do {                                                                                                               \
        for (int waited_ = 0; !(condition) && waited_ < 1000; waited_++) platform_retry_pause_ms(10);                  \
        CHECK(condition);                                                                                              \
    } while (0)

// --- The fake session ----------------------------------------------------------------------------------

struct session {
    struct platform_tcp_listener listener;
    uint16_t port;
    struct platform_stream stream;
    struct buf in;
};

static void session_listen(struct session *s) {
    *s = (struct session){0};
    buf_init(&s->in, alloc_heap());
    bool in_use = false;
    struct error err;
    CHECK(platform_tcp_listen(0, &s->listener, &s->port, &in_use, &err) == status_ok);
}

static void session_accept(struct session *s) {
    struct error err;
    CHECK(platform_tcp_accept(&s->listener, &s->stream, &err) == status_ok);
}

static void session_say(struct session *s, str line) {
    size_t sent = 0;
    enum platform_stream_failure why;
    struct error err;
    CHECK(platform_stream_write_within(s->stream, line, 5000, &sent, &why, &err) == status_ok);
    CHECK(platform_stream_write_within(s->stream, STR("\n"), 5000, &sent, &why, &err) == status_ok);
}

// The next line the PC sent, waiting at most 5 s; false when none came.
static bool session_hear(struct session *s, struct buf *line) {
    buf_clear(line);
    for (int tries = 0; tries < 50; tries++) {
        size_t end = str_find(buf_str(&s->in), STR("\n"));
        if (end < s->in.len) {
            buf_put(line, str_slice(buf_str(&s->in), 0, end));
            memmove(s->in.ptr, &s->in.ptr[end + 1], s->in.len - end - 1);
            s->in.len -= end + 1;
            return true;
        }
        char chunk[4096];
        size_t got = 0;
        enum platform_stream_failure why;
        struct error err;
        if (platform_stream_read_within(s->stream, chunk, sizeof chunk, 100, &got, &why, &err) != status_ok) {
            if (why == platform_stream_timed_out) continue;
            return false;
        }
        if (got == 0) return false;
        buf_put(&s->in, (str){chunk, got});
    }
    return false;
}

static void session_end(struct session *s) {
    platform_stream_close(&s->stream);
    platform_tcp_listener_stop(&s->listener);
    platform_tcp_listener_close(&s->listener);
    buf_drop(&s->in);
}

// A session message with controller (or none), the screen's JSON (or none), a PC list and a playback.
static void message(struct buf *out, const char *controller, str screen, const char *pcs, const char *playback) {
    buf_clear(out);
    buf_put(out, STR("{\"controller\":"));
    if (controller != nullptr) {
        buf_format(out, "\"%s\"", controller);
    } else {
        buf_put(out, STR("null"));
    }
    buf_put(out, STR(",\"screen\":"));
    buf_put(out, screen.len > 0 ? screen : STR("null"));
    buf_format(out, ",\"pcs\":%s,\"playback\":%s,\"problems\":[]}", pcs, playback);
}

// A screen showing the search page for query, as JSON.
static void search_screen(struct buf *out, const char *query) {
    struct spt_screen screen = {.visualization = false, .ascii_cover = spt_ascii_cover_still};
    spt_page_new_library(DECL_PUSH(screen.history, alloc_heap()));
    struct spt_page *search = DECL_PUSH(screen.history, alloc_heap());
    spt_page_new_search(search);
    buf_init(&search->search.value.current_query, alloc_heap());
    buf_put(&search->search.value.current_query, str_from(query));
    buf_clear(out);
    decl_json_write(&spt_screen_decl, &screen, decl_json_compact, out);
    decl_drop(&spt_screen_decl, &screen);
}

static bool current_page_is_search(const char *query) {
    spt_state_lock(&state);
    struct spt_page *page = spt_ui_current_page(&state.ui);
    bool is = page->search.some && str_eq(buf_str(&page->search.value.current_query), str_from(query));
    spt_state_unlock(&state);
    return is;
}

// The screen's problem, when there is one.
static bool screen_problem(struct buf *out) {
    buf_clear(out);
    return spt_problem_get(spt_problem_screen, out);
}

// --- Tests -------------------------------------------------------------------------------------------

#define PLAYING "{\"playback\":{\"is_playing\":true,\"progress_ms\":1000},\"queue\":null,\"at_ms\":5000}"

static void follow_requests(void) {
    struct spt_client_request r;
    CHECK(spt_screen_follow_request(STR(PLAYING), 5400, &r, alloc_heap()));
    CHECK(r.kind == spt_request_follow_session_playback && r.progress_ahead_ms == 400);
    decl_drop(&spt_client_request_decl, &r);
    // the session's clock ahead of this one's: never back
    CHECK(spt_screen_follow_request(STR(PLAYING), 4000, &r, alloc_heap()));
    CHECK(r.progress_ahead_ms == 0);
    decl_drop(&spt_client_request_decl, &r);
    CHECK(spt_screen_follow_request(STR("{\"playback\":{\"is_playing\":false},\"queue\":null,\"at_ms\":5000,"
                                        "\"left_off\":true}"),
                                    9000, &r, alloc_heap()));
    CHECK(r.progress_ahead_ms == 0 && r.playback.value.left_off);
    decl_drop(&spt_client_request_decl, &r);
    CHECK(!spt_screen_follow_request(STR("{\"playback\":3}"), 9000, &r, alloc_heap()));
}

// What this PC's own mute heard.
struct mute_seen {
    bool muted;
    int heard;
};

static void mute_here(void *ctx, bool muted) {
    struct mute_seen *m = ctx;
    m->muted = muted;
    m->heard++;
}

static void groups(void) {
    struct spt_screen_link l;
    spt_screen_init_at(&l, &state, &client, STR("127.0.0.1"), 9, STR("here"), alloc_heap());
    struct mute_seen seen = {0};
    l.hooks = (struct spt_screen_hooks){.mute_here = mute_here, .ctx = &seen};
    struct error err;
    CHECK(decl_json_read(&spt_pc_list_decl,
                         STR("{\"items\":[{\"id\":\"here\",\"name\":\"Here\",\"muted\":false},"
                             "{\"id\":\"den\",\"name\":\"Den\",\"muted\":false},"
                             "{\"id\":\"attic\",\"name\":\"Attic\",\"muted\":true}]}"),
                         &l.pcs, alloc_heap(), &err) == status_ok);
    CHECK(str_eq(spt_screen_group_label(spt_group_all_but_here), STR("play here on every PC but this one")));
    spt_screen_set_group(&l, spt_group_only_here);
    CHECK(seen.heard == 0);
    CHECK(request_is("{\"kind\":\"MutePc\",\"category\":null,\"context\":null,\"id\":\"\",\"uri\":\"den\","
                     "\"text\":\"\",\"desc\":\"\",\"flag\":true,\"collab\":false,\"insert_index\":0,"
                     "\"range_start\":0,\"range_length\":null,\"snapshot_id\":null,\"item\":null,\"item_id\":null,"
                     "\"player\":null,\"playback\":null,\"progress_ahead_ms\":0}"));
    CHECK(request_is(""));
    // the list is as the session last said: den still playing, attic muted
    spt_screen_set_group(&l, spt_group_all_but_here);
    CHECK(seen.heard == 1 && seen.muted);
    CHECK(request_is("{\"kind\":\"MutePc\",\"category\":null,\"context\":null,\"id\":\"\",\"uri\":\"attic\","
                     "\"text\":\"\",\"desc\":\"\",\"flag\":false,\"collab\":false,\"insert_index\":0,"
                     "\"range_start\":0,\"range_length\":null,\"snapshot_id\":null,\"item\":null,\"item_id\":null,"
                     "\"player\":null,\"playback\":null,\"progress_ahead_ms\":0}"));
    CHECK(request_is(""));
    spt_screen_drop(&l);
}

static size_t pc_count(struct spt_screen_link *l) {
    struct spt_pc_list pcs = {0};
    spt_screen_pcs(l, &pcs, alloc_heap());
    size_t n = pcs.items.len;
    decl_drop(&spt_pc_list_decl, &pcs);
    return n;
}

// Another PC in control: its screen shows here and its search runs here; then this PC is.
static void shared_screen(void) {
    struct session s;
    session_listen(&s);
    struct spt_screen_link l;
    spt_screen_init_at(&l, &state, &client, STR("127.0.0.1"), s.port, STR("here"), alloc_heap());
    struct error err;
    CHECK(spt_screen_start(&l, &err) == status_ok);
    session_accept(&s);
    CHECK(!spt_screen_is_settled(&l));

    struct buf screen, line, heard;
    buf_init(&screen, alloc_heap());
    buf_init(&line, alloc_heap());
    buf_init(&heard, alloc_heap());
    search_screen(&screen, "abc");
    message(&line, "den", buf_str(&screen), "[{\"id\":\"den\",\"name\":\"Den\",\"muted\":false}]", PLAYING);
    session_say(&s, buf_str(&line));
    WAIT_FOR(spt_screen_is_settled(&l));
    CHECK(spt_screen_is_locked(&l));
    CHECK(current_page_is_search("abc"));
    struct spt_pc_list pcs = {0};
    spt_screen_pcs(&l, &pcs, alloc_heap());
    CHECK(pcs.items.len == 1 && str_eq(buf_str(&pcs.items.items[0].name), STR("Den")));
    decl_drop(&spt_pc_list_decl, &pcs);
    struct buf request;
    buf_init(&request, alloc_heap());
    next_request(&request);
    CHECK(str_starts_with(buf_str(&request), STR("{\"kind\":\"FollowSessionPlayback\"")));
    next_request(&request);
    CHECK(str_starts_with(buf_str(&request), STR("{\"kind\":\"Search\"")));
    CHECK(str_find(buf_str(&request), STR("\"text\":\"abc\"")) < request.len);
    next_request(&request);
    CHECK(request.len == 0);

    // the PCs alone change: the screen stays, the same playback isn't followed again
    spt_state_lock(&state);
    spt_ui_new_page(&state.ui, &(struct spt_page){.queue.some = true});
    spt_state_unlock(&state);
    message(&line, "den", buf_str(&screen), "[]", PLAYING);
    session_say(&s, buf_str(&line));
    WAIT_FOR(pc_count(&l) == 0);
    CHECK(!current_page_is_search("abc"));
    next_request(&request);
    CHECK(request.len == 0);

    // this PC takes control: it says so, and sends its screen
    spt_screen_take_control(&l);
    CHECK(session_hear(&s, &heard) && str_eq(buf_str(&heard), STR("{\"take\":{\"pc\":\"here\"}}")));
    message(&line, "here", buf_str(&screen), "[]", PLAYING);
    session_say(&s, buf_str(&line));
    CHECK(session_hear(&s, &heard));
    CHECK(str_starts_with(buf_str(&heard), STR("{\"screen\":{\"pc\":\"here\",\"screen\":{\"history\":[")));
    CHECK(!spt_screen_is_locked(&l));
    // a page opened here goes to the session
    spt_state_lock(&state);
    spt_ui_new_page(&state.ui, &(struct spt_page){.logs.some = true});
    spt_state_unlock(&state);
    spt_screen_changed(&l);
    CHECK(session_hear(&s, &heard) && str_find(buf_str(&heard), STR("\"Logs\"")) < heard.len);

    spt_screen_follow_spotify(&l);
    CHECK(session_hear(&s, &heard) && str_eq(buf_str(&heard), STR("\"follow\"")));

    // the session goes away: the PC is its own screen, and says why
    platform_stream_close(&s.stream);
    struct buf problem;
    buf_init(&problem, alloc_heap());
    WAIT_FOR(screen_problem(&problem));
    CHECK(str_eq(buf_str(&problem), STR("Can't reach the session on 127.0.0.1: the session closed the connection")));
    CHECK(!spt_screen_is_locked(&l));
    // and comes back: this PC was in control, so it takes control again
    session_accept(&s);
    CHECK(session_hear(&s, &heard) && str_eq(buf_str(&heard), STR("{\"take\":{\"pc\":\"here\"}}")));
    WAIT_FOR(!screen_problem(&problem));
    buf_drop(&problem);
    spt_screen_drop(&l);
    next_request(&request);
    buf_drop(&request);
    buf_drop(&screen);
    buf_drop(&line);
    buf_drop(&heard);
    session_end(&s);
}

int main(void) {
    world_up();
    follow_requests();
    groups();
    shared_screen();
    world_down();
    spt_problems_finish();
    return check_end("screen_pc_test");
}

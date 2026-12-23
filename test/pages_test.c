// What a page with nothing to show says, and that it asks again: the library with the session out of reach and then
// back; a quit that doesn't wait for a session that doesn't answer; and the page he had, taken from the session also
// when the session couldn't be reached as the window opened. Against the recorded relay and a session on loopback, on
// made-up data.
#include "app_state.h"
#include "check.h"
#include "client.h"
#include "events.h"
#include "fake_relay.h"
#include "platform/system.h"
#include "platform/test_waited.h"
#include "problem.h"
#include "relay.h"
#include "screen_pc.h"
#include "ui.h"

static struct spt_configs configs;
static struct spt_state state;
static struct spt_client client;
static struct buf base;
static uint16_t nobody; // a loopback port nobody listens on until a test does: free a moment ago

static void state_up(void) {
    struct buf cache;
    buf_init(&cache, alloc_heap());
    platform_temp_dir(&cache);
    buf_put(&cache, STR("/spt-pages-test-not-there"));
    struct error err;
    CHECK(spt_configs_load(&configs, nullptr, buf_str(&cache), alloc_heap(), &err) == status_ok);
    buf_drop(&cache);
    spt_state_init(&state, &configs, alloc_heap());
    spt_client_init_at(&client, &state, buf_str(&base), alloc_heap());
    client.relay.reconnect_ms = 200;
    client.relay.reconnect_interval_ms = 50;
}

static void state_down(void) {
    spt_client_drop(&client);
    spt_state_drop(&state);
    spt_configs_drop(&configs);
}

// Whether the page, as drawn now, says text.
static bool page_says(const char *text) {
    struct tui_arena arena;
    tui_arena_init(&arena, alloc_heap());
    struct tui_buffer buffer;
    tui_buffer_init(&buffer, alloc_heap(), (struct tui_rect){0, 0, 240, 30});
    struct tui_frame f = {.area = buffer.area, .buffer = &buffer, .arena = &arena};
    struct spt_view v = {.state = &state, .mono_ms = platform_timer_ms()};
    spt_state_lock(&state);
    spt_ui_page(&f, &v, true, buffer.area);
    spt_state_unlock(&state);
    struct buf lines;
    buf_init(&lines, alloc_heap());
    tui_buffer_lines(&buffer, &lines);
    bool says = str_find(buf_str(&lines), str_from(text)) < lines.len;
    buf_drop(&lines);
    tui_buffer_drop(&buffer);
    tui_arena_drop(&arena);
    return says;
}

// Waits, at most 10 s, for a condition another thread makes true.
#define WAIT_FOR(condition)                                                                                            \
    do {                                                                                                               \
        for (int waited_ = 0; !(condition) && waited_ < 1000; waited_++) platform_retry_pause_ms(10);                  \
        CHECK(condition);                                                                                              \
    } while (0)

static bool library_awaited(void) {
    return spt_loads_awaited(&state.loads, STR(SPT_LOAD_PLAYLISTS)) ||
           spt_loads_awaited(&state.loads, STR(SPT_LOAD_ALBUMS)) ||
           spt_loads_awaited(&state.loads, STR(SPT_LOAD_ARTISTS));
}

static void the_library_comes_back(void) {
    state_up();
    struct error err;
    CHECK(spt_client_start(&client, 4, &err) == status_ok);
    uint64_t now = platform_timer_ms();
    spt_client_page_events(&client, true, false, now);
    WAIT_FOR(!library_awaited());
    CHECK(page_says("Couldn't load this: the music session can't be reached"));
    // not asked again at once
    spt_client_page_events(&client, true, false, platform_timer_ms());
    CHECK(!library_awaited());

    CHECK(fake_start_at(nobody));
    ROUTES({"GET /v1/me/playlists?market=from_token&limit=50&offset=0", 200, "{\"items\":[],\"total\":0}"},
           {"GET /v1/me/albums?market=from_token&limit=50&offset=0", 403,
            "{\"error\":{\"status\":403,\"message\":\"Made-up reason\"}}"});
    spt_client_page_events(&client, true, false, platform_timer_ms() + SPT_LOAD_AGAIN_MS);
    WAIT_FOR(!library_awaited());
    CHECK(page_says("No playlists"));
    CHECK(page_says("Spotify doesn't allow it: Made-up reason (403)"));
    fake_stop();
    state_down();
}

// A page's request on its way to a session that doesn't answer is given up as spt ends.
static void a_quit_is_quick(void) {
    state_up();
    client.relay.reconnect_ms = 60000;
    struct error err;
    CHECK(spt_client_start(&client, 1, &err) == status_ok);
    for (int i = 0; i < 3; i++) {
        struct spt_client_request r = {.kind = spt_request_get_browse_categories};
        spt_client_send(&client, &r);
    }
    struct platform_waited waited;
    platform_waited_begin(&waited);
    spt_client_stop(&client);
    CHECK(platform_waited_end(&waited) < 5000);
    state_down();
}

// Keys as he presses them, through the client's own hooks: handled at once, under the state's lock, and what they ask for
// is under way.
static void keys_reach_the_client(void) {
    state_up();
    client.relay.reconnect_ms = 60000; // nobody answers
    struct error err;
    CHECK(spt_client_start(&client, 1, &err) == status_ok);
    struct spt_events events = {.state = &state, .hooks = spt_events_client_hooks(&client)};
    const char keys[] = {' ', 'n', 'p'}; // play or pause, next, previous
    for (size_t i = 0; i < sizeof keys; i++) {
        const struct tui_event press = {.kind = tui_event_key, .key = tui_key_new(tui_char((uint32_t)keys[i]), 0)};
        spt_events_handle(&events, &press, platform_timer_ms());
    }
    struct buf open;
    buf_init(&open, alloc_heap());
    spt_changes_text(&state.changes, &open);
    CHECK(str_eq(buf_str(&open), STR("play, skip to the next song, go back a song")));
    buf_drop(&open);
    spt_client_stop(&client);
    spt_events_drop(&events);
    state_down();
}

// A song put into a playlist that has it: found by what it was added as, and nothing is taken out or added.
static void a_song_that_is_there_stays(void) {
    state_up();
    CHECK(fake_start_at(nobody));
    ROUTES({"GET /v1/playlists/made/items?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[{\"item\":{\"uri\":\"spotify:track:b\",\"linked_from\":{\"uri\":\"spotify:track:a\"}}}]}"});
    struct spt_client_request r = {.kind = spt_request_add_playable_to_playlist};
    buf_init(&r.id, alloc_heap());
    buf_init(&r.uri, alloc_heap());
    buf_put(&r.id, STR("made"));
    buf_put(&r.uri, STR("spotify:track:a"));
    struct error err;
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    struct buf said;
    buf_init(&said, alloc_heap());
    CHECK(spt_problem_get(spt_problem_command, &said) && str_eq(buf_str(&said), STR("It is in that playlist already")));
    buf_drop(&said);
    fake_stop();

    // Nobody answers any more: it is named as spt ends, for the next window.
    client.relay.reconnect_ms = 60000;
    CHECK(spt_client_start(&client, 1, &err) == status_ok);
    spt_client_send(&client, &r);
    spt_client_stop(&client);
    struct buf open;
    buf_init(&open, alloc_heap());
    spt_changes_text(&state.changes, &open);
    CHECK(str_eq(buf_str(&open), STR("add to the playlist")));
    buf_drop(&open);
    state_down();
}

// The first try finds nobody; the session then says this PC is in control, with the page he had.
static void the_page_he_had(void) {
    state_up();
    struct platform_tcp_listener listener;
    uint16_t port = nobody; // nobody is on it for the first try
    bool in_use = false;
    struct error err;
    struct spt_screen_link link;
    spt_screen_init_at(&link, &state, &client, STR("127.0.0.1"), port, STR("den"), alloc_heap());
    CHECK(spt_screen_start(&link, &err) == status_ok);
    WAIT_FOR(spt_screen_is_settled(&link));
    if (platform_tcp_listen(port, &listener, &port, &in_use, &err) != status_ok) {
        fault("nobody can be the session on %u: %s", (unsigned)port, err.text);
    }
    struct platform_stream stream;
    CHECK(platform_tcp_accept(&listener, &stream, &err) == status_ok);

    struct spt_screen screen = {.ascii_cover = spt_ascii_cover_still};
    spt_page_new_library(DECL_PUSH(screen.history, alloc_heap()));
    struct spt_page *search = DECL_PUSH(screen.history, alloc_heap());
    spt_page_new_search(search);
    buf_init(&search->search.value.current_query, alloc_heap());
    buf_put(&search->search.value.current_query, STR("a made-up song"));
    struct buf line;
    buf_init(&line, alloc_heap());
    buf_put(&line, STR("{\"controller\":\"den\",\"screen\":"));
    decl_json_write(&spt_screen_decl, &screen, decl_json_compact, &line);
    buf_put(&line, STR(",\"pcs\":[],\"playback\":null,\"problems\":[]}\n"));
    decl_drop(&spt_screen_decl, &screen);
    size_t sent = 0;
    enum platform_stream_failure why;
    CHECK(platform_stream_write_within(stream, buf_str(&line), 5000, &sent, &why, &err) == status_ok);
    buf_drop(&line);

    bool there = false;
    for (int i = 0; i < 1000 && !there; i++) {
        spt_state_lock(&state);
        const struct spt_page *page = spt_ui_current_page(&state.ui);
        there = page->search.some && str_eq(buf_str(&page->search.value.current_query), STR("a made-up song"));
        spt_state_unlock(&state);
        if (!there) platform_retry_pause_ms(10);
    }
    CHECK(there);
    spt_screen_drop(&link);
    platform_stream_close(&stream);
    platform_tcp_listener_stop(&listener);
    platform_tcp_listener_close(&listener);
    state_down();
}

// The session out of reach, as he sees it: what plays isn't known, and nothing claims that nothing is queued. Once it has
// told what plays, an empty queue and a playlist with no songs say so.
static void home_is_away(void) {
    state_up();
    struct spt_page page;
    spt_page_new_scroll(&page, spt_page_queue);
    spt_state_lock(&state);
    *DECL_PUSH(state.ui.screen.history, alloc_heap()) = page;
    spt_state_unlock(&state);
    CHECK(page_says("Loading..."));
    spt_problem_set(spt_problem_screen, STR("made up"));
    CHECK(page_says("What plays isn't known here just now"));
    CHECK(!page_says("Nothing is queued"));
    spt_problem_clear(spt_problem_screen);
    spt_player_set_playback(&state.player, false, nullptr, platform_timer_ms());
    CHECK(page_says("Nothing is queued"));

    struct spt_context_id id = {0};
    spt_context_id_set(&id, spt_context_playlist, STR("made"), alloc_heap());
    struct spt_context empty = {.kind = spt_context_playlist};
    struct buf uri;
    buf_init(&uri, alloc_heap());
    spt_context_id_uri(&uri, &id);
    spt_page_new_context(&page, true, &id, alloc_heap());
    page.context.value.id.some = true;
    spt_context_id_copy(&page.context.value.id.value, &id, alloc_heap());
    spt_state_lock(&state);
    spt_cache_insert(&state.data.caches.context, buf_str(&uri), &empty, 60000, platform_timer_ms());
    *DECL_PUSH(state.ui.screen.history, alloc_heap()) = page;
    spt_state_unlock(&state);
    CHECK(page_says("No songs here"));
    buf_drop(&uri);
    decl_drop(&spt_context_id_decl, &id);
    state_down();
}

int main(void) {
    platform_saves_dir_for_test();
    secrets_for_test();
    struct error err;
    struct platform_tcp_listener was;
    bool in_use = false;
    CHECK(platform_tcp_listen(0, &was, &nobody, &in_use, &err) == status_ok);
    platform_tcp_listener_close(&was);
    buf_init(&base, alloc_heap());
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)nobody);
    CHECK(secrets_write(spt_relay_key_secret(), STR("made-up-key"), 0, &err) == status_ok);

    home_is_away();
    the_page_he_had();
    a_quit_is_quick();
    keys_reach_the_client();
    a_song_that_is_there_stays();
    the_library_comes_back();

    (void)secrets_remove(spt_relay_key_secret(), &err);
    secrets_for_test();
    buf_drop(&base);
    spt_problems_finish();
    return check_end("pages_test");
}

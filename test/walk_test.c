// spt's pages as he uses them, against a made-up Web API: thousands of liked songs, a playlist that holds what isn't
// shown, keys pressed faster than Spotify answers, a phone that went away, and an hour with home out of reach.
#include "app_state.h"
#include "check.h"
#include "client.h"
#include "events.h"
#include "platform/system.h"
#include "problem.h"
#include "relay.h"
#include "relay_serve.h"
#include "ui.h"

#define LIKED ((size_t)3000)
#define PLAYLIST ((size_t)120)
#define PLAYLISTS ((size_t)60)

static struct spt_configs configs;
static struct spt_state state;
static struct spt_client client;
static struct spt_events events;
static struct buf cache;

// --- The made-up Web API --------------------------------------------------------------------------------

static struct platform_mutex heard_lock;
static struct buf heard; // the changes asked for, a line each
static _Atomic(bool) slow, phone_gone;

static size_t number_after(str text, str word) {
    size_t at = str_find(text, word);
    size_t n = 0;
    if (at == text.len) return 0;
    for (at += word.len; at < text.len && text.ptr[at] >= '0' && text.ptr[at] <= '9'; at++) {
        n = n * 10 + (size_t)(text.ptr[at] - '0');
    }
    return n;
}

static void track_json(struct buf *out, const char *id, size_t i) {
    buf_format(out,
               "{\"type\":\"track\",\"id\":\"%s%zu\",\"name\":\"Song %zu\",\"duration_ms\":180000,"
               "\"artists\":[{\"id\":\"artist%zu\",\"name\":\"Singer %zu\"}]}",
               id, i, i, i % 50, i % 50);
}

// The page of 50 from the request's offset, of count items.
static int items_page(str request, struct buf *out, size_t count, void (*item)(struct buf *out, size_t i)) {
    size_t from = number_after(request, STR("offset="));
    buf_put(out, STR("{\"items\":["));
    for (size_t i = from; i < count && i < from + 50; i++) {
        if (i > from) buf_put_byte(out, ',');
        item(out, i);
    }
    buf_format(out, "],\"total\":%zu}", count);
    return 200;
}

static void liked_item(struct buf *out, size_t i) {
    buf_format(out, "{\"added_at\":\"2020-01-01T00:00:00Z\",\"track\":");
    track_json(out, "liked", (i * 7919) % LIKED); // in no order of theirs
    buf_put_byte(out, '}');
}

// The first is an episode, which the page leaves out.
static void playlist_item(struct buf *out, size_t i) {
    buf_put(out, STR("{\"item\":"));
    if (i == 0) buf_put(out, STR("{\"type\":\"episode\",\"id\":\"talk\",\"name\":\"Talk\"}"));
    else track_json(out, "made", i);
    buf_put_byte(out, '}');
}

static void playlist_named(struct buf *out, size_t i) {
    buf_format(out, "{\"id\":\"list%zu\",\"name\":\"List %02zu\",\"owner\":{\"id\":\"%s\"},\"items\":{\"total\":%zu}}", i,
               PLAYLISTS - i, i % 3 == 0 ? "somebody" : "himself", PLAYLIST);
}

static bool asks(str request, const char *start) {
    return str_starts_with(request, str_from(start));
}

static int answers(str request, str body, struct buf *out) {
    if (!asks(request, "GET ")) {
        platform_mutex_lock(&heard_lock);
        buf_put(&heard, request);
        if (body.len > 0) buf_format(&heard, " %.*s", (int)body.len, body.ptr);
        buf_put_byte(&heard, '\n');
        platform_mutex_unlock(&heard_lock);
        if (slow) platform_retry_pause_ms(150);
        if (phone_gone && str_find(request, STR("device_id=phone")) < request.len) return 404;
        return 204;
    }
    if (asks(request, "GET me/tracks")) return items_page(request, out, LIKED, liked_item);
    if (asks(request, "GET me/playlists")) return items_page(request, out, PLAYLISTS, playlist_named);
    if (asks(request, "GET playlists/list1/items")) return items_page(request, out, PLAYLIST, playlist_item);
    if (asks(request, "GET playlists/list1")) {
        playlist_named(out, 1);
        return 200;
    }
    if (asks(request, "GET search")) {
        buf_put(out, STR("{\"tracks\":{\"items\":["));
        track_json(out, "found", 7);
        buf_put(out, STR("]}}"));
        return 200;
    }
    if (asks(request, "GET me/player/devices")) {
        buf_format(out, "{\"devices\":[{\"id\":\"home\",\"name\":\"%.*s\"}]}", (int)configs.app.device_name.len,
                   configs.app.device_name.ptr);
        return 200;
    }
    if (str_eq(request, STR("GET me/"))) {
        buf_put(out, STR("{\"id\":\"himself\"}"));
        return 200;
    }
    return 0;
}

// The session, in this process: a link answers its own PC, which holds the session while it is home.
static struct authclient_link *link;
static _Atomic(bool) home = true;

static str where(void *ctx, struct retry_stop *stop) {
    (void)ctx, (void)stop;
    return home ? STR("den") : STR("");
}

static bool hook_live(void *ctx) {
    (void)ctx;
    return true;
}

STATUS static enum status hook_web(void *ctx, str method, str endpoint, const str *json, struct buf *out,
                                   struct librespot_web_refusal *refusal, struct error *err) {
    (void)ctx;
    struct buf request;
    buf_init(&request, alloc_heap());
    buf_format(&request, "%.*s %.*s", (int)method.len, method.ptr, (int)endpoint.len, endpoint.ptr);
    const int status = answers(buf_str(&request), json != nullptr ? *json : (str){0}, out);
    buf_drop(&request);
    if (status == 200 || status == 204) return status_ok;
    refusal->status = 404;
    error_set(err, "Response status code: 404 Not Found");
    return status_failed;
}

// What was asked for since the last call, and that it is exactly said.
static bool heard_is(const char *said) {
    platform_mutex_lock(&heard_lock);
    bool same = str_eq(buf_str(&heard), str_from(said));
    platform_mutex_unlock(&heard_lock);
    return same;
}

static bool heard_has(const char *said) {
    platform_mutex_lock(&heard_lock);
    bool has = str_find(buf_str(&heard), str_from(said)) < heard.len;
    platform_mutex_unlock(&heard_lock);
    return has;
}

static void heard_clear(void) {
    platform_mutex_lock(&heard_lock);
    buf_clear(&heard);
    platform_mutex_unlock(&heard_lock);
}

// --- His keys and his screen ------------------------------------------------------------------------------

static void press_with(uint32_t c, uint8_t modifiers) {
    const struct tui_event e = {.kind = tui_event_key, .key = tui_key_new(tui_char(c), modifiers)};
    spt_events_handle(&events, &e, platform_timer_ms());
}

static void press(const char *keys) {
    for (size_t i = 0; keys[i] != '\0'; i++) press_with((uint32_t)keys[i], 0);
}

static void press_enter(void) {
    const struct tui_event e = {.kind = tui_event_key, .key = tui_key_new(tui_key_code(tui_key_enter), 0)};
    spt_events_handle(&events, &e, platform_timer_ms());
}

static uint64_t longest_frame_ms;

// A frame, with what each loop of the app does first; whether the screen says text.
static bool screen_says_at(const char *text, uint64_t now_ms) {
    spt_client_page_events(&client, true, false, now_ms);
    struct tui_arena arena;
    tui_arena_init(&arena, alloc_heap());
    struct tui_buffer buffer;
    tui_buffer_init(&buffer, alloc_heap(), (struct tui_rect){0, 0, 200, 40});
    struct tui_frame f = {.area = buffer.area, .buffer = &buffer, .arena = &arena};
    struct spt_view v = {.state = &state, .mono_ms = now_ms};
    const uint64_t before = platform_timer_ms();
    spt_state_lock(&state);
    spt_ui_draw(&v, &f);
    spt_state_unlock(&state);
    const uint64_t took = platform_timer_ms() - before;
    if (took > longest_frame_ms) longest_frame_ms = took;
    struct buf lines;
    buf_init(&lines, alloc_heap());
    tui_buffer_lines(&buffer, &lines);
    bool says = str_find(buf_str(&lines), str_from(text)) < lines.len;
    buf_drop(&lines);
    tui_buffer_drop(&buffer);
    tui_arena_drop(&arena);
    return says;
}

static bool screen_says(const char *text) {
    return screen_says_at(text, platform_timer_ms());
}

// Waits, at most 20 s, drawing as the app does.
#define WAIT_FOR(condition)                                                                                            \
    do {                                                                                                               \
        for (int waited_ = 0; !(condition) && waited_ < 2000; waited_++) platform_retry_pause_ms(10);                  \
        CHECK(condition);                                                                                              \
    } while (0)

static void playing(const char *device, uint32_t volume) {
    struct buf json;
    buf_init(&json, alloc_heap());
    buf_format(&json,
               "{\"device\":{\"id\":\"%s\",\"name\":\"%s\",\"volume_percent\":%u},\"repeat_state\":\"off\","
               "\"shuffle_state\":false,\"is_playing\":true,\"progress_ms\":100000,\"timestamp\":0,\"item\":",
               device, device, (unsigned)volume);
    track_json(&json, "plays", 1);
    buf_put_byte(&json, '}');
    struct spt_playback p;
    struct error err;
    CHECK(spt_playback_read(buf_str(&json), &p, alloc_heap(), &err) == status_ok);
    buf_drop(&json);
    spt_state_lock(&state);
    spt_player_set_playback(&state.player, true, &p, platform_timer_ms());
    if (state.player.has_buffered) spt_playback_metadata_drop(&state.player.buffered);
    spt_playback_metadata_of(&state.player.playback, &state.player.buffered, alloc_heap());
    state.player.has_buffered = true;
    spt_state_unlock(&state);
}

static void walk_up(void) {
    struct error err;
    CHECK(spt_configs_load(&configs, nullptr, buf_str(&cache), alloc_heap(), &err) == status_ok);
    spt_state_init(&state, &configs, alloc_heap());
    spt_client_init_at(&client, &state, (struct spt_cast_session){.link = link, .where = where}, alloc_heap());
    client.relay.reconnect_ms = 200;
    client.relay.reconnect_interval_ms = 50;
    CHECK(spt_client_start(&client, 4, &err) == status_ok);
    events = (struct spt_events){.state = &state, .hooks = spt_events_client_hooks(&client)};
}

static void walk_down(void) {
    spt_client_stop(&client);
    spt_events_drop(&events);
    spt_client_drop(&client);
    spt_state_drop(&state);
    spt_configs_drop(&configs);
}

// --- The walk ---------------------------------------------------------------------------------------------

// His liked songs come, are drawn and gone through without the screen standing still.
static void thousands_of_songs(void) {
    press("gy");
    WAIT_FOR(screen_says("Song 0 "));
    press("G");
    CHECK(screen_says("3000"));
    press("gg");
    CHECK(screen_says("Song 0 "));
    printf("longest frame: %llu ms\n", (unsigned long long)longest_frame_ms);
    // two seconds in which a frame takes 16 ms would be half of each key's time
    CHECK(longest_frame_ms < 250);
}

// Moved twice before Spotify answers, and by its place in the playlist, which holds an episode the page doesn't show.
static void a_song_is_moved(void) {
    press("gl");
    WAIT_FOR(screen_says("List 59"));
    struct spt_context_id id = {0};
    spt_context_id_set(&id, spt_context_playlist, STR("list1"), alloc_heap());
    struct spt_page page;
    spt_page_new_context(&page, true, &id, alloc_heap());
    spt_state_lock(&state);
    *DECL_PUSH(state.ui.screen.history, alloc_heap()) = page;
    spt_state_unlock(&state);
    decl_drop(&spt_context_id_decl, &id);
    WAIT_FOR(screen_says("Song 119 ") || screen_says("Song 1 "));
    WAIT_FOR(state.data.user_data.user.some);
    heard_clear();
    press_with('j', TUI_KEY_CONTROL);
    press_with('j', TUI_KEY_CONTROL);
    WAIT_FOR(heard_is("PUT playlists/list1/items {\"range_start\":1,\"insert_before\":3}\n"
                      "PUT playlists/list1/items {\"range_start\":2,\"insert_before\":4}\n"));
    // taken out, it is off the page at once, and the next move goes by the places left
    heard_clear();
    slow = true;
    spt_state_lock(&state);
    spt_app_data_playlist_remove(&state.data, STR("list1"), STR("made2"));
    spt_state_unlock(&state);
    struct spt_client_request gone = {.kind = spt_request_delete_track_from_playlist};
    buf_init(&gone.id, alloc_heap());
    buf_init(&gone.uri, alloc_heap());
    buf_put(&gone.id, STR("list1"));
    buf_put(&gone.uri, STR("made2"));
    spt_client_send(&client, &gone);
    press_with('j', TUI_KEY_CONTROL);
    WAIT_FOR(heard_has("{\"range_start\":3,\"insert_before\":5}"));
    slow = false;
    // sorted here, a move would go somewhere else than it looks
    press("sr");
    heard_clear();
    press_with('j', TUI_KEY_CONTROL);
    platform_retry_pause_ms(50);
    CHECK(heard_is(""));
}

// Three songs queued as fast as he can press are queued in that order.
static void the_queue_keeps_its_order(void) {
    heard_clear();
    slow = true;
    press("gg");
    press("ZjZjZ");
    WAIT_FOR(heard_is("POST me/player/queue?uri=spotify:track:made119\n"
                      "POST me/player/queue?uri=spotify:track:made118\n"
                      "POST me/player/queue?uri=spotify:track:made117\n"));
    slow = false;
}

// Each press counts from the last one, also while Spotify hasn't answered.
static void keys_faster_than_spotify(void) {
    playing("phone", 40);
    heard_clear();
    slow = true;
    press("+++++");
    WAIT_FOR(!state.player.volume.some);
    CHECK(state.player.buffered.volume == 65);
    press("-");
    WAIT_FOR(!state.player.volume.some);
    CHECK(state.player.buffered.volume == 60);
    slow = false;
}

// The phone it played on is gone: what he picks plays at home.
static void a_device_goes_away(void) {
    playing("phone", 40);
    phone_gone = true;
    heard_clear();
    press_enter();
    WAIT_FOR(heard_has("device_id=home"));
    phone_gone = false;
}

// A search pasted, and still on the screen when its hour is over and home is away.
static void an_hour_away(void) {
    press("gs");
    struct tui_event paste = {.kind = tui_event_paste};
    buf_init(&paste.paste, alloc_heap());
    buf_put(&paste.paste, STR("a song\r\n"));
    spt_events_handle(&events, &paste, platform_timer_ms());
    buf_drop(&paste.paste);
    press_enter();
    WAIT_FOR(screen_says("Song 7"));
    CHECK(screen_says("a song"));
    home = false;
    const uint64_t later = platform_timer_ms() + 2 * SPT_TTL_MS;
    CHECK(screen_says_at("Song 7", later));
}

int main(void) {
    platform_saves_dir_for_test();
    platform_mutex_init(&heard_lock);
    buf_init(&heard, alloc_heap());
    struct error err;
    link = authclient_link_new(&(struct authclient_link_config){.self = STR("den")});
    struct spt_relay_hooks hooks = {.a = alloc_heap(), .live = hook_live, .web = hook_web};
    spt_relay_serve(link, &hooks);
    uint64_t r = 0;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    buf_init(&cache, alloc_heap());
    platform_temp_dir(&cache);
    buf_format(&cache, "/spt-walk-test-%llx", (unsigned long long)r);
    CHECK(platform_dir_create_all(buf_str(&cache), &err) == status_ok);

    walk_up();
    thousands_of_songs();
    a_song_is_moved();
    playing("phone", 40);
    the_queue_keeps_its_order();
    keys_faster_than_spotify();
    a_device_goes_away();
    an_hour_away();
    walk_down();

    authclient_link_free(link);
    CHECK(platform_dir_remove_all(buf_str(&cache), &err) == status_ok);
    buf_drop(&cache);
    buf_drop(&heard);
    platform_mutex_finish(&heard_lock);
    spt_problems_finish();
    return check_end("walk_test");
}

// The terminal's events (event/mod.rs, window.rs, page.rs): keys pressed into the state, with the
// requests they send, the links they copy and the clipboard they read recorded.
#include "../src/events.h"
#include "../src/utils.h"
#include "platform/core.h"
#include "platform/file.h"

#include "check.h"

static struct spt_configs configs;
static struct spt_state state;

// What the hooks were given: each request as its JSON, the last text copied, and the text a paste
// reads.
struct recorded {
    struct platform_buf_list sent;
    struct buf copied;
    const char *clipboard;
};

static struct recorded rec;

static void record_send(void *ctx, struct spt_client_request *r) {
    struct recorded *x = ctx;
    struct buf json;
    buf_init(&json, alloc_heap());
    decl_json_write(&spt_client_request_decl, r, decl_json_compact, &json);
    platform_buf_list_push(&x->sent, buf_str(&json));
    buf_drop(&json);
    decl_drop(&spt_client_request_decl, r);
}

STATUS static enum status record_copy(void *ctx, str text, struct error *err) {
    (void)err;
    struct recorded *x = ctx;
    buf_clear(&x->copied);
    buf_put(&x->copied, text);
    return status_ok;
}

STATUS static enum status record_paste(void *ctx, struct buf *out, struct error *err) {
    struct recorded *x = ctx;
    if (x->clipboard == nullptr) {
        error_set(err, "no text");
        return status_failed;
    }
    buf_put(out, str_from(x->clipboard));
    return status_ok;
}

static struct spt_events events;

static void state_up(void) {
    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, alloc_heap());
    spt_keymap_config_default(&configs.keymap, alloc_heap());
    spt_theme_config_default(&configs.theme, alloc_heap());
    buf_init(&configs.config_folder, alloc_heap());
    buf_init(&configs.cache_folder, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    platform_path_join(&configs.cache_folder, buf_str(&temp), STR("spt-events-test-not-there"));
    buf_drop(&temp);
    spt_state_init(&state, &configs, alloc_heap());
    spt_player_set_playback(&state.player, false, nullptr, platform_timer_ms());
    platform_buf_list_init(&rec.sent, alloc_heap());
    buf_init(&rec.copied, alloc_heap());
    rec.clipboard = nullptr;
    events = (struct spt_events){
        .state = &state,
        .hooks = {.send = record_send, .copy = record_copy, .paste = record_paste, .ctx = &rec},
    };
}

static void state_down(void) {
    platform_buf_list_drop(&rec.sent);
    buf_drop(&rec.copied);
    spt_state_drop(&state);
    spt_app_config_drop(&configs.app);
    spt_keymap_config_drop(&configs.keymap);
    spt_theme_config_drop(&configs.theme);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
}

static void handle(const struct tui_event *e) {
    spt_events_handle(&events, e, platform_timer_ms());
}

static void press_key(struct tui_key_code code, tui_key_modifiers mods) {
    struct tui_event e = {.kind = tui_event_key, .key = tui_key_new(code, mods)};
    handle(&e);
}

// Each character of keys pressed in turn, plain.
static void press(const char *keys) {
    for (size_t i = 0; keys[i] != '\0'; i++) press_key(tui_char((uint8_t)keys[i]), 0);
}

// Whether the n-th request sent (from the end when back) holds the JSON text.
static bool sent_has(size_t back, const char *text) {
    if (rec.sent.len <= back) {
        (void)fprintf(stderr, "only %zu requests sent\n", rec.sent.len);
        return false;
    }
    str json = buf_str(&rec.sent.items[rec.sent.len - 1 - back]);
    bool found = str_find(json, str_from(text)) < json.len;
    if (!found) (void)fprintf(stderr, "not in %.*s: %s\n", (int)json.len, json.ptr, text);
    return found;
}

static enum spt_page_type page_shown(void) {
    return spt_page_type(spt_ui_current_page(&state.ui));
}

static size_t selected(void) {
    size_t id = 0;
    CHECK(spt_page_selected(spt_ui_current_page(&state.ui), &id));
    return id;
}

// --- Fixtures (synthetic) --------------------------------------------------------------------------------

#define ARTIST_JSON "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}"
#define ALBUM_JSON                                                                                                     \
    "{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"release_date\":\"2001\",\"name\":\"Record\",\"artists\":[" ARTIST_JSON      \
    "],\"typ\":\"album\",\"added_at\":0}"
#define TRACK_JSON(id, name)                                                                                           \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"artists\":[" ARTIST_JSON "],\"album\":" ALBUM_JSON                    \
    ",\"duration\":{\"secs\":215,\"nanos\":0},\"explicit\":false}"
#define SONG_ID "4iV5W9uYEdYUVa79Axb7Rh"

static const char *const user_data_json =
    "{\"user\":{\"id\":\"ann1\",\"display_name\":\"Ann\"},"
    "\"playlists\":[{\"Playlist\":{\"id\":\"37i9dQZF1DXcBWIGoYBM5M\",\"collaborative\":false,\"name\":\"Road Mix\","
    "\"owner\":[\"Ann\",\"ann1\"],\"desc\":\"\",\"current_folder_id\":0,\"snapshot_id\":\"s1\"}},"
    "{\"Folder\":{\"name\":\"Old\",\"current_id\":0,\"target_id\":1}},"
    "{\"Playlist\":{\"id\":\"1h0CEZCm6IbFTbxThn6Xcs\",\"collaborative\":false,\"name\":\"Hidden\","
    "\"owner\":[\"Ann\",\"ann1\"],\"desc\":\"\",\"current_folder_id\":1,\"snapshot_id\":\"s2\"}}],"
    "\"followed_artists\":[" ARTIST_JSON "],\"saved_shows\":[],\"saved_albums\":[" ALBUM_JSON "],"
    "\"saved_tracks\":{\"tracks\":{\"spotify:track:" SONG_ID "\":" TRACK_JSON(SONG_ID, "Song") "}}}";

static const char *const playback_json =
    "{\"device\":{\"id\":\"d1\",\"is_active\":true,\"is_private_session\":false,\"is_restricted\":false,"
    "\"name\":\"Den\",\"type\":\"Computer\",\"volume_percent\":40},\"repeat_state\":\"off\",\"shuffle_state\":false,"
    "\"context\":null,\"timestamp\":1700000000000,\"progress_ms\":30000,\"is_playing\":false,\"item\":{\"album\":"
    "{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"name\":\"Record\",\"release_date\":\"2001\",\"artists\":[]},\"artists\":["
    ARTIST_JSON "],\"duration_ms\":215000,\"explicit\":false,\"id\":\"" SONG_ID "\",\"name\":\"Song\","
    "\"track_number\":3,\"type\":\"track\"},\"currently_playing_type\":\"track\",\"actions\":{\"disallows\":{}}}";

static void load_user_data(void) {
    struct error err;
    decl_drop(&spt_user_data_decl, &state.data.user_data);
    CHECK(decl_json_read(&spt_user_data_decl, str_from(user_data_json), &state.data.user_data, alloc_heap(), &err) ==
          status_ok);
}

// A paused song, 30 s in, at volume 40.
static void load_playback(void) {
    struct spt_playback pb;
    struct error err;
    CHECK(spt_playback_read(str_from(playback_json), &pb, alloc_heap(), &err) == status_ok);
    spt_playback_metadata_of(&pb, &state.player.buffered, alloc_heap());
    state.player.has_buffered = true;
    spt_player_set_playback(&state.player, true, &pb, platform_timer_ms());
}

// The album (two tracks, Song then Another) in the cache, and its page open.
static void album_page(void) {
    struct error err;
    struct spt_context c = {.kind = spt_context_album};
    CHECK(decl_json_read(&spt_album_decl, STR(ALBUM_JSON), &c.album, alloc_heap(), &err) == status_ok);
    str tracks = STR("[" TRACK_JSON(SONG_ID, "Song") "," TRACK_JSON("7ouMYWpwJ422jRcDASZB7P", "Another") "]");
    CHECK(decl_json_read_list(&spt_track_decl, tracks, &c.tracks, alloc_heap(), &err) == status_ok);
    spt_cache_insert(&state.data.caches.context, STR("spotify:album:0sNOF9WDwhWunNAHPD3Baj"), &c, SPT_TTL_MS,
                     platform_timer_ms());
    struct spt_context_id id = {0};
    spt_context_id_set(&id, spt_context_album, STR("0sNOF9WDwhWunNAHPD3Baj"), alloc_heap());
    struct spt_page page;
    spt_page_new_context(&page, true, &id, alloc_heap());
    page.context.value.id.some = true;
    spt_context_id_copy(&page.context.value.id.value, &id, alloc_heap());
    page.context.value.state.some = true;
    spt_context_page_state_new(&page.context.value.state.value, spt_context_album);
    spt_ui_new_page(&state.ui, &page);
    decl_drop(&spt_context_id_decl, &id);
}

// --- Keys --------------------------------------------------------------------------------------------------

// The key sequence, the count prefix and the global player commands.
static void keys(void) {
    state_up();
    load_user_data();
    CHECK(page_shown() == spt_page_library);

    // the library's playlists list Road Mix and the folder Old: a count past the end stops there
    press("3j");
    CHECK(selected() == 1);
    CHECK(!state.ui.has_count && state.ui.input.len == 0);
    press("k");
    CHECK(selected() == 0);
    // a leading zero isn't a count, and 1 then 2 is twelve
    press("0");
    CHECK(!state.ui.has_count);
    press("12");
    CHECK(state.ui.has_count && state.ui.count_prefix == 12);

    // "g" waits for the rest of its sequence; "g l" opens the library again
    press("z");
    CHECK(page_shown() == spt_page_queue);
    CHECK(sent_has(0, "GetCurrentUserQueue"));
    CHECK(!state.ui.has_count);
    press("g");
    CHECK(state.ui.input.len == 1);
    press("l");
    CHECK(page_shown() == spt_page_library);
    CHECK(state.ui.input.len == 0);
    // backspace goes back
    press_key(tui_key_code(tui_key_backspace), 0);
    CHECK(page_shown() == spt_page_queue);

    // the player
    size_t before = rec.sent.len;
    press("n");
    CHECK(sent_has(0, "\"kind\":\"NextTrack\""));
    press(" ");
    CHECK(rec.sent.len == before + 2);
    // no volume to change before a playback
    press("+");
    CHECK(rec.sent.len == before + 2);
    load_playback();
    press("+");
    CHECK(sent_has(0, "\"volume\":45"));
    press("-");
    CHECK(sent_has(0, "\"volume\":35"));
    // seeking from 30 s: forward 5 s, twice that with a count, back to the start
    press(">");
    CHECK(sent_has(0, "\"seek_ms\":35"));
    press("2>");
    CHECK(sent_has(0, "\"seek_ms\":40"));
    press("^");
    CHECK(sent_has(0, "\"seek_ms\":0"));

    // the visualization and the ASCII cover toggle; T lists the themes, the current one first
    bool visualization = state.ui.screen.visualization;
    press("V");
    CHECK(state.ui.screen.visualization != visualization);
    press("T");
    CHECK(state.ui.local_popup == spt_popup_theme_list);
    CHECK(state.ui.local_items.len == configs.theme.themes.len);
    CHECK(state.ui.theme == nullptr || str_eq(buf_str(&state.ui.local_items.items[0]), buf_str(&state.ui.theme->name)));
    press_key(tui_key_code(tui_key_esc), 0);
    CHECK(state.ui.local_popup == spt_popup_shared);

    // q quits
    press("q");
    CHECK(!state.ui.is_running);
    state_down();
}

// --- The mouse and the terminal ----------------------------------------------------------------------------

static void mouse_and_resize(void) {
    state_up();
    load_playback();
    struct tui_event scroll = {.kind = tui_event_mouse, .mouse = {.kind = tui_mouse_scroll_up}};
    handle(&scroll);
    CHECK(rec.sent.len == 0);
    configs.app.enable_mouse_scroll_volume = true;
    handle(&scroll);
    CHECK(sent_has(0, "\"volume\":45"));
    scroll.mouse.kind = tui_mouse_scroll_down;
    handle(&scroll);
    CHECK(sent_has(0, "\"volume\":35"));

    // a click a quarter along the progress bar seeks a quarter into the song
    state.ui.progress_bar = (struct tui_rect){.x = 10, .y = 5, .width = 100, .height = 1};
    struct tui_event click = {.kind = tui_event_mouse,
                              .mouse = {.kind = tui_mouse_down, .button = tui_mouse_left, .column = 35, .row = 5}};
    handle(&click);
    CHECK(sent_has(0, "\"seek_ms\":53750"));
    size_t before = rec.sent.len;
    click.mouse.row = 6;
    handle(&click);
    CHECK(rec.sent.len == before);

    struct tui_event resize = {.kind = tui_event_resize, .width = 300, .height = 40};
    handle(&resize);
    CHECK(state.ui.orientation == spt_orientation_horizontal);
    resize.width = 80;
    handle(&resize);
    CHECK(state.ui.orientation == spt_orientation_vertical);
    state_down();
}

// --- Actions -----------------------------------------------------------------------------------------------

static void actions(void) {
    state_up();
    load_user_data();
    load_playback();

    // the selected playlist's actions, Road Mix being the user's own
    press("ga");
    CHECK(state.ui.screen.popup.some && state.ui.screen.popup.value.action_list.some);
    const struct spt_action_item *item = &state.ui.screen.popup.value.action_list.value.t.item;
    CHECK(item->playlist.some);
    CHECK(item->playlist.value.t.actions.len == 4);
    CHECK(item->playlist.value.t.actions.items[0] == spt_action_go_to_radio);
    CHECK(item->playlist.value.t.actions.items[3] == spt_action_delete_from_library);
    press_key(tui_key_code(tui_key_esc), 0);
    CHECK(!state.ui.screen.popup.some);

    // g R: a radio from a random song of the selected playlist
    press("gR");
    CHECK(sent_has(0, "StartRandomTrackRadio") && sent_has(0, "37i9dQZF1DXcBWIGoYBM5M"));

    // the song playing: its actions, liked so DeleteFromLiked
    press("a");
    item = &state.ui.screen.popup.value.action_list.value.t.item;
    CHECK(item->track.some && item->track.value.t.actions.len == 9);
    CHECK(item->track.value.t.actions.items[8] == spt_action_delete_from_liked);
    press_key(tui_key_code(tui_key_esc), 0);

    // an action keyed for the song playing: its link copied
    struct spt_action_map *m = DECL_PUSH(configs.keymap.actions, alloc_heap());
    CHECK(spt_key_sequence_parse(STR("C-l"), &m->key_sequence));
    m->action = spt_action_copy_link;
    m->target = spt_action_target_playing_track;
    press_key(tui_char('l'), TUI_KEY_CONTROL);
    CHECK(str_eq(buf_str(&rec.copied), STR("https://open.spotify.com/track/" SONG_ID)));

    // the radio of the song playing: its page, and its tracks asked for
    m->action = spt_action_go_to_radio;
    press_key(tui_char('l'), TUI_KEY_CONTROL);
    CHECK(page_shown() == spt_page_context);
    CHECK(sent_has(0, "GetContext") && sent_has(0, "radio:spotify:track:" SONG_ID) && sent_has(0, "Song Radio"));
    state_down();
}

// --- The context page --------------------------------------------------------------------------------------

static void context_page(void) {
    state_up();
    load_user_data();
    album_page();

    // enter plays the album from the selected song
    press("j");
    CHECK(selected() == 1);
    press_key(tui_key_code(tui_key_enter), 0);
    CHECK(sent_has(0, "\"context\":{\"Album\":\"0sNOF9WDwhWunNAHPD3Baj\"}"));
    CHECK(sent_has(0, "\"offset\":\"spotify:track:7ouMYWpwJ422jRcDASZB7P\""));
    CHECK(!state.player.has_tracks_id);

    // sorting by title puts Another first; reversing puts it last again
    press("st");
    size_t len = 0;
    struct spt_context_id id = spt_ui_current_page(&state.ui)->context.value.id.value;
    struct spt_track *tracks = spt_app_data_context_tracks(&state.data, &id, &len, platform_timer_ms());
    CHECK(len == 2 && str_eq(buf_str(&tracks[0].name), STR("Another")));
    press("sr");
    CHECK(str_eq(buf_str(&tracks[0].name), STR("Song")));

    // A: the album's own actions
    press("A");
    CHECK(state.ui.screen.popup.some && state.ui.screen.popup.value.action_list.value.t.item.album.some);
    press_key(tui_key_code(tui_key_esc), 0);
    CHECK(!state.ui.screen.popup.some);
    state_down();
}

// --- The search page ---------------------------------------------------------------------------------------

static void search_page(void) {
    state_up();
    press("gs");
    CHECK(page_shown() == spt_page_search);
    // the input has the focus: letters are typed, not commands
    press("lo");
    press_key(tui_key_code(tui_key_backspace), 0);
    press("q");
    CHECK(state.ui.is_running);
    press_key(tui_key_code(tui_key_enter), 0);
    CHECK(sent_has(0, "\"Search\"") && sent_has(0, "\"text\":\"lq\""));
    CHECK(str_eq(buf_str(&spt_ui_current_page(&state.ui)->search.value.current_query), STR("lq")));
    // backspace on an empty input goes back a page
    for (int i = 0; i < 3; i++) press_key(tui_key_code(tui_key_backspace), 0);
    CHECK(page_shown() == spt_page_library);
    state_down();
}

// --- The clipboard ------------------------------------------------------------------------------------------

static void clipboard(void) {
    state_up();
    // an album's link opens its page, wherever it is in the text
    rec.clipboard = "see https://open.spotify.com/album/0sNOF9WDwhWunNAHPD3Baj?si=x";
    press("O");
    CHECK(page_shown() == spt_page_context);
    // the page browses the album until it's drawn, which reads its id
    const struct spt_context_page_type *browsed = &spt_ui_current_page(&state.ui)->context.value.context_page_type;
    CHECK(browsed->browsing && str_eq(buf_str(&browsed->id.album.value.id), STR("0sNOF9WDwhWunNAHPD3Baj")));

    // a track's plays it alone
    rec.clipboard = "https://open.spotify.com/track/" SONG_ID;
    press("O");
    CHECK(sent_has(0, "\"is_uris\":true") && sent_has(0, "\"uris\":[\"spotify:track:" SONG_ID "\"]"));

    // a show's isn't taken, nor text that isn't a link: nothing is sent
    size_t before = rec.sent.len;
    rec.clipboard = "https://open.spotify.com/show/5CfCWKI5pZ28U0uOzXkDHe";
    press("O");
    rec.clipboard = "not a link";
    press("O");
    rec.clipboard = nullptr;
    press("O");
    CHECK(rec.sent.len == before);
    CHECK(page_shown() == spt_page_context);
    state_down();
}

// --- The stable sort ----------------------------------------------------------------------------------------

struct sort_item {
    int key, order;
};

static int compare_keys(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const struct sort_item *a = x, *b = y;
    return a->key < b->key ? -1 : a->key > b->key ? 1 : 0;
}

static void stable_sort(void) {
    enum { items_count = 37 };
    struct sort_item items[items_count];
    for (int i = 0; i < items_count; i++) items[i] = (struct sort_item){.key = (i * 7) % 5, .order = i};
    spt_stable_sort(items, items_count, sizeof *items, compare_keys, nullptr, alloc_heap());
    bool sorted = true;
    for (int i = 1; i < items_count; i++) {
        const struct sort_item *a = &items[i - 1], *b = &items[i];
        if (a->key > b->key || (a->key == b->key && a->order > b->order)) sorted = false;
    }
    CHECK(sorted);
}

int main(void) {
    keys();
    mouse_and_resize();
    actions();
    context_page();
    search_page();
    clipboard();
    stable_sort();
    return check_end("events_test");
}

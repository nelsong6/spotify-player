// The terminal's events (event/mod.rs, window.rs, page.rs): keys pressed into the state, with the
// requests they send, the links they copy and the clipboard they read recorded.
#include "../src/events.h"
#include "../src/events_internal.h"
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
    struct buf opened; // the last file opened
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

STATUS static enum status record_open(void *ctx, str path, struct error *err) {
    (void)err;
    struct recorded *x = ctx;
    buf_clear(&x->opened);
    buf_put(&x->opened, path);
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
    buf_init(&rec.opened, alloc_heap());
    rec.clipboard = nullptr;
    events = (struct spt_events){
        .state = &state,
        .hooks = {.send = record_send, .copy = record_copy, .paste = record_paste, .open = record_open, .ctx = &rec},
    };
}

static void state_down(void) {
    spt_events_drop(&events);
    platform_buf_list_drop(&rec.sent);
    buf_drop(&rec.copied);
    buf_drop(&rec.opened);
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

// --- Popups -------------------------------------------------------------------------------------------------

static void press_code(enum tui_key code) {
    press_key(tui_key_code(code), 0);
}

static struct spt_popup *popup(void) {
    return state.ui.screen.popup.some ? &state.ui.screen.popup.value : nullptr;
}

// The action list, the playlist list and its query, the confirmation and the library's lists.
static void popups(void) {
    state_up();
    load_user_data();
    load_playback();

    // the song's actions: a digit runs that action (1 is GoToAlbum), the list's keys move and choose
    press("a");
    press("1");
    CHECK(popup() == nullptr && page_shown() == spt_page_context);
    CHECK(spt_ui_current_page(&state.ui)->context.value.context_page_type.id.album.some);
    press("a");
    press_code(tui_key_down);
    press_code(tui_key_enter); // GoToAlbum again: the same page, so no new one
    CHECK(popup() == nullptr);
    size_t pages = state.ui.screen.history.len;
    press("a");
    press_code(tui_key_enter); // GoToArtist: the song has one artist
    CHECK(state.ui.screen.history.len == pages + 1);
    CHECK(spt_ui_current_page(&state.ui)->context.value.context_page_type.id.artist.some);

    // add to playlist: the user's own playlists and folders, the chosen one sent the song
    press("a");
    press("6");
    CHECK(popup() != nullptr && popup()->user_playlist_list.value.t.action.add_track.some);
    press_code(tui_key_enter);
    CHECK(sent_has(0, "AddPlayableToPlaylist") && sent_has(0, "37i9dQZF1DXcBWIGoYBM5M") &&
          sent_has(0, "spotify:track:" SONG_ID));
    CHECK(popup() == nullptr);

    // the playlist list: typing filters it, backspace on an empty query closes it
    press("up");
    struct spt_playlist_popup *pp = &popup()->user_playlist_list.value.t;
    CHECK(pp->action.browse.some);
    press("ol");
    CHECK(str_eq(buf_str(&pp->action.browse.value.search_query), STR("ol")));
    CHECK(pp->list.selected.some && pp->list.selected.value == 0);
    press_code(tui_key_enter); // the folder Old: the same popup, in it
    CHECK(pp->action.browse.value.folder_id == 1 && !pp->list.selected.some);
    press_code(tui_key_backspace);
    press_code(tui_key_backspace);
    CHECK(pp->action.browse.value.search_query.len == 0);
    press_code(tui_key_enter); // Hidden, in the folder
    CHECK(popup() == nullptr && page_shown() == spt_page_context);
    CHECK(str_eq(buf_str(&spt_ui_current_page(&state.ui)->context.value.context_page_type.id.playlist.value.id),
                 STR("1h0CEZCm6IbFTbxThn6Xcs")));
    press("up");
    press_code(tui_key_backspace);
    CHECK(popup() == nullptr);

    // the followed artists and the saved albums: choosing one browses it
    press("ua");
    CHECK(popup() != nullptr && popup()->user_followed_artist_list.some);
    press_code(tui_key_enter);
    CHECK(str_eq(buf_str(&spt_ui_current_page(&state.ui)->context.value.context_page_type.id.artist.value.id),
                 STR("0OdUWJ0sBjDrqHygGUXeCF")));
    press("uA");
    press_code(tui_key_enter);
    CHECK(str_eq(buf_str(&spt_ui_current_page(&state.ui)->context.value.context_page_type.id.album.value.id),
                 STR("0sNOF9WDwhWunNAHPD3Baj")));

    // the confirmation: any key but y closes it, y sends the deletion
    while (state.ui.screen.history.len > 1) press_code(tui_key_backspace);
    CHECK(page_shown() == spt_page_library);
    size_t before = rec.sent.len;
    press("ga");
    press("3"); // DeleteFromLibrary on Road Mix
    CHECK(popup() != nullptr && popup()->confirm_action.some);
    press("n");
    CHECK(popup() == nullptr && rec.sent.len == before);
    press("ga");
    press("3");
    press("y");
    CHECK(popup() == nullptr && sent_has(0, "DeleteFromLibrary") && sent_has(0, "37i9dQZF1DXcBWIGoYBM5M"));
    state_down();
}

// Creating a playlist, the search popup, the theme list, the PC list.
static void popups_local(void) {
    state_up();
    load_user_data();

    // N: a name, tab to the description, enter creates it
    press("N");
    CHECK(popup() != nullptr && popup()->playlist_create.some);
    press("Mix");
    press_code(tui_key_tab);
    press("new");
    press_code(tui_key_enter);
    CHECK(popup() == nullptr && sent_has(0, "\"kind\":\"CreatePlaylist\"") && sent_has(0, "\"text\":\"Mix\"") &&
          sent_has(0, "\"desc\":\"new\"") && sent_has(0, "\"flag\":false"));

    // the search popup: typing sets the query, other keys are the page's
    spt_ui_new_search_popup(&state.ui);
    press_code(tui_key_down);
    CHECK(popup() != nullptr && selected() == 1);
    press("ro");
    CHECK(str_eq(buf_str(&popup()->search.value.query), STR("ro")) && selected() == 0);
    press_code(tui_key_backspace);
    press_code(tui_key_backspace);
    CHECK(popup() != nullptr && popup()->search.value.query.len == 0 && selected() == 0);
    press_code(tui_key_backspace);
    CHECK(popup() == nullptr);

    // the theme list: each theme is drawn with as it's selected, esc goes back to the first
    struct spt_theme dark = {0};
    spt_event_copy(&spt_theme_decl, &configs.theme.themes.items[0], &dark, alloc_heap());
    buf_clear(&dark.name);
    buf_put(&dark.name, STR("dark"));
    *DECL_PUSH(configs.theme.themes, alloc_heap()) = dark;
    state.ui.theme = &configs.theme.themes.items[0];
    press("T");
    CHECK(state.ui.local_popup == spt_popup_theme_list && state.ui.local_items.len == 2);
    press_code(tui_key_down);
    CHECK(state.ui.theme == &configs.theme.themes.items[1]);
    press_code(tui_key_esc);
    CHECK(state.ui.local_popup == spt_popup_shared && state.ui.theme == &configs.theme.themes.items[0]);
    press("T");
    press_code(tui_key_down);
    press_code(tui_key_enter);
    CHECK(state.ui.local_popup == spt_popup_shared && state.ui.theme == &configs.theme.themes.items[1]);

    // the PC list, with no shared screen: its groups, moved through with a count
    press("P");
    CHECK(popup() != nullptr && popup()->pc_list.some);
    press("2");
    press_code(tui_key_down);
    CHECK(popup()->pc_list.value.selected.value == 2);
    press("9");
    press_code(tui_key_down);
    CHECK(popup()->pc_list.value.selected.value == 3);
    press_code(tui_key_esc);
    CHECK(popup() == nullptr);
    state_down();
}

// --- The command palette ------------------------------------------------------------------------------------

static void enter(const char *text) {
    press(text);
    press_code(tui_key_enter);
}

static void write_menu(const char *menu) {
    struct buf path;
    buf_init(&path, alloc_heap());
    platform_path_join(&path, buf_str(&configs.config_folder), STR("menu.yaml"));
    struct error err;
    CHECK(platform_file_write(buf_str(&path), str_from(menu), &err) == status_ok);
    buf_drop(&path);
}

static void palette(void) {
    state_up();
    load_user_data();
    load_playback();
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    buf_clear(&configs.config_folder);
    platform_path_join(&configs.config_folder, buf_str(&temp), STR("spt-events-test-palette"));
    buf_drop(&temp);
    struct error err;
    (void)platform_dir_remove_all(buf_str(&configs.config_folder), &err);
    CHECK(platform_dir_create_all(buf_str(&configs.config_folder), &err) == status_ok);

    // the default menu: a command runs as if its key was pressed
    press("/");
    CHECK(popup() != nullptr && popup()->command_palette.value.shown.some);
    CHECK(str_find(buf_str(&popup()->command_palette.value.shown.value), STR("\"rows\"")) < SIZE_MAX);
    enter("next track");
    CHECK(popup() == nullptr && sent_has(0, "\"kind\":\"NextTrack\""));

    // esc closes it
    press("/");
    press_code(tui_key_esc);
    CHECK(popup() == nullptr);

    // a search of Spotify, typed into the palette's prompt
    press("/");
    enter("search");
    CHECK(popup() != nullptr && popup()->command_palette.some);
    enter("abba");
    CHECK(popup() == nullptr && page_shown() == spt_page_search);
    struct spt_search_variant *search = &spt_ui_current_page(&state.ui)->search.value;
    CHECK(str_eq(buf_str(&search->current_query), STR("abba")) && search->state.focus == spt_search_focus_tracks);
    CHECK(sent_has(0, "\"kind\":\"Search\"") && sent_has(0, "\"text\":\"abba\""));

    // a filter of the list on screen
    press("/");
    enter("filter");
    enter("road");
    CHECK(popup() != nullptr && str_eq(buf_str(&popup()->search.value.query), STR("road")));
    press_code(tui_key_esc);

    // the info panel, which any key closes
    press("/");
    enter("info");
    CHECK(state.ui.local_popup == spt_popup_info && state.ui.info_labels.len == 6);
    CHECK(str_eq(buf_str(&state.ui.info_labels.items[0]), STR("Repo")));
    press("x");
    CHECK(state.ui.local_popup == spt_popup_shared);

    // edit menu: the default menu written to the config folder, then opened
    press("/");
    enter("edit menu");
    CHECK(popup() == nullptr && str_ends_with(buf_str(&rec.opened), STR("menu.yaml")));
    struct buf written;
    buf_init(&written, alloc_heap());
    CHECK(platform_file_read(buf_str(&rec.opened), &written, &err) == status_ok);
    CHECK(str_find(buf_str(&written), STR("prompt:search")) < written.len);
    buf_drop(&written);

    // the menu in the config folder, read each time the palette opens
    write_menu("- {name: \"alpha\", description: \"\", action: \"play:spotify:album:0sNOF9WDwhWunNAHPD3Baj\"}\n"
               "- {name: \"bravo\", description: \"\", action: \"radio:37i9dQZF1DXcBWIGoYBM5M\"}\n"
               "- {name: \"charlie\", description: \"\", action: \"action:GoToArtist\"}\n"
               "- {name: \"delta\", description: \"\", action: \"Nothing\"}\n"
               "- {name: \"echo\", description: \"\", action: \"play:spotify:artist:0OdUWJ0sBjDrqHygGUXeCF\"}\n");
    press("/");
    enter("alpha");
    CHECK(sent_has(0, "\"kind\":\"StartPlayback\"") && sent_has(0, "\"Album\":\"0sNOF9WDwhWunNAHPD3Baj\"") &&
          sent_has(0, "\"is_uris\":false"));
    press("/");
    enter("bravo");
    CHECK(sent_has(0, "StartRandomTrackRadio") && sent_has(0, "37i9dQZF1DXcBWIGoYBM5M"));
    press("/");
    enter("charlie");
    CHECK(popup() == nullptr && page_shown() == spt_page_context);
    // an unknown command or a URI that can't play: logged, and the palette closed
    size_t before = rec.sent.len;
    press("/");
    enter("delta");
    press("/");
    enter("echo");
    CHECK(popup() == nullptr && rec.sent.len == before);

    // a menu fzt can't read: the popup says why, and any key closes it
    write_menu("- {name: [\n");
    press("/");
    CHECK(popup() != nullptr && popup()->command_palette.value.failed.some);
    CHECK(str_starts_with(buf_str(&popup()->command_palette.value.failed.value), STR("fzt: ")));
    press("q");
    CHECK(popup() == nullptr);

    // another PC's palette (a frame this PC didn't draw) closes at a key, its session or not
    write_menu("- {name: \"alpha\", description: \"\", action: \"NextTrack\"}\n");
    press("/");
    CHECK(popup() != nullptr && popup()->command_palette.value.shown.some);
    struct buf *shown = &popup()->command_palette.value.shown.value;
    buf_clear(shown);
    buf_put(shown, STR("{\"rows\":[]}"));
    press("x");
    CHECK(popup() == nullptr);

    (void)platform_dir_remove_all(buf_str(&configs.config_folder), &err);
    state_down();
}

int main(void) {
    keys();
    mouse_and_resize();
    actions();
    context_page();
    search_page();
    clipboard();
    stable_sort();
    popups();
    popups_local();
    palette();
    return check_end("events_test");
}

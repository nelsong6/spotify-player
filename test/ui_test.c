// The drawn UI: the bidi reordering, the problems row, the playback window, the popups, the command
// palette and the info panel.
#include "../src/key.h"
#include "../src/ui.h"
#include "../src/utils.h"
#include "platform/core.h"
#include "platform/file.h"

#include "check.h"

// Each line: the text, and unicode-bidi 0.3.18's to_bidi_string of it (taken from the crate).
static const struct {
    const char *in, *out;
} bidi_cases[] = {
    {"\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d", "\xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d" " \xd7\xa2\xd7\x95\xd7\x9c\xd7\x9d", "\xd7\x9d\xd7\x9c\xd7\x95\xd7\xa2" " \xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"Song \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d" " 123", "Song 123 \xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"\xd7\xa9\xd7\x99\xd7\xa8" " (Remix)", ")Remix( \xd7\xa8\xd7\x99\xd7\xa9"},
    {"\xd7\xa9\xd7\x99\xd7\xa8" " 2024 - \xd7\x90\xd7\x9e\xd7\x9f", "\xd7\x9f\xd7\x9e\xd7\x90" " - 2024 \xd7\xa8\xd7\x99\xd7\xa9"},
    {"\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7" " \xd8\xa8\xd8\xa7\xd9\x84\xd8\xb9\xd8\xa7\xd9\x84\xd9\x85", "\xd9\x85\xd9\x84\xd8\xa7\xd8\xb9\xd9\x84\xd8\xa7\xd8\xa8" " \xd8\xa7\xd8\xa8\xd8\xad\xd8\xb1\xd9\x85"},
    {"\xd8\xa3\xd8\xba\xd9\x86\xd9\x8a\xd8\xa9" " \xd9\xa1\xd9\xa2\xd9\xa3", "\xd9\xa1\xd9\xa2\xd9\xa3" " \xd8\xa9\xd9\x8a\xd9\x86\xd8\xba\xd8\xa3"},
    {"Hello (\xd7\xa2\xd7\x95\xd7\x9c\xd7\x9d" ") world", "Hello (\xd7\x9d\xd7\x9c\xd7\x95\xd7\xa2" ") world"},
    {"\xd7\x90\xd7\x91\xd7\x92" ", 12.5%", "12.5% ,\xd7\x92\xd7\x91\xd7\x90"},
    {"abc", "abc"},
    {"\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d" "!", "!\xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"[\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d" "] abc", "abc ]\xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9" "["},
    {"\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d" "  ", "  \xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"a(\xd7\x91" ")c", "a(\xd7\x91" ")c"},
    {"\xd7\xa9\t\xd7\x91", "\xd7\x91\t\xd7\xa9"},
    {"\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d" " \xf0\x9f\x8e\xb5" " song", "song \xf0\x9f\x8e\xb5" " \xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"123 \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d", "\xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9" " 123"},
    {"Live at \xd7\xaa\xd7\x9c" " \xd7\x90\xd7\x91\xd7\x99\xd7\x91" ", 2019", "Live at 2019 ,\xd7\x91\xd7\x99\xd7\x91\xd7\x90" " \xd7\x9c\xd7\xaa"},
    {"\xd8\xa3\xd8\xba\xd9\x86\xd9\x8a\xd8\xa9" " 12", "12 \xd8\xa9\xd9\x8a\xd9\x86\xd8\xba\xd8\xa3"},
    {"(abc) \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d", "(abc) \xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d" " (abc)", ")abc( \xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9"},
    {"\xd7\xa9" "-12-\xd7\x91", "\xd7\x91" "-12-\xd7\xa9"},
    {"$5 \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d", "\xd7\x9d\xd7\x95\xd7\x9c\xd7\xa9" " $5"},
    {"\xd7\xa9" " (a [\xd7\x91" "] c) d", "d )c ]\xd7\x91" "[ a( \xd7\xa9"},
    {"Track \xe2\x80\xa2" " \xd7\x90\xd7\x9e\xd7\x9f" " \xe2\x96\x8e" " \xd7\x90\xd7\x9c\xd7\x91\xd7\x95\xd7\x9d", "Track \xe2\x80\xa2" " \xd7\x9d\xd7\x95\xd7\x91\xd7\x9c\xd7\x90" " \xe2\x96\x8e" " \xd7\x9f\xd7\x9e\xd7\x90"},
};

static void bidi(void) {
    for (size_t i = 0; i < sizeof bidi_cases / sizeof bidi_cases[0]; i++) {
        struct buf out;
        buf_init(&out, alloc_heap());
        spt_bidi(&out, str_from(bidi_cases[i].in));
        bool same = str_eq(buf_str(&out), str_from(bidi_cases[i].out));
        if (!same) (void)fprintf(stderr, "bidi case %zu differs\n", i);
        CHECK(same);
        buf_drop(&out);
    }
}

// --- The problems row (problems.rs's tests) -----------------------------------------------------------

static bool described_is(const struct spt_problem *p, int64_t now, const char *expected) {
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_ui_problem_describe(&out, p, now);
    bool same = str_eq(buf_str(&out), str_from(expected));
    if (!same) (void)fprintf(stderr, "described: %.*s\n", (int)out.len, out.ptr);
    buf_drop(&out);
    return same;
}

static void problems(void) {
    // a wait says how long is left, and a lasting problem since when
    int64_t now = 10000000;
    struct spt_problem waiting = {.kind = {spt_problem_waiting}, .since_ms = now, .until_ms = {true, now + 21500}};
    buf_init(&waiting.text, alloc_heap());
    buf_put(&waiting.text, STR("rate limit"));
    CHECK(described_is(&waiting, now, "rate limit: 21 s left"));
    struct spt_problem lasting = {.kind = {spt_problem_no_player}, .since_ms = now - 120000};
    buf_init(&lasting.text, alloc_heap());
    buf_put(&lasting.text, STR("no player"));
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_ui_problem_describe(&out, &lasting, now);
    str said = buf_str(&out);
    CHECK(said.len > 17 && str_eq(str_slice(said, 0, 17), STR("no player (since ")));
    CHECK(said.len > 3 && (str_eq(str_slice(said, said.len - 3, 3), STR("AM)")) ||
                           str_eq(str_slice(said, said.len - 3, 3), STR("PM)"))));
    buf_drop(&out);
    lasting.since_ms = now;
    CHECK(described_is(&lasting, now, "no player"));
    buf_drop(&waiting.text);
    buf_drop(&lasting.text);

    // durations read in seconds, minutes or hours
    static const struct {
        uint64_t secs;
        const char *said;
    } durations[] = {{5, "5 s"}, {61, "2 min"}, {68401, "19 h 0 min"}};
    for (size_t i = 0; i < sizeof durations / sizeof durations[0]; i++) {
        buf_init(&out, alloc_heap());
        spt_ui_duration(&out, durations[i].secs);
        CHECK(str_eq(buf_str(&out), str_from(durations[i].said)));
        buf_drop(&out);
    }
}

// --- Drawing ---------------------------------------------------------------------------------------------

static struct spt_configs configs;
static struct spt_state state;

static void state_up(void) {
    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, alloc_heap());
    spt_keymap_config_default(&configs.keymap, alloc_heap());
    spt_theme_config_default(&configs.theme, alloc_heap());
    buf_init(&configs.config_folder, alloc_heap());
    buf_init(&configs.cache_folder, alloc_heap());
    // a cache folder that isn't there: the library and the session start empty
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    platform_path_join(&configs.cache_folder, buf_str(&temp), STR("spt-ui-test-not-there"));
    buf_drop(&temp);
    spt_state_init(&state, &configs, alloc_heap());
}

static void state_down(void) {
    spt_state_drop(&state);
    spt_app_config_drop(&configs.app);
    spt_keymap_config_drop(&configs.keymap);
    spt_theme_config_drop(&configs.theme);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
}

static struct spt_view view_of(void) {
    return (struct spt_view){
        .state = &state, .host = STR("den-pc"), .now_ms = spt_problem_now_ms(), .mono_ms = platform_timer_ms()};
}

// The rows of f's buffer joined with newlines, into out.
static void screen_of(const struct tui_buffer *b, struct buf *out) {
    struct platform_buf_list rows;
    platform_buf_list_init(&rows, alloc_heap());
    spt_ui_screen_text(b, &rows);
    for (size_t i = 0; i < rows.len; i++) {
        if (i > 0) buf_put_byte(out, '\n');
        buf_put(out, buf_str(&rows.items[i]));
    }
    platform_buf_list_drop(&rows);
}

// The screen spt_ui_draw draws for v, width by height, into out.
static void drawn(const struct spt_view *v, uint16_t width, uint16_t height, struct buf *out) {
    struct tui_test_backend backend;
    tui_test_backend_init(&backend, alloc_heap(), width, height);
    struct tui_terminal terminal;
    struct error err;
    CHECK(tui_terminal_init(&terminal, alloc_heap(), &backend.base, (struct tui_viewport){0}, &err) == status_ok);
    struct tui_frame f;
    CHECK(tui_terminal_begin(&terminal, &f, &err) == status_ok);
    spt_ui_draw(v, &f);
    screen_of(f.buffer, out);
    CHECK(tui_terminal_end(&terminal, &f, &err) == status_ok);
    tui_terminal_drop(&terminal);
    tui_test_backend_drop(&backend);
}

static bool shows(const struct spt_view *v, const char *expected) {
    struct buf screen;
    buf_init(&screen, alloc_heap());
    drawn(v, 80, 24, &screen);
    bool found = str_find(buf_str(&screen), str_from(expected)) < screen.len;
    if (!found) (void)fprintf(stderr, "not on the screen: %s\n%.*s\n", expected, (int)screen.len, screen.ptr);
    buf_drop(&screen);
    return found;
}

#define ARTIST_JSON "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}"
static const char *const playback_json =
    "{\"device\":{\"id\":\"d1\",\"is_active\":true,\"is_private_session\":false,\"is_restricted\":false,"
    "\"name\":\"Den\",\"type\":\"Computer\",\"volume_percent\":40},\"repeat_state\":\"off\",\"shuffle_state\":false,"
    "\"context\":null,\"timestamp\":1700000000000,\"progress_ms\":30000,\"is_playing\":false,\"item\":{\"album\":"
    "{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"name\":\"Record\",\"release_date\":\"2001\",\"artists\":[]},\"artists\":["
    ARTIST_JSON "],\"duration_ms\":215000,\"explicit\":false,\"id\":\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"Song\","
    "\"track_number\":3,\"type\":\"track\"},\"currently_playing_type\":\"track\",\"actions\":{\"disallows\":{}}}";

static void playback(void) {
    state_up();
    struct spt_view v = view_of();
    // before the first playback is read, a spinner
    CHECK(shows(&v, "Playback"));
    CHECK(shows(&v, "Loading..."));

    // none: how to start something
    spt_player_set_playback(&state.player, false, nullptr, v.mono_ms);
    CHECK(shows(&v, "Nothing playing. Pick a song and press Enter to play it."));

    // a song, paused 30 s in
    struct spt_playback pb;
    struct error err;
    CHECK(spt_playback_read(str_from(playback_json), &pb, alloc_heap(), &err) == status_ok);
    spt_playback_metadata_of(&pb, &state.player.buffered, alloc_heap());
    state.player.has_buffered = true;
    spt_player_set_playback(&state.player, true, &pb, v.mono_ms);
    CHECK(shows(&v, "Song \xE2\x80\xA2 Band"));
    CHECK(shows(&v, "Record \xE2\x80\xA2 no genre"));
    CHECK(shows(&v, "repeat: off | shuffle: false | volume: 40% | device: Den | after: "));
    CHECK(shows(&v, "0:30/3:35"));
    CHECK(state.ui.progress_bar.width > 0);

    // the playback's track number and a format of the app's own
    buf_drop(&configs.app.playback_format);
    buf_init(&configs.app.playback_format, alloc_heap());
    buf_put(&configs.app.playback_format, STR("#{track_number} {unknown}[{album}"));
    CHECK(shows(&v, "#3 [Record"));
    state_down();
}

static void popups(void) {
    state_up();
    struct spt_view v = view_of();
    spt_player_set_playback(&state.player, false, nullptr, v.mono_ms);

    spt_ui_new_search_popup(&state.ui);
    buf_init(&state.ui.screen.popup.value.search.value.query, alloc_heap());
    buf_put(&state.ui.screen.popup.value.search.value.query, STR("abc"));
    CHECK(shows(&v, "Search"));
    CHECK(shows(&v, "/abc"));

    spt_ui_close_popup(&state.ui);
    state.ui.screen.popup.some = true;
    state.ui.screen.popup.value.confirm_action.some = true;
    buf_init(&state.ui.screen.popup.value.confirm_action.value.message, alloc_heap());
    buf_put(&state.ui.screen.popup.value.confirm_action.value.message, STR("Delete it?"));
    CHECK(shows(&v, "Delete it? (y/n)"));

    // the PC list: the groups, then each PC (none without a session)
    spt_ui_close_popup(&state.ui);
    state.ui.screen.popup.some = true;
    state.ui.screen.popup.value.pc_list.some = true;
    CHECK(shows(&v, "PCs"));
    CHECK(shows(&v, "play here on every PC"));
    CHECK(state.ui.screen.popup.value.pc_list.value.selected.some);

    // the theme list, this PC's own
    spt_ui_close_popup(&state.ui);
    state.ui.local_popup = spt_popup_theme_list;
    platform_buf_list_push(&state.ui.local_items, STR("dracula"));
    platform_buf_list_push(&state.ui.local_items, STR("nord"));
    CHECK(shows(&v, "Themes"));
    CHECK(shows(&v, "nord"));

    // the keys typed so far, and what they can go on to
    spt_ui_close_popup(&state.ui);
    CHECK(spt_key_sequence_parse(STR("g"), &state.ui.input));
    CHECK(shows(&v, "Shortcuts"));
    state.ui.input = (struct spt_key_sequence){0};

    // the problems row, over everything
    spt_problem_set(spt_problem_no_player, STR("no player"));
    struct buf screen;
    buf_init(&screen, alloc_heap());
    drawn(&v, 80, 24, &screen);
    CHECK(str_find(buf_str(&screen), STR(" ! no player")) == 0);
    buf_drop(&screen);
    spt_problem_clear(spt_problem_no_player);
    state_down();
}

static void palette(void) {
    state_up();
    struct spt_view v = view_of();
    spt_player_set_playback(&state.player, false, nullptr, v.mono_ms);
    state.ui.screen.popup.some = true;
    struct spt_palette_popup *p = &state.ui.screen.popup.value.command_palette.value;
    state.ui.screen.popup.value.command_palette.some = true;
    p->shown.some = true;
    buf_init(&p->shown.value, alloc_heap());
    buf_put(&p->shown.value,
            STR("{\"rows\":[{\"name\":\"Playback\",\"description\":\"\",\"depth\":0,\"isFolder\":true,"
                "\"isSelected\":false,\"nameMatchIndices\":null},{\"name\":\"Next track\",\"description\":\"skip\","
                "\"depth\":1,\"isFolder\":false,\"isSelected\":true,\"nameMatchIndices\":[0]}],\"prompt\":{\"query\":"
                "\"ne\",\"ghost\":\"xt\",\"hint\":\"\",\"scopePath\":null}}"));
    CHECK(shows(&v, "Command palette"));
    CHECK(shows(&v, "\xE2\x80\xBA next"));
    CHECK(shows(&v, "\xE2\x96\xB8 Playback"));
    CHECK(shows(&v, "    Next track  skip"));

    p->shown.some = false;
    buf_drop(&p->shown.value);
    p->failed.some = true;
    buf_init(&p->failed.value, alloc_heap());
    buf_put(&p->failed.value, STR("no menu"));
    CHECK(shows(&v, "Press any key to close."));
    state_down();
}

// --- The info panel (info.rs's tests) --------------------------------------------------------------------

#define INFO_PATH "C:\\Program Files\\at-home\\spt\\v0.25.1.4\\spotify_player.exe"
#define INFO_HINT "Drag to select text. Press any key to close."

static void info_drawn(uint16_t columns, uint16_t height, struct buf *out) {
    struct platform_buf_list labels, values, text;
    platform_buf_list_init(&labels, alloc_heap());
    platform_buf_list_init(&values, alloc_heap());
    platform_buf_list_init(&text, alloc_heap());
    platform_buf_list_push(&labels, STR("Repo"));
    platform_buf_list_push(&values, STR("ordos/spotify-player"));
    platform_buf_list_push(&labels, STR("Installed"));
    platform_buf_list_push(&values, STR(INFO_PATH));
    spt_ui_info_text(&labels, &values, &text);
    struct tui_test_backend backend;
    tui_test_backend_init(&backend, alloc_heap(), columns, height);
    struct tui_terminal terminal;
    struct error err;
    CHECK(tui_terminal_init(&terminal, alloc_heap(), &backend.base, (struct tui_viewport){0}, &err) == status_ok);
    struct tui_frame f;
    CHECK(tui_terminal_begin(&terminal, &f, &err) == status_ok);
    struct tui_rect area = spt_ui_info_area(&f, f.area, &text);
    spt_ui_info_paragraph(&f, &text, tui_rect_inner(area, (struct tui_margin){1, 1}));
    screen_of(f.buffer, out);
    CHECK(tui_terminal_end(&terminal, &f, &err) == status_ok);
    tui_terminal_drop(&terminal);
    tui_test_backend_drop(&backend);
    platform_buf_list_drop(&labels);
    platform_buf_list_drop(&values);
    platform_buf_list_drop(&text);
}

// s with its white space left out.
static void letters(struct buf *out, str s) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] != ' ' && s.ptr[i] != '\n') buf_put_byte(out, s.ptr[i]);
    }
}

static bool holds(str haystack, str needle) {
    return str_find(haystack, needle) < haystack.len;
}

static void info(void) {
    // a value stays on one row when the terminal has room
    struct buf screen;
    buf_init(&screen, alloc_heap());
    info_drawn(120, 30, &screen);
    CHECK(holds(buf_str(&screen), STR("Repo       ordos/spotify-player")));
    CHECK(holds(buf_str(&screen), STR("Installed  " INFO_PATH)));
    CHECK(holds(buf_str(&screen), STR(INFO_HINT)));
    buf_drop(&screen);

    // a narrow terminal wraps the value instead of cutting it
    buf_init(&screen, alloc_heap());
    info_drawn(44, 16, &screen);
    struct buf all, path, hint;
    buf_init(&all, alloc_heap());
    buf_init(&path, alloc_heap());
    buf_init(&hint, alloc_heap());
    letters(&all, buf_str(&screen));
    letters(&path, STR(INFO_PATH));
    letters(&hint, STR(INFO_HINT));
    CHECK(holds(buf_str(&all), buf_str(&path)));
    CHECK(holds(buf_str(&all), buf_str(&hint)));
    buf_drop(&all);
    buf_drop(&path);
    buf_drop(&hint);
    buf_drop(&screen);

    // a short terminal still draws within its bounds
    buf_init(&screen, alloc_heap());
    info_drawn(30, 4, &screen);
    CHECK(holds(buf_str(&screen), STR("Repo")));
    buf_drop(&screen);
}

int main(void) {
    bidi();
    problems();
    playback();
    popups();
    palette();
    info();
    spt_problems_finish();
    return check_end("ui_test");
}

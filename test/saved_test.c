// spt's save (saved.c, ORD-713): ix/save's kit on it (every field, save -> restore -> save the same
// bytes, every kept save restored), a restore that never fails (a theme that is gone), the
// checkpoint: written as the state changes, read back by a restore, and saying whether spt
// was open; and the settings in it: Nelson's values as the defaults, a change kept, kept through
// the checkpoint, and read by a subcommand beside the open spt that holds the save.
#include "check.h"
#include "config.h"
#include "platform.h"
#include "save/kit.h"
#include "problem.h"
#include "saved.h"

#include "save/save.h"
#include "spotify_player.h"

static struct allocator *heap;
static struct spt_configs configs;
static struct spt_state state;

static void state_up(void) {
    struct buf temp, cache;
    buf_init(&temp, heap);
    buf_init(&cache, heap);
    platform_temp_dir(&temp);
    platform_path_join(&cache, buf_str(&temp), STR("spt-saved-test-not-there"));
    struct error err;
    CHECK(spt_configs_load(&configs, nullptr, buf_str(&cache), heap, &err) == status_ok);
    buf_drop(&cache);
    buf_drop(&temp);
    // a second theme beside the default (the settings name "dracula", which isn't here, so the
    // default is the configured one)
    struct spt_theme *t = DECL_PUSH(configs.theme.themes, heap);
    buf_init(&t->name, heap);
    buf_put(&t->name, STR("solarized"));
    spt_state_init(&state, &configs, heap);
}

static void state_down(void) {
    spt_state_drop(&state);
    spt_configs_drop(&configs);
}

// Every setting changed, each away from its kind's zero.
static struct spt_settings every_setting = {
    .theme = STR("solarized"), .has_theme = true,
    .session_file = STR("session.json"), .has_session_file = true,
    .cast_server = STR("127.0.0.1"), .has_cast_server = true,
    .device_name = STR("Den"), .has_device_name = true,
    .playback_format = STR("{track}"), .has_playback_format = true,
    .tracks_playback_limit = 10, .has_tracks_playback_limit = true,
    .top_tracks_limit = 20, .has_top_tracks_limit = true,
    .app_refresh_duration_in_ms = 64, .has_app_refresh_duration_in_ms = true,
    .page_size_in_rows = 30, .has_page_size_in_rows = true,
    .play_icon = STR(">"), .has_play_icon = true,
    .pause_icon = STR("||"), .has_pause_icon = true,
    .liked_icon = STR("*"), .has_liked_icon = true,
    .explicit_icon = STR("[E]"), .has_explicit_icon = true,
    .border_type = spt_border_thick, .has_border_type = true,
    .progress_bar_type = spt_progress_bar_rectangle, .has_progress_bar_type = true,
    .progress_bar_position = spt_progress_bar_at_right, .has_progress_bar_position = true,
    .playback_window_position = spt_position_bottom, .has_playback_window_position = true,
    .playback_window_height = 8, .has_playback_window_height = true,
    .library_playlist_percent = 30, .has_library_playlist_percent = true,
    .library_album_percent = 30, .has_library_album_percent = true,
    .genre_num = 3, .has_genre_num = true,
    .enable_media_control = true, .has_enable_media_control = true,
    .enable_audio_visualization = true, .has_enable_audio_visualization = true,
    .ascii_cover = spt_ascii_cover_off, .has_ascii_cover = true,
    .enable_cover_image_cache = true, .has_enable_cover_image_cache = true,
    .seek_duration_secs = 10, .has_seek_duration_secs = true,
    .sort_artist_albums_by_type = true, .has_sort_artist_albums_by_type = true,
    .volume_scroll_step = 2, .has_volume_scroll_step = true,
    .enable_mouse_scroll_volume = true, .has_enable_mouse_scroll_volume = true,
    .enable_relative_line_number = true, .has_enable_relative_line_number = true,
};

// Together they set every field away from its default.
static struct spt_save sample_one(void) {
    return (struct spt_save){
        .open = true, .theme = STR("solarized"), .settings = &every_setting, .undone = STR("add to the playlist"),
        .again = STR("1766678400000 pause\n")};
}

static struct spt_save sample_two(void) {
    return (struct spt_save){.mouse_to_terminal = true};
}

static void the_kit(void) {
    struct spt_save one = sample_one(), two = sample_two();
    const void *samples[] = {&one, &two};
    struct save_kit kit = {&spt_save_desc, spt_save_declaration, samples, 2, nullptr, nullptr};
    struct error err;
    if (save_kit_check(&kit, &err) != status_ok) {
        (void)fprintf(stderr, "the kit: %s\n", err.text);
        CHECK(false);
    }
}

static str theme_name(void) {
    return buf_str(&state.ui.theme->name);
}

static void a_restore(void) {
    // everything it holds
    struct spt_save s = sample_one();
    s.mouse_to_terminal = true;
    spt_save_restore(&s, &state);
    CHECK(str_eq(theme_name(), STR("solarized")));
    CHECK(!state.ui.mouse_capture);

    // a theme that is gone leaves the one shown; an empty one keeps it too
    s = (struct spt_save){.theme = STR("gone")};
    spt_save_restore(&s, &state);
    CHECK(str_eq(theme_name(), STR("solarized")));
    CHECK(state.ui.mouse_capture);
    state.ui.theme = &configs.theme.themes.items[0];

    // the state as a save: the settings' theme is none, another is named
    spt_save_fill(&s, &state);
    CHECK(s.open && s.theme.len == 0 && !s.mouse_to_terminal);
    state.ui.theme = &configs.theme.themes.items[1];
    state.ui.mouse_capture = false;
    state.ui.is_running = false;
    spt_save_fill(&s, &state);
    CHECK(!s.open && str_eq(s.theme, STR("solarized")) && s.mouse_to_terminal);
    state.ui.theme = &configs.theme.themes.items[0];
    state.ui.mouse_capture = true;
    state.ui.is_running = true;
}

// The test's own save file in the temporary folder.
static struct buf save_path(void) {
    struct buf path;
    buf_init(&path, heap);
    platform_temp_dir(&path);
    buf_format(&path, "%cspt-saved-%u.save", platform_path_separator(), (unsigned)platform_process_id());
    struct error err;
    if (platform_file_exists(buf_str(&path))) (void)platform_file_remove(buf_str(&path), &err);
    return path;
}

static void the_checkpoint(void) {
    struct buf path = save_path();
    struct error err;

    // none yet: spt wasn't open, and a restore opens as configured, writing spt open
    bool open = true;
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && !open);
    struct spt_saving saving;
    CHECK(spt_saving_open(&saving, buf_str(&path), true, &state, heap, &err) == status_ok);
    CHECK(saving.open && str_eq(theme_name(), STR("default")) && state.ui.mouse_capture);
    spt_saving_close(&saving);
    spt_saving_close(&saving); // closing a closed one does nothing
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && open);

    // another theme and the mouse left to the terminal, then a release or a crash: entry starts it
    // again, and a restore brings both back
    CHECK(spt_saving_open(&saving, buf_str(&path), false, &state, heap, &err) == status_ok);
    state.ui.theme = &configs.theme.themes.items[1];
    state.ui.mouse_capture = false;
    spt_saving_write(&saving, &state);
    spt_saving_close(&saving);
    state.ui.theme = &configs.theme.themes.items[0];
    state.ui.mouse_capture = true;
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && open);
    CHECK(spt_saving_open(&saving, buf_str(&path), true, &state, heap, &err) == status_ok);
    CHECK(str_eq(theme_name(), STR("solarized")) && !state.ui.mouse_capture);

    // quit with `q`: not started again
    state.ui.is_running = false;
    spt_saving_write(&saving, &state);
    spt_changes_asked(&state.changes, STR("play"));
    spt_saving_write(&saving, &state);
    spt_changes_over(&state.changes, STR("play"));
    spt_saving_close(&saving);
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && !open);

    // without a restore, the configured theme and mouse stand
    state.ui.theme = &configs.theme.themes.items[0];
    state.ui.mouse_capture = true;
    state.ui.is_running = true;
    CHECK(spt_saving_open(&saving, buf_str(&path), false, &state, heap, &err) == status_ok);
    CHECK(str_eq(theme_name(), STR("default")) && state.ui.mouse_capture);
    // what the last window left undone is said once
    struct buf said;
    buf_init(&said, heap);
    CHECK(spt_problem_get(spt_problem_command, &said));
    CHECK(str_eq(buf_str(&said), STR("As spt closed last time, this may not have gone through: play")));
    spt_problem_clear(spt_problem_command);
    spt_saving_close(&saving);
    CHECK(spt_saving_open(&saving, buf_str(&path), false, &state, heap, &err) == status_ok);
    CHECK(!spt_problem_get(spt_problem_command, &said));
    buf_drop(&said);
    spt_saving_close(&saving);

    (void)platform_file_remove(buf_str(&path), &err);
    buf_drop(&path);
}

// The settings with none changed: Nelson's, from the app.toml ix/ix's data held.
static void nelsons_settings(void) {
    const struct spt_settings *s = &configs.app;
    CHECK(str_eq(s->theme, STR("dracula")));
    CHECK(str_eq(s->session_file, STR("\\\\NelsonNAS\\spt\\last_session.json")));
    // which no test saves to
    CHECK(SPT_OWN_SESSION || str_starts_with(buf_str(&state.session.path), buf_str(&configs.cache_folder)));
    CHECK(str_eq(s->cast_server, STR("spt.home.romaine.life")));
    CHECK(str_eq(s->device_name, STR("Home")));
    CHECK(str_eq(s->playback_format, STR("{status} {track} \u2022 {artists} {liked}\n{album} \u2022 {genres}\n{metadata}")));
    CHECK(str_eq(s->play_icon, STR("\u25B6")) && str_eq(s->pause_icon, STR("\u258C\u258C")));
    CHECK(str_eq(s->liked_icon, STR("\u2665")) && str_eq(s->explicit_icon, STR("(E)")));
    CHECK(s->tracks_playback_limit == 50 && s->top_tracks_limit == 100 && s->app_refresh_duration_in_ms == 32);
    CHECK(s->page_size_in_rows == 20 && s->genre_num == 2 && s->seek_duration_secs == 5 && s->volume_scroll_step == 5);
    CHECK(s->border_type == spt_border_plain && s->progress_bar_type == spt_progress_bar_rectangle);
    CHECK(s->progress_bar_position == spt_progress_bar_at_bottom && s->playback_window_position == spt_position_top);
    CHECK(s->playback_window_height == 6 && s->library_playlist_percent == 40 && s->library_album_percent == 40);
    CHECK(!s->enable_media_control && !s->enable_audio_visualization && s->enable_cover_image_cache);
    CHECK(s->ascii_cover == spt_ascii_cover_pulse && !s->sort_artist_albums_by_type);
    CHECK(!s->enable_mouse_scroll_volume && !s->enable_relative_line_number);
    CHECK(spt_playback_metadata_field_count == 4 && str_eq(spt_playback_metadata_fields[3], STR("device")));
}

// A setting changed in the save is in force, the rest stay the defaults; a layout the library can't
// have is refused.
static void changed_settings(void) {
    struct spt_settings changed = {.cast_server = STR("127.0.0.1"), .has_cast_server = true};
    struct spt_configs c;
    struct error err;
    CHECK(spt_configs_load(&c, &changed, STR("cache"), heap, &err) == status_ok);
    CHECK(str_eq(c.app.cast_server, STR("127.0.0.1")) && c.app.has_cast_server);
    CHECK(str_eq(c.app.theme, STR("dracula")) && !c.app.has_theme);
    spt_configs_drop(&c);
    struct spt_settings too_wide = {.library_album_percent = 60, .has_library_album_percent = true};
    CHECK(spt_configs_load(&c, &too_wide, STR("cache"), heap, &err) != status_ok);
    CHECK(str_find(error_text(&err), STR("cannot be greater than 99")) < error_text(&err).len);
}

// The checkpoint keeps the settings changed: read back as they were, before the configs are made.
static void settings_kept(void) {
    struct buf path = save_path();
    struct error err;
    struct spt_save saved;
    // no save: none changed
    spt_saved_read(buf_str(&path), &saved, heap);
    CHECK(saved.settings == nullptr);
    lang_clear(heap, &spt_save_desc, &saved);

    struct spt_settings changed = {.cast_server = STR("127.0.0.1"), .has_cast_server = true};
    struct spt_configs c;
    CHECK(spt_configs_load(&c, &changed, buf_str(&configs.cache_folder), heap, &err) == status_ok);
    struct spt_state s;
    spt_state_init(&s, &c, heap);
    struct spt_saving saving;
    CHECK(spt_saving_open(&saving, buf_str(&path), false, &s, heap, &err) == status_ok);
    spt_saving_close(&saving);

    // a subcommand beside the open spt reads the settings it holds, and the open spt goes on writing its save
    CHECK(spt_saving_open(&saving, buf_str(&path), false, &s, heap, &err) == status_ok);
    spt_saved_read(buf_str(&path), &saved, heap);
    CHECK(saved.settings != nullptr && saved.settings->has_cast_server);
    lang_clear(heap, &spt_save_desc, &saved);
    s.ui.mouse_capture = !s.ui.mouse_capture;
    spt_saving_write(&saving, &s);
    CHECK(!saving.failed);
    spt_saving_close(&saving);
    spt_state_drop(&s);
    spt_configs_drop(&c);

    spt_saved_read(buf_str(&path), &saved, heap);
    CHECK(saved.settings != nullptr && saved.settings->has_cast_server && !saved.settings->has_theme);
    CHECK(saved.mouse_to_terminal);
    CHECK(saved.settings != nullptr && str_eq(saved.settings->cast_server, STR("127.0.0.1")));
    CHECK(spt_configs_load(&c, saved.settings, STR("cache"), heap, &err) == status_ok);
    CHECK(str_eq(c.app.cast_server, STR("127.0.0.1")));
    spt_configs_drop(&c);
    lang_clear(heap, &spt_save_desc, &saved);

    (void)platform_file_remove(buf_str(&path), &err);
    buf_drop(&path);
}

int main(void) {
    heap = alloc_heap();
    state_up();
    the_kit();
    a_restore();
    the_checkpoint();
    nelsons_settings();
    changed_settings();
    settings_kept();
    state_down();
    spt_problems_finish();
    return check_end("saved_test");
}

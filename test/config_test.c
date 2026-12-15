// app.toml, keymap.toml and theme.toml read as config/mod.rs, keymap.rs and theme.rs read them.
#include "../src/config.h"

#include "platform.h"

#include "check.h"

// app.toml as the Rust's spt (0.25.13, the PC build: features cast, media-control, ascii-cover) wrote
// it into an empty config folder.
static const char rust_default_app_toml[] =
    "theme = \"dracula\"\n"
    "client_id = \"d420a117a32841c2b3474932e49fb54b\"\n"
    "login_redirect_uri = \"http://127.0.0.1:8989/login\"\n"
    "kept_playlists = []\n"
    "playback_format = \"\"\"\n"
    "{status} {track} • {artists} {liked}\n"
    "{album} • {genres}\n"
    "{metadata}\"\"\"\n"
    "playback_metadata_fields = [\n"
    "    \"repeat\",\n"
    "    \"shuffle\",\n"
    "    \"volume\",\n"
    "    \"device\",\n"
    "]\n"
    "tracks_playback_limit = 50\n"
    "top_tracks_limit = 100\n"
    "app_refresh_duration_in_ms = 32\n"
    "playback_refresh_duration_in_ms = 0\n"
    "page_size_in_rows = 20\n"
    "play_icon = \"▶\"\n"
    "pause_icon = \"▌▌\"\n"
    "liked_icon = \"♥\"\n"
    "explicit_icon = \"(E)\"\n"
    "border_type = \"Plain\"\n"
    "progress_bar_type = \"Rectangle\"\n"
    "progress_bar_position = \"Bottom\"\n"
    "genre_num = 2\n"
    "enable_media_control = false\n"
    "cast_server = \"spt.home.romaine.life\"\n"
    "enable_audio_visualization = false\n"
    "ascii_cover = \"Pulse\"\n"
    "enable_cover_image_cache = true\n"
    "seek_duration_secs = 5\n"
    "sort_artist_albums_by_type = false\n"
    "volume_scroll_step = 5\n"
    "enable_mouse_scroll_volume = false\n"
    "custom_queue = true\n"
    "enable_relative_line_number = false\n"
    "\n"
    "[layout]\n"
    "playback_window_position = \"Top\"\n"
    "playback_window_height = 6\n"
    "\n"
    "[layout.library]\n"
    "playlist_percent = 40\n"
    "album_percent = 40\n"
    "\n"
    "[device]\n"
    "name = \"spotify-player\"\n"
    "device_type = \"speaker\"\n"
    "volume = 70\n"
    "bitrate = 320\n"
    "audio_cache = false\n"
    "normalization = false\n"
    "autoplay = false\n";

static bool has(struct error *err, const char *words) {
    return str_find(error_text(err), str_from(words)) < error_text(err).len;
}

static void default_app_toml_is_the_rusts(void) {
    struct spt_app_config c;
    spt_app_config_default(&c, alloc_heap());
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_app_config_write(&c, &out);
    CHECK(str_eq(buf_str(&out), STR(rust_default_app_toml)));
    if (!str_eq(buf_str(&out), STR(rust_default_app_toml))) {
        (void)fprintf(stderr, "%.*s", (int)out.len, out.ptr);
    }
    // and it reads back as the defaults
    struct spt_app_config back;
    struct error err;
    CHECK(spt_app_config_parse(buf_str(&out), &back, alloc_heap(), &err) == status_ok);
    struct buf again;
    buf_init(&again, alloc_heap());
    spt_app_config_write(&back, &again);
    CHECK(str_eq(buf_str(&again), buf_str(&out)));
    buf_drop(&again);
    spt_app_config_drop(&back);
    buf_drop(&out);
    spt_app_config_drop(&c);
}

static void app_toml_merges_onto_the_defaults(void) {
    struct spt_app_config c;
    struct error err;
    CHECK(spt_app_config_parse(STR("theme = \"nord\"\n"
                                   "unknown_key = 1\n"
                                   // an older build's file still names it
                                   "client_port = 8080\n"
                                   "pause_on_startup = true\n"
                                   "playback_metadata_fields = [\"volume\"]\n"
                                   "session_file = 'x/last_session.json'\n"
                                   "[layout]\n"
                                   "playback_window_height = 9\n"
                                   "[device]\n"
                                   "name = \"Home\"\n"
                                   "[[kept_playlists]]\n"
                                   "id = \"abc\"\n"),
                               &c, alloc_heap(), &err) == status_ok);
    CHECK(str_eq(buf_str(&c.theme), STR("nord")));
    CHECK(c.playback_metadata_fields.len == 1);
    CHECK(c.layout.playback_window_height == 9);
    CHECK(c.layout.playback_window_position == spt_position_top);
    CHECK(c.layout.library.playlist_percent == 40);
    CHECK(str_eq(buf_str(&c.device.name), STR("Home")));
    CHECK(c.device.volume == 70);
    CHECK(c.kept_playlists.len == 1 && c.kept_playlists.items[0].buffer == 200);
    CHECK(!c.kept_playlists.items[0].radio_from.some);
    CHECK(c.session_file.some);
    struct spt_configs configs = {.app = c};
    buf_init(&configs.cache_folder, alloc_heap());
    CHECK(str_eq(spt_session_folder(&configs), STR("x")));
    spt_app_config_drop(&c);
}

static void an_optional_value_that_cant_be_read_is_left_out(void) {
    struct spt_app_config c;
    struct error err;
    CHECK(spt_app_config_parse(STR("ap_port = \"x\"\nproxy = 5\ntheme = \"t\"\n"
                                   "client_id_command = { args = [] }\n"),
                               &c, alloc_heap(), &err) == status_ok);
    CHECK(!c.ap_port.some && !c.proxy.some && !c.client_id_command.some);
    CHECK(str_eq(buf_str(&c.theme), STR("t")));
    spt_app_config_drop(&c);
    // any other value that can't be read fails
    CHECK(spt_app_config_parse(STR("ap_port = \"x\"\ngenre_num = \"x\"\n"), &c, alloc_heap(), &err) ==
          status_failed);
    CHECK(spt_app_config_parse(STR("border_type = \"Wavy\"\n"), &c, alloc_heap(), &err) == status_failed);
    CHECK(spt_app_config_parse(STR("layout = 5\n"), &c, alloc_heap(), &err) == status_failed);
    CHECK(spt_app_config_parse(STR("[[kept_playlists]]\nbuffer = 1\n"), &c, alloc_heap(), &err) == status_failed);
    CHECK(spt_app_config_parse(STR("theme = \n"), &c, alloc_heap(), &err) == status_failed);
}

static void the_layout_is_checked(void) {
    struct spt_app_config c;
    struct error err;
    CHECK(spt_app_config_parse(STR("[layout.library]\nplaylist_percent = 50\nalbum_percent = 50\n"), &c,
                               alloc_heap(), &err) == status_ok);
    CHECK(spt_app_config_check(&c, &err) == status_failed);
    CHECK(has(&err, "Invalid library layout: summation of album_percent and playlist_percent cannot be greater "
                    "than 99!"));
    spt_app_config_drop(&c);
}

static void app_toml_is_written_when_missing(void) {
    struct buf temp, dir;
    buf_init(&temp, alloc_heap());
    buf_init(&dir, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-config-%llx", (unsigned long long)r);
    platform_path_join(&dir, buf_str(&temp), (str){leaf, (size_t)len});
    CHECK(platform_dir_create_all(buf_str(&dir), &err) == status_ok);

    struct spt_app_config c;
    CHECK(spt_app_config_load(buf_str(&dir), &c, alloc_heap(), &err) == status_ok);
    spt_app_config_drop(&c);
    struct buf path, text;
    buf_init(&path, alloc_heap());
    buf_init(&text, alloc_heap());
    platform_path_join(&path, buf_str(&dir), STR("app.toml"));
    CHECK(platform_file_read(buf_str(&path), &text, &err) == status_ok);
    CHECK(str_eq(buf_str(&text), STR(rust_default_app_toml)));

    // keymap.toml and theme.toml left out: the defaults, and the Rust's warning
    struct spt_keymap_config keys;
    struct buf warning;
    buf_init(&warning, alloc_heap());
    CHECK(spt_keymap_config_load(buf_str(&dir), &keys, &warning, alloc_heap(), &err) == status_ok);
    CHECK(keys.keymaps.len == 81 && keys.actions.len == 1);
    CHECK(str_starts_with(buf_str(&warning), STR("Failed to open the keymap config file (path=\"")));
    CHECK(str_ends_with(buf_str(&warning), STR(". Use the default configurations instead")));
    spt_keymap_config_drop(&keys);
    struct spt_theme_config themes;
    buf_clear(&warning);
    CHECK(spt_theme_config_load(buf_str(&dir), &themes, &warning, alloc_heap(), &err) == status_ok);
    CHECK(themes.themes.len == 1);
    CHECK(str_starts_with(buf_str(&warning), STR("Failed to open the theme config file (path=\"")));
    spt_theme_config_drop(&themes);

    CHECK(platform_dir_remove_all(buf_str(&dir), &err) == status_ok);
    buf_drop(&warning);
    buf_drop(&text);
    buf_drop(&path);
    buf_drop(&dir);
    buf_drop(&temp);
}

static void overrides_set_one_key(void) {
    struct spt_app_config c;
    struct error err;
    spt_app_config_default(&c, alloc_heap());
    CHECK(spt_app_config_override(&c, STR("layout.playback_window_height"), STR("12"), alloc_heap(), &err) ==
          status_ok);
    CHECK(c.layout.playback_window_height == 12);
    CHECK(spt_app_config_override(&c, STR("theme"), STR("nord"), alloc_heap(), &err) == status_ok);
    CHECK(str_eq(buf_str(&c.theme), STR("nord")));
    CHECK(spt_app_config_override(&c, STR("enable_audio_visualization"), STR("true"), alloc_heap(), &err) ==
          status_ok);
    CHECK(c.enable_audio_visualization);
    CHECK(spt_app_config_override(&c, STR("nope.x"), STR("1"), alloc_heap(), &err) == status_failed);
    CHECK(has(&err, "Config key 'nope' not found in path 'nope.x'"));
    CHECK(spt_app_config_override(&c, STR("theme.x"), STR("1"), alloc_heap(), &err) == status_failed);
    CHECK(has(&err, "'theme.x' is not a valid config path"));
    CHECK(spt_app_config_override(&c, STR("genre_num"), STR("abc"), alloc_heap(), &err) == status_failed);
    CHECK(c.genre_num == 2);
    spt_app_config_drop(&c);
}

static struct spt_key_sequence seq(const char *s) {
    struct spt_key_sequence out;
    CHECK(spt_key_sequence_parse(str_from(s), &out));
    return out;
}

static void keymaps_merge_over_the_defaults(void) {
    struct spt_keymap_config k;
    spt_keymap_config_default(&k, alloc_heap());
    struct spt_command c;
    struct spt_key_sequence q = seq("q"), gg = seq("g g"), g = seq("g"), x = seq("x");
    CHECK(spt_keymap_find_command(&k, &q, &c) && c.kind == spt_command_quit);
    CHECK(spt_keymap_has_prefix(&k, &g));
    CHECK(!spt_keymap_find_command(&k, &g, &c));
    CHECK(spt_keymap_find_command(&k, &gg, &c) && c.kind == spt_command_select_first_or_scroll_to_top);
    enum spt_action action;
    enum spt_action_target target;
    struct spt_key_sequence g_r = seq("g R");
    CHECK(spt_keymap_find_action(&k, &g_r, &action, &target) && action == spt_action_go_to_random_song_radio &&
          target == spt_action_target_selected_item);

    struct error err;
    CHECK(spt_keymap_config_parse(STR("[[keymaps]]\nkey_sequence = \"q\"\ncommand = \"None\"\n"
                                      "[[keymaps]]\nkey_sequence = \"x\"\n"
                                      "command = { VolumeChange = { offset = 1 } }\n"
                                      "[[actions]]\nkey_sequence = \"g A\"\naction = \"GoToArtist\"\n"
                                      "[[actions]]\nkey_sequence = \"g Z\"\naction = \"CopyLink\"\n"
                                      "target = \"PlayingTrack\"\n"),
                                  &k, &err) == status_ok);
    // the file's first, then the defaults it doesn't map; None maps nothing
    CHECK(k.keymaps.len == 82);
    CHECK(!spt_keymap_find_command(&k, &q, &c));
    CHECK(spt_keymap_find_command(&k, &x, &c) && c.offset == 1);
    CHECK(k.actions.len == 3);
    CHECK(k.actions.items[0].target == spt_action_target_selected_item);
    CHECK(k.actions.items[1].target == spt_action_target_playing_track);
    struct buf line;
    buf_init(&line, alloc_heap());
    spt_keymap_write(&line, &k.keymaps.items[1]);
    CHECK(str_eq(buf_str(&line), STR("x -> VolumeChange { offset: 1 }: change playback volume by 1")));
    buf_drop(&line);

    CHECK(spt_keymap_config_parse(STR("[[keymaps]]\nkey_sequence = \"g  g\"\ncommand = \"Quit\"\n"), &k, &err) ==
          status_failed);
    CHECK(has(&err, "failed to parse key sequence: invalid key sequence g  g"));
    CHECK(k.keymaps.len == 82);
    spt_keymap_config_drop(&k);
}

static void themes_add_to_the_default(void) {
    struct spt_theme_config t;
    spt_theme_config_default(&t, alloc_heap());
    const struct spt_theme *d = spt_theme_find(&t, STR("default"));
    CHECK(d != nullptr);
    struct tui_style s = spt_theme_component(d, spt_component_playback_track);
    CHECK(s.has_fg && s.fg.kind == tui_color_cyan && tui_style_has(s, TUI_BOLD));
    s = spt_theme_component(d, spt_component_playback_genres);
    CHECK(s.has_fg && s.fg.kind == tui_color_dark_gray && tui_style_has(s, TUI_ITALIC));
    s = spt_theme_selection(d, true);
    CHECK(tui_style_has(s, TUI_REVERSED) && tui_style_has(s, TUI_BOLD) && !s.has_fg);
    CHECK(tui_style_eq(spt_theme_selection(d, false), tui_style()));
    struct tui_color low, mid, high;
    CHECK(!spt_theme_visualization(d, &low, &mid, &high));

    struct error err;
    CHECK(spt_theme_config_parse(STR("[[themes]]\nname = \"dracula\"\n"
                                     "[themes.palette]\nbackground = \"#1e1f29\"\nblue = \"#bd93f9\"\n"
                                     "[themes.component_style]\n"
                                     "block_title = { fg = \"Blue\", modifiers = [\"Italic\"] }\n"
                                     "playback_album = { fg = \"#ff0000\" }\n"
                                     "visualization = { mid = \"Yellow\" }\n"
                                     "[[themes]]\nname = \"default\"\n"),
                                 &t, &err) == status_ok);
    CHECK(t.themes.len == 2);
    const struct spt_theme *dr = spt_theme_find(&t, STR("dracula"));
    CHECK(dr != nullptr);
    s = spt_theme_app(dr);
    CHECK(s.has_bg && s.bg.kind == tui_color_rgb && s.bg.r == 0x1e && !s.has_fg);
    s = spt_theme_component(dr, spt_component_block_title);
    CHECK(s.has_fg && s.fg.kind == tui_color_rgb && s.fg.b == 0xf9 && tui_style_has(s, TUI_ITALIC));
    s = spt_theme_component(dr, spt_component_playback_album);
    CHECK(s.has_fg && s.fg.kind == tui_color_rgb && s.fg.r == 0xff);
    // a palette colour the theme leaves out keeps ratatui's
    s = spt_theme_component(dr, spt_component_current_playing);
    CHECK(s.fg.kind == tui_color_green);
    CHECK(spt_theme_visualization(dr, &low, &mid, &high));
    CHECK(low.kind == tui_color_rgb && mid.kind == tui_color_yellow && high.kind == tui_color_red);

    CHECK(spt_theme_config_parse(STR("[[themes]]\nname = \"x\"\n[themes.component_style]\n"
                                     "like = { fg = \"#12345\" }\n"),
                                 &t, &err) == status_failed);
    CHECK(has(&err, "invalid hex color: #12345"));
    CHECK(spt_theme_config_parse(STR("[[themes]]\nname = \"x\"\n[themes.palette]\nred = \"nope\"\n"), &t, &err) ==
          status_failed);
    CHECK(has(&err, "invalid color nope: Failed to parse Colors"));
    // from_str_radix takes a sign
    CHECK(spt_theme_config_parse(STR("[[themes]]\nname = \"y\"\n[themes.component_style]\n"
                                     "like = { fg = \"#+1+2+3\" }\n"),
                                 &t, &err) == status_ok);
    s = spt_theme_component(spt_theme_find(&t, STR("y")), spt_component_like);
    CHECK(s.fg.kind == tui_color_rgb && s.fg.r == 1 && s.fg.b == 3);
    spt_theme_config_drop(&t);
}

int main(void) {
    default_app_toml_is_the_rusts();
    app_toml_merges_onto_the_defaults();
    an_optional_value_that_cant_be_read_is_left_out();
    the_layout_is_checked();
    app_toml_is_written_when_missing();
    overrides_set_one_key();
    keymaps_merge_over_the_defaults();
    themes_add_to_the_default();
    CHECK(spt_ascii_cover_next(spt_ascii_cover_off) == spt_ascii_cover_pulse);
    return check_end("config_test");
}

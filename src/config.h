// The configuration (config/mod.rs, config/keymap.rs, config/theme.rs): app.toml, keymap.toml and
// theme.toml in the config folder.
#ifndef SPT_CONFIG_H
#define SPT_CONFIG_H

#include "base.h"
#include "command.h"
#include "decl.h"
#include "key.h"
#include "platform/text.h"
#include "tui.h"

// --- app.toml --------------------------------------------------------------------------------------

#define SPT_POSITIONS(X) X(spt_position_top, "Top") X(spt_position_bottom, "Bottom")
DECL_CHOICE(spt_position, SPT_POSITIONS);

#define SPT_BORDER_TYPES(X)                                                                                            \
    X(spt_border_hidden, "Hidden")                                                                                     \
    X(spt_border_plain, "Plain")                                                                                       \
    X(spt_border_rounded, "Rounded")                                                                                   \
    X(spt_border_double, "Double")                                                                                     \
    X(spt_border_thick, "Thick")
DECL_CHOICE(spt_border_type, SPT_BORDER_TYPES);

#define SPT_PROGRESS_BAR_TYPES(X) X(spt_progress_bar_line, "Line") X(spt_progress_bar_rectangle, "Rectangle")
DECL_CHOICE(spt_progress_bar_type, SPT_PROGRESS_BAR_TYPES);

#define SPT_PROGRESS_BAR_POSITIONS(X)                                                                                  \
    X(spt_progress_bar_at_bottom, "Bottom")                                                                            \
    X(spt_progress_bar_at_right, "Right")
DECL_CHOICE(spt_progress_bar_position, SPT_PROGRESS_BAR_POSITIONS);

// The ASCII cover beside the visualization: a pulse, still, or none.
#define SPT_ASCII_COVER_MODES(X)                                                                                       \
    X(spt_ascii_cover_pulse, "Pulse")                                                                                  \
    X(spt_ascii_cover_still, "Still")                                                                                  \
    X(spt_ascii_cover_off, "Off")
DECL_CHOICE(spt_ascii_cover_mode, SPT_ASCII_COVER_MODES);

// Pulse, then still, then off, then pulse.
enum spt_ascii_cover_mode spt_ascii_cover_next(enum spt_ascii_cover_mode mode);

// A program run with arguments (a hook, or the client id's command).
#define SPT_EXEC_FIELDS(X)                                                                                             \
    X(string, command, "command")                                                                                      \
    X(list(string), args, "args", .flags = DECL_DEFAULT)
DECL_RECORD(spt_exec, SPT_EXEC_FIELDS);

// A playlist the session keeps, and the radio that refills it.
#define SPT_KEPT_PLAYLIST_FIELDS(X)                                                                                    \
    X(string, id, "id")                                                                                                \
    X(opt(string), radio_from, "radio_from")                                                                           \
    X(usize, buffer, "buffer", .flags = DECL_DEFAULT)
DECL_RECORD(spt_kept_playlist, SPT_KEPT_PLAYLIST_FIELDS);

#define SPT_LIBRARY_LAYOUT_FIELDS(X)                                                                                   \
    X(u16, playlist_percent, "playlist_percent")                                                                       \
    X(u16, album_percent, "album_percent")
DECL_RECORD(spt_library_layout, SPT_LIBRARY_LAYOUT_FIELDS);

#define SPT_LAYOUT_FIELDS(X)                                                                                           \
    X(record(spt_library_layout), library, "library")                                                                  \
    X(choice(spt_position), playback_window_position, "playback_window_position")                                      \
    X(usize, playback_window_height, "playback_window_height")
DECL_RECORD(spt_layout, SPT_LAYOUT_FIELDS);

#define SPT_DEVICE_FIELDS(X)                                                                                           \
    X(string, name, "name")                                                                                            \
    X(string, device_type, "device_type")                                                                              \
    X(u8, volume, "volume")                                                                                            \
    X(u16, bitrate, "bitrate")                                                                                         \
    X(bool, audio_cache, "audio_cache")                                                                                \
    X(bool, normalization, "normalization")                                                                            \
    X(bool, autoplay, "autoplay")
DECL_RECORD(spt_device, SPT_DEVICE_FIELDS);

// AppConfig as a PC's build has it (the cast, media-control and ascii-cover features), in its
// order: the order app.toml is written in.
#define SPT_APP_FIELDS(X)                                                                                              \
    X(string, theme, "theme")                                                                                          \
    X(string, client_id, "client_id")                                                                                  \
    X(opt(record(spt_exec)), client_id_command, "client_id_command")                                                   \
    X(u16, client_port, "client_port")                                                                                 \
    X(string, login_redirect_uri, "login_redirect_uri")                                                                \
    X(opt(string), log_folder, "log_folder")                                                                           \
    X(opt(string), session_file, "session_file")                                                                       \
    X(list(record(spt_kept_playlist)), kept_playlists, "kept_playlists")                                               \
    X(opt(record(spt_exec)), player_event_hook_command, "player_event_hook_command")                                   \
    X(string, playback_format, "playback_format")                                                                      \
    X(list(string), playback_metadata_fields, "playback_metadata_fields")                                              \
    X(usize, tracks_playback_limit, "tracks_playback_limit")                                                           \
    X(usize, top_tracks_limit, "top_tracks_limit")                                                                     \
    X(opt(string), proxy, "proxy")                                                                                     \
    X(opt(u16), ap_port, "ap_port")                                                                                    \
    X(u64, app_refresh_duration_in_ms, "app_refresh_duration_in_ms")                                                   \
    X(u64, playback_refresh_duration_in_ms, "playback_refresh_duration_in_ms")                                         \
    X(usize, page_size_in_rows, "page_size_in_rows")                                                                   \
    X(string, play_icon, "play_icon")                                                                                  \
    X(string, pause_icon, "pause_icon")                                                                                \
    X(string, liked_icon, "liked_icon")                                                                                \
    X(string, explicit_icon, "explicit_icon")                                                                          \
    X(choice(spt_border_type), border_type, "border_type")                                                             \
    X(choice(spt_progress_bar_type), progress_bar_type, "progress_bar_type")                                           \
    X(choice(spt_progress_bar_position), progress_bar_position, "progress_bar_position")                               \
    X(record(spt_layout), layout, "layout")                                                                            \
    X(u8, genre_num, "genre_num")                                                                                      \
    X(bool, enable_media_control, "enable_media_control")                                                              \
    X(string, cast_server, "cast_server")                                                                              \
    X(bool, enable_audio_visualization, "enable_audio_visualization")                                                  \
    X(choice(spt_ascii_cover_mode), ascii_cover, "ascii_cover")                                                        \
    X(bool, enable_cover_image_cache, "enable_cover_image_cache")                                                      \
    X(record(spt_device), device, "device")                                                                            \
    X(u16, seek_duration_secs, "seek_duration_secs")                                                                   \
    X(bool, sort_artist_albums_by_type, "sort_artist_albums_by_type")                                                  \
    X(u8, volume_scroll_step, "volume_scroll_step")                                                                    \
    X(bool, enable_mouse_scroll_volume, "enable_mouse_scroll_volume")                                                  \
    X(bool, custom_queue, "custom_queue")                                                                              \
    X(bool, enable_relative_line_number, "enable_relative_line_number")
DECL_RECORD(spt_app_config, SPT_APP_FIELDS);

// The defaults (AppConfig::default), from a. config must own nothing yet.
void spt_app_config_default(struct spt_app_config *config, struct allocator *a);
void spt_app_config_drop(struct spt_app_config *config);

// app.toml's text read onto the defaults as config_parser2 read it: keys left out keep their
// defaults, nested tables (layout, device) merge key by key, lists are replaced whole, unknown keys
// are skipped, and an optional value that can't be read is left out rather than failing. config
// must own nothing yet; on failure it is left owning nothing.
STATUS enum status spt_app_config_parse(str text, struct spt_app_config *config, struct allocator *a,
                                        struct error *err);
// The config as toml::to_string_pretty writes it: what a missing app.toml is written with.
void spt_app_config_write(const struct spt_app_config *config, struct buf *out);
// The layout's check: the library's two parts leave the third at least 1%.
STATUS enum status spt_app_config_check(const struct spt_app_config *config, struct error *err);
// app.toml in folder read (AppConfig::new): written with the defaults when it's missing, then
// checked.
STATUS enum status spt_app_config_load(str folder, struct spt_app_config *config, struct allocator *a,
                                       struct error *err);
// --config-override KEY=VALUE: key is a dotted path ("layout.playback_window_height"), value is
// read as a TOML value, or as a string when it isn't one; the config is then read again whole.
STATUS enum status spt_app_config_override(struct spt_app_config *config, str key, str value, struct allocator *a,
                                           struct error *err);

// --- keymap.toml -------------------------------------------------------------------------------------

// A key sequence as keymap.toml has it: a string ("g g").
extern const struct decl_type spt_key_sequence_decl;

#define SPT_KEYMAP_FIELDS(X)                                                                                           \
    X(custom(spt_key_sequence), key_sequence, "key_sequence")                                                          \
    X(custom(spt_command), command, "command")
DECL_RECORD(spt_keymap, SPT_KEYMAP_FIELDS);

#define SPT_ACTION_MAP_FIELDS(X)                                                                                       \
    X(custom(spt_key_sequence), key_sequence, "key_sequence")                                                          \
    X(choice(spt_action_target), target, "target", .flags = DECL_DEFAULT)                                              \
    X(choice(spt_action), action, "action")
DECL_RECORD(spt_action_map, SPT_ACTION_MAP_FIELDS);

#define SPT_KEYMAP_CONFIG_FIELDS(X)                                                                                    \
    X(list(record(spt_keymap)), keymaps, "keymaps", .flags = DECL_DEFAULT)                                             \
    X(list(record(spt_action_map)), actions, "actions", .flags = DECL_DEFAULT)
DECL_RECORD(spt_keymap_config, SPT_KEYMAP_CONFIG_FIELDS);

// The default keymaps and actions. config must own nothing yet.
void spt_keymap_config_default(struct spt_keymap_config *config, struct allocator *a);
void spt_keymap_config_drop(struct spt_keymap_config *config);
// keymap.toml's text over the defaults: its keymaps first, then each default whose key sequence it
// doesn't map (the same for actions).
STATUS enum status spt_keymap_config_parse(str text, struct spt_keymap_config *config, struct error *err);
// keymap.toml in folder; a file that can't be opened leaves the defaults, with *warning set to
// the warning the Rust logged.
STATUS enum status spt_keymap_config_load(str folder, struct spt_keymap_config *config, struct buf *warning,
                                          struct allocator *a, struct error *err);

// Whether any keymap or action's sequence starts with prefix.
bool spt_keymap_has_prefix(const struct spt_keymap_config *config, const struct spt_key_sequence *prefix);
// The command mapped to seq, ignoring None; false when there's none.
bool spt_keymap_find_command(const struct spt_keymap_config *config, const struct spt_key_sequence *seq,
                             struct spt_command *out);
// The action mapped to seq; false when there's none.
bool spt_keymap_find_action(const struct spt_keymap_config *config, const struct spt_key_sequence *seq,
                            enum spt_action *action, enum spt_action_target *target);
// "<keys> -> <command's Debug>: <desc>", appended to out (Keymap's Display).
void spt_keymap_write(struct buf *out, const struct spt_keymap *keymap);

// --- theme.toml --------------------------------------------------------------------------------------

// A palette's colour: any colour ratatui reads ("red", "#ff0000", "42").
struct spt_palette_color {
    struct tui_color color;
};
extern const struct decl_type spt_palette_color_decl;

// A component's colour: one of the palette's sixteen by name, or #rrggbb.
enum spt_style_color_kind : uint8_t {
    spt_color_black,
    spt_color_blue,
    spt_color_cyan,
    spt_color_green,
    spt_color_magenta,
    spt_color_red,
    spt_color_white,
    spt_color_yellow,
    spt_color_bright_black,
    spt_color_bright_white,
    spt_color_bright_red,
    spt_color_bright_magenta,
    spt_color_bright_green,
    spt_color_bright_cyan,
    spt_color_bright_blue,
    spt_color_bright_yellow,
    spt_color_rgb,
};
struct spt_style_color {
    enum spt_style_color_kind kind;
    uint8_t r, g, b;
};
extern const struct decl_type spt_style_color_decl;

#define SPT_STYLE_MODIFIERS(X)                                                                                         \
    X(spt_modifier_bold, "Bold")                                                                                       \
    X(spt_modifier_dim, "Dim")                                                                                         \
    X(spt_modifier_italic, "Italic")                                                                                   \
    X(spt_modifier_underlined, "Underlined")                                                                           \
    X(spt_modifier_rapid_blink, "RapidBlink")                                                                          \
    X(spt_modifier_reversed, "Reversed")                                                                               \
    X(spt_modifier_hidden, "Hidden")                                                                                   \
    X(spt_modifier_crossed_out, "CrossedOut")
DECL_CHOICE(spt_style_modifier, SPT_STYLE_MODIFIERS);

#define SPT_THEME_STYLE_FIELDS(X)                                                                                      \
    X(opt(custom(spt_style_color)), fg, "fg")                                                                          \
    X(opt(custom(spt_style_color)), bg, "bg")                                                                          \
    X(list(choice(spt_style_modifier)), modifiers, "modifiers", .flags = DECL_DEFAULT)
DECL_RECORD(spt_theme_style, SPT_THEME_STYLE_FIELDS);

#define SPT_VISUALIZATION_STYLE_FIELDS(X)                                                                              \
    X(opt(custom(spt_style_color)), low, "low")                                                                        \
    X(opt(custom(spt_style_color)), mid, "mid")                                                                        \
    X(opt(custom(spt_style_color)), high, "high")
DECL_RECORD(spt_visualization_style, SPT_VISUALIZATION_STYLE_FIELDS);

// The components a theme styles, each with the style it has when the theme names none.
#define SPT_COMPONENTS(X)                                                                                              \
    X(block_title)                                                                                                     \
    X(border)                                                                                                          \
    X(playback_status)                                                                                                 \
    X(playback_track)                                                                                                  \
    X(playback_artists)                                                                                                \
    X(playback_album)                                                                                                  \
    X(playback_genres)                                                                                                 \
    X(playback_metadata)                                                                                               \
    X(playback_progress_bar)                                                                                           \
    X(playback_progress_bar_unfilled)                                                                                  \
    X(current_playing)                                                                                                 \
    X(page_desc)                                                                                                       \
    X(playlist_desc)                                                                                                   \
    X(table_header)                                                                                                    \
    X(selection)                                                                                                       \
    X(secondary_row)                                                                                                   \
    X(like)                                                                                                            \
    X(lyrics_played)                                                                                                   \
    X(lyrics_playing)

#define SPT_COMPONENT_ENUMERATOR_(name) spt_component_##name,
enum spt_component : uint8_t { SPT_COMPONENTS(SPT_COMPONENT_ENUMERATOR_) spt_component_count };
#undef SPT_COMPONENT_ENUMERATOR_

#define SPT_COMPONENT_STYLE_FIELDS(X)                                                                                  \
    X(opt(record(spt_theme_style)), block_title, "block_title")                                                        \
    X(opt(record(spt_theme_style)), border, "border")                                                                  \
    X(opt(record(spt_theme_style)), playback_status, "playback_status")                                                \
    X(opt(record(spt_theme_style)), playback_track, "playback_track")                                                  \
    X(opt(record(spt_theme_style)), playback_artists, "playback_artists")                                              \
    X(opt(record(spt_theme_style)), playback_album, "playback_album")                                                  \
    X(opt(record(spt_theme_style)), playback_genres, "playback_genres")                                                \
    X(opt(record(spt_theme_style)), playback_metadata, "playback_metadata")                                            \
    X(opt(record(spt_theme_style)), playback_progress_bar, "playback_progress_bar")                                    \
    X(opt(record(spt_theme_style)), playback_progress_bar_unfilled, "playback_progress_bar_unfilled")                  \
    X(opt(record(spt_theme_style)), current_playing, "current_playing")                                                \
    X(opt(record(spt_theme_style)), page_desc, "page_desc")                                                            \
    X(opt(record(spt_theme_style)), playlist_desc, "playlist_desc")                                                    \
    X(opt(record(spt_theme_style)), table_header, "table_header")                                                      \
    X(opt(record(spt_theme_style)), selection, "selection")                                                            \
    X(opt(record(spt_theme_style)), secondary_row, "secondary_row")                                                    \
    X(opt(record(spt_theme_style)), like, "like")                                                                      \
    X(opt(record(spt_theme_style)), lyrics_played, "lyrics_played")                                                    \
    X(opt(record(spt_theme_style)), lyrics_playing, "lyrics_playing")                                                  \
    X(opt(record(spt_visualization_style)), visualization, "visualization")
DECL_RECORD(spt_component_style, SPT_COMPONENT_STYLE_FIELDS);

#define SPT_PALETTE_FIELDS(X)                                                                                          \
    X(opt(custom(spt_palette_color)), background, "background")                                                        \
    X(opt(custom(spt_palette_color)), foreground, "foreground")                                                        \
    X(custom(spt_palette_color), black, "black", .flags = DECL_DEFAULT)                                                \
    X(custom(spt_palette_color), blue, "blue", .flags = DECL_DEFAULT)                                                  \
    X(custom(spt_palette_color), cyan, "cyan", .flags = DECL_DEFAULT)                                                  \
    X(custom(spt_palette_color), green, "green", .flags = DECL_DEFAULT)                                                \
    X(custom(spt_palette_color), magenta, "magenta", .flags = DECL_DEFAULT)                                            \
    X(custom(spt_palette_color), red, "red", .flags = DECL_DEFAULT)                                                    \
    X(custom(spt_palette_color), white, "white", .flags = DECL_DEFAULT)                                                \
    X(custom(spt_palette_color), yellow, "yellow", .flags = DECL_DEFAULT)                                              \
    X(custom(spt_palette_color), bright_black, "bright_black", .flags = DECL_DEFAULT)                                  \
    X(custom(spt_palette_color), bright_white, "bright_white", .flags = DECL_DEFAULT)                                  \
    X(custom(spt_palette_color), bright_red, "bright_red", .flags = DECL_DEFAULT)                                      \
    X(custom(spt_palette_color), bright_magenta, "bright_magenta", .flags = DECL_DEFAULT)                              \
    X(custom(spt_palette_color), bright_green, "bright_green", .flags = DECL_DEFAULT)                                  \
    X(custom(spt_palette_color), bright_cyan, "bright_cyan", .flags = DECL_DEFAULT)                                    \
    X(custom(spt_palette_color), bright_blue, "bright_blue", .flags = DECL_DEFAULT)                                    \
    X(custom(spt_palette_color), bright_yellow, "bright_yellow", .flags = DECL_DEFAULT)
DECL_RECORD(spt_palette, SPT_PALETTE_FIELDS);

#define SPT_THEME_FIELDS(X)                                                                                            \
    X(string, name, "name")                                                                                            \
    X(record(spt_palette), palette, "palette", .flags = DECL_DEFAULT)                                                  \
    X(record(spt_component_style), component_style, "component_style", .flags = DECL_DEFAULT)
DECL_RECORD(spt_theme, SPT_THEME_FIELDS);

#define SPT_THEME_CONFIG_FIELDS(X) X(list(record(spt_theme)), themes, "themes", .flags = DECL_DEFAULT)
DECL_RECORD(spt_theme_config, SPT_THEME_CONFIG_FIELDS);

// The one default theme, "default". config must own nothing yet.
void spt_theme_config_default(struct spt_theme_config *config, struct allocator *a);
void spt_theme_config_drop(struct spt_theme_config *config);
// theme.toml's text: each theme added after the default unless one by its name is already there.
STATUS enum status spt_theme_config_parse(str text, struct spt_theme_config *config, struct error *err);
// theme.toml in folder; a file that can't be opened leaves the default, with *warning set to the
// warning the Rust logged.
STATUS enum status spt_theme_config_load(str folder, struct spt_theme_config *config, struct buf *warning,
                                         struct allocator *a, struct error *err);
// The theme named name, or nullptr.
const struct spt_theme *spt_theme_find(const struct spt_theme_config *config, str name);

// The app's style: the palette's background and foreground, when given.
struct tui_style spt_theme_app(const struct spt_theme *theme);
// A component's style: the theme's, or the component's default.
struct tui_style spt_theme_component(const struct spt_theme *theme, enum spt_component component);
// The selection's style when active, else the plain style.
struct tui_style spt_theme_selection(const struct spt_theme *theme, bool active);
// The visualization's three colours: false when the theme gives no visualization style.
bool spt_theme_visualization(const struct spt_theme *theme, struct tui_color *low, struct tui_color *mid,
                             struct tui_color *high);

// --- The configs together (Configs) -----------------------------------------------------------------

struct spt_configs {
    struct spt_app_config app;
    struct spt_keymap_config keymap;
    struct spt_theme_config theme;
    struct buf config_folder;
    struct buf cache_folder;
};

// The folder the session's files are in: session_file's folder, else the cache folder.
str spt_session_folder(const struct spt_configs *configs);

// The three files in config_folder, with the folders (Configs::new): app.toml written with the
// defaults when it's missing, keymap.toml's and theme.toml's warnings (a file that can't be opened)
// pushed onto warnings. On failure configs owns nothing.
STATUS enum status spt_configs_load(struct spt_configs *configs, str config_folder, str cache_folder,
                                    struct platform_buf_list *warnings, struct allocator *a, struct error *err);
void spt_configs_drop(struct spt_configs *configs);

#endif

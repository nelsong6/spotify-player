// The configuration (config/mod.rs, config/keymap.rs, config/theme.rs), all of it spt's source (kb
// config-is-ix-source-not-config-repos): the settings, declared with their defaults in the save's
// definition (gen/save/save.proto, ix/language's Settings), and the keymaps and themes below. No
// file is read for any of it.
#ifndef SPT_CONFIG_H
#define SPT_CONFIG_H

#include "base.h"
#include "command.h"
#include "decl.h"
#include "key.h"
#include "platform/text.h"
#include "tui.h"

// The generated save (out/gen/save/save/save.h): the settings' struct spt_settings, and their enums
// (enum spt_position, spt_border_type, spt_progress_bar_type, spt_progress_bar_position and
// spt_ascii_cover_mode).
#include "save/save.h"

// --- The settings ------------------------------------------------------------------------------------

// The ASCII cover's mode in the shared screen's JSON (ui_state.h): its words, "Pulse", "Still" and
// "Off".
extern const struct decl_type spt_ascii_cover_mode_decl;

// Pulse, then still, then off, then pulse.
enum spt_ascii_cover_mode spt_ascii_cover_next(enum spt_ascii_cover_mode mode);

// The playback window's {metadata}, in order: a list, which a setting can't be (ix/language's
// Settings hold one value each), so it is here, as Nelson's app.toml had it.
extern const str spt_playback_metadata_fields[];
extern const size_t spt_playback_metadata_field_count;

// The layout's check: the library's two parts leave the third at least 1%.
STATUS enum status spt_settings_check(const struct spt_settings *settings, struct error *err);

// --- The keymaps -----------------------------------------------------------------------------------------

// A key sequence, as the keymaps' records hold it.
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

// --- The themes -------------------------------------------------------------------------------------------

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
    struct allocator *a;
    struct spt_settings app; // its strings its own, from a
    struct spt_keymap_config keymap;
    struct spt_theme_config theme;
    struct buf cache_folder;
};

// The folder the session's files are in: session_file's folder, else the cache folder.
str spt_session_folder(const struct spt_configs *configs);

// The configs: the settings in force (saved's changes over the defaults, saved nullptr for none),
// checked, and the default keymaps and themes, with the cache folder. On failure configs owns
// nothing.
STATUS enum status spt_configs_load(struct spt_configs *configs, const struct spt_settings *saved, str cache_folder,
                                    struct allocator *a, struct error *err);
void spt_configs_drop(struct spt_configs *configs);

#endif

// The configuration (config/mod.rs, config/keymap.rs, config/theme.rs): spt's source, no file read.
#include "config.h"

#include <stddef.h>
#include <string.h>

#include "platform.h"

// The ASCII cover's words in the shared screen's JSON, for the generated enum (the settings').
#define SPT_ASCII_COVER_MODES(X)                                                                                       \
    X(spt_ascii_cover_pulse, "Pulse")                                                                                  \
    X(spt_ascii_cover_still, "Still")                                                                                  \
    X(spt_ascii_cover_off, "Off")
DECL_DESCRIBE_CHOICE(spt_ascii_cover_mode, SPT_ASCII_COVER_MODES);
DECL_DESCRIBE_CHOICE(spt_style_modifier, SPT_STYLE_MODIFIERS);

enum spt_ascii_cover_mode spt_ascii_cover_next(enum spt_ascii_cover_mode mode) {
    switch (mode) {
    case spt_ascii_cover_pulse:
        return spt_ascii_cover_still;
    case spt_ascii_cover_still:
        return spt_ascii_cover_off;
    case spt_ascii_cover_off:
        return spt_ascii_cover_pulse;
    }
    return spt_ascii_cover_pulse;
}

static void set_string(struct buf *b, str s, struct allocator *a) {
    buf_init(b, a);
    buf_put(b, s);
}

static void no_drop(void *value) {
    (void)value;
}

// --- The settings ------------------------------------------------------------------------------------

const str spt_playback_metadata_fields[] = {STR("repeat"), STR("shuffle"), STR("volume"), STR("device")};
const size_t spt_playback_metadata_field_count = sizeof spt_playback_metadata_fields / sizeof(str);

STATUS enum status spt_settings_check(const struct spt_settings *settings, struct error *err) {
    if ((uint64_t)settings->library_album_percent + settings->library_playlist_percent > 99) {
        error_set(err, "Invalid library layout: summation of album_percent and playlist_percent cannot be greater "
                       "than 99!");
        return status_failed;
    }
    return status_ok;
}

// --- The keymaps ---------------------------------------------------------------------------------------

static bool key_sequence_is_empty(const void *value) {
    return ((const struct spt_key_sequence *)value)->len == 0;
}

const struct decl_type spt_key_sequence_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_key_sequence),
    .align = alignof(struct spt_key_sequence),
    .name = STR("struct KeySequence"),
    .drop = no_drop,
    .is_empty = key_sequence_is_empty,
};

DECL_DESCRIBE(spt_keymap, SPT_KEYMAP_FIELDS);

static void action_map_defaults(void *value, struct allocator *a) {
    (void)a;
    struct spt_action_map *m = value;
    m->target = spt_action_target_selected_item;
}
DECL_DESCRIBE(spt_action_map, SPT_ACTION_MAP_FIELDS, .defaults = action_map_defaults);
DECL_DESCRIBE(spt_keymap_config, SPT_KEYMAP_CONFIG_FIELDS, .defaulted = true);

static const struct {
    const char *keys;
    struct spt_command command;
} default_keymaps[] = {
    {"n", SPT_COMMAND(next_track)},
    {"p", SPT_COMMAND(previous_track)},
    {".", SPT_COMMAND(play_random)},
    {"space", SPT_COMMAND(resume_pause)},
    {"C-r", SPT_COMMAND(repeat)},
    {"C-s", SPT_COMMAND(shuffle)},
    {"+", {.kind = spt_command_volume_change, .offset = 5}},
    {"-", {.kind = spt_command_volume_change, .offset = -5}},
    {"_", SPT_COMMAND(mute)},
    {"^", SPT_COMMAND(seek_start)},
    {">", SPT_COMMAND(seek_forward)},
    {"<", SPT_COMMAND(seek_backward)},
    {"enter", SPT_COMMAND(choose_selected)},
    {"r", SPT_COMMAND(refresh_playback)},
    {"R", SPT_COMMAND(refresh_library)},
    {"/", SPT_COMMAND(open_command_palette)},
    {"z", SPT_COMMAND(queue)},
    {"C-z", SPT_COMMAND(add_selected_item_to_queue)},
    {"Z", SPT_COMMAND(add_selected_item_to_queue)},
    {"C-g", SPT_COMMAND(jump_to_highlight_track_in_context)},
    {"C-space", SPT_COMMAND(show_actions_on_selected_item)},
    {"g a", SPT_COMMAND(show_actions_on_selected_item)},
    {"a", SPT_COMMAND(show_actions_on_current_track)},
    {"A", SPT_COMMAND(show_actions_on_current_context)},
    {"tab", SPT_COMMAND(focus_next_window)},
    {"backtab", SPT_COMMAND(focus_previous_window)},
    {"T", SPT_COMMAND(switch_theme)},
    {"u p", SPT_COMMAND(browse_user_playlists)},
    {"u a", SPT_COMMAND(browse_user_followed_artists)},
    {"u A", SPT_COMMAND(browse_user_saved_albums)},
    {"g space", SPT_COMMAND(currently_playing_context_page)},
    {"g t", SPT_COMMAND(top_track_page)},
    {"g r", SPT_COMMAND(recently_played_track_page)},
    {"g y", SPT_COMMAND(liked_track_page)},
    {"g L", SPT_COMMAND(lyrics_page)},
    {"l", SPT_COMMAND(lyrics_page)},
    {"g l", SPT_COMMAND(library_page)},
    {"g s", SPT_COMMAND(search_page)},
    {"g b", SPT_COMMAND(browse_page)},
    {"backspace", SPT_COMMAND(previous_page)},
    {"C-q", SPT_COMMAND(previous_page)},
    {"O", SPT_COMMAND(open_spotify_link_from_clipboard)},
    {"?", SPT_COMMAND(open_command_help)},
    {"C-h", SPT_COMMAND(open_command_help)},
    {"q", SPT_COMMAND(quit)},
    {"C-c", SPT_COMMAND(quit)},
    {"esc", SPT_COMMAND(close_popup)},
    {"j", SPT_COMMAND(select_next_or_scroll_down)},
    {"C-n", SPT_COMMAND(select_next_or_scroll_down)},
    {"down", SPT_COMMAND(select_next_or_scroll_down)},
    {"k", SPT_COMMAND(select_previous_or_scroll_up)},
    {"C-p", SPT_COMMAND(select_previous_or_scroll_up)},
    {"up", SPT_COMMAND(select_previous_or_scroll_up)},
    {"page_up", SPT_COMMAND(page_select_previous_or_scroll_up)},
    {"C-b", SPT_COMMAND(page_select_previous_or_scroll_up)},
    {"page_down", SPT_COMMAND(page_select_next_or_scroll_down)},
    {"C-f", SPT_COMMAND(page_select_next_or_scroll_down)},
    {"g g", SPT_COMMAND(select_first_or_scroll_to_top)},
    {"G", SPT_COMMAND(select_last_or_scroll_to_bottom)},
    {"end", SPT_COMMAND(select_last_or_scroll_to_bottom)},
    {"s t", SPT_COMMAND(sort_track_by_title)},
    {"s a", SPT_COMMAND(sort_track_by_artists)},
    {"s A", SPT_COMMAND(sort_track_by_album)},
    {"s d", SPT_COMMAND(sort_track_by_duration)},
    {"s D", SPT_COMMAND(sort_track_by_added_date)},
    {"s r", SPT_COMMAND(reverse_track_order)},
    {"s l a", SPT_COMMAND(sort_library_alphabetically)},
    {"s l r", SPT_COMMAND(sort_library_by_recent)},
    {"C-k", SPT_COMMAND(move_playlist_item_up)},
    {"C-j", SPT_COMMAND(move_playlist_item_down)},
    {"N", SPT_COMMAND(create_playlist)},
    {"g c", SPT_COMMAND(jump_to_current_track_in_context)},
    {"g o", SPT_COMMAND(open_logs)},
    {"M", SPT_COMMAND(toggle_mouse_capture)},
    {"C", SPT_COMMAND(cycle_continue_mode)},
    {"V", SPT_COMMAND(toggle_visualization)},
    {"I", SPT_COMMAND(cycle_ascii_cover)},
    {"H", SPT_COMMAND(play_here)},
    {"P", SPT_COMMAND(play_here_on_pc)},
    {"D", SPT_COMMAND(play_here_outputs)},
    {"F", SPT_COMMAND(follow_spotify)},
    {"S", SPT_COMMAND(approve_spotify)},
};

static struct spt_key_sequence sequence_of(const char *keys) {
    struct spt_key_sequence seq;
    if (!spt_key_sequence_parse(str_from(keys), &seq)) fault("spt: invalid key sequence %s", keys);
    return seq;
}

void spt_keymap_config_default(struct spt_keymap_config *config, struct allocator *a) {
    *config = (struct spt_keymap_config){0};
    for (size_t i = 0; i < sizeof default_keymaps / sizeof default_keymaps[0]; i++) {
        struct spt_keymap *k = DECL_PUSH(config->keymaps, a);
        k->key_sequence = sequence_of(default_keymaps[i].keys);
        k->command = default_keymaps[i].command;
    }
    struct spt_action_map *m = DECL_PUSH(config->actions, a);
    m->key_sequence = sequence_of("g R");
    m->target = spt_action_target_selected_item;
    m->action = spt_action_go_to_random_song_radio;
}

void spt_keymap_config_drop(struct spt_keymap_config *config) {
    decl_drop(&spt_keymap_config_decl, config);
}

bool spt_keymap_has_prefix(const struct spt_keymap_config *config, const struct spt_key_sequence *prefix) {
    for (size_t i = 0; i < config->keymaps.len; i++) {
        if (spt_key_sequence_is_prefix(prefix, &config->keymaps.items[i].key_sequence)) return true;
    }
    for (size_t i = 0; i < config->actions.len; i++) {
        if (spt_key_sequence_is_prefix(prefix, &config->actions.items[i].key_sequence)) return true;
    }
    return false;
}

bool spt_keymap_find_command(const struct spt_keymap_config *config, const struct spt_key_sequence *seq,
                             struct spt_command *out) {
    for (size_t i = 0; i < config->keymaps.len; i++) {
        const struct spt_keymap *k = &config->keymaps.items[i];
        if (spt_key_sequence_eq(&k->key_sequence, seq) && k->command.kind != spt_command_none) {
            *out = k->command;
            return true;
        }
    }
    return false;
}

bool spt_keymap_find_action(const struct spt_keymap_config *config, const struct spt_key_sequence *seq,
                            enum spt_action *action, enum spt_action_target *target) {
    for (size_t i = 0; i < config->actions.len; i++) {
        const struct spt_action_map *m = &config->actions.items[i];
        if (spt_key_sequence_eq(&m->key_sequence, seq)) {
            *action = m->action;
            *target = m->target;
            return true;
        }
    }
    return false;
}

void spt_keymap_write(struct buf *out, const struct spt_keymap *keymap) {
    spt_key_sequence_write(out, &keymap->key_sequence);
    buf_put(out, STR(" -> "));
    spt_command_debug(out, keymap->command);
    buf_put(out, STR(": "));
    spt_command_desc(out, keymap->command);
}

// --- The themes ----------------------------------------------------------------------------------------

static bool never_empty(const void *value) {
    (void)value;
    return false;
}

const struct decl_type spt_palette_color_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_palette_color),
    .align = alignof(struct spt_palette_color),
    .name = STR("struct Color"),
    .drop = no_drop,
    .is_empty = never_empty,
};

const struct decl_type spt_style_color_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_style_color),
    .align = alignof(struct spt_style_color),
    .name = STR("enum StyleColor"),
    .drop = no_drop,
    .is_empty = never_empty,
};

DECL_DESCRIBE(spt_theme_style, SPT_THEME_STYLE_FIELDS, .defaulted = true);
DECL_DESCRIBE(spt_visualization_style, SPT_VISUALIZATION_STYLE_FIELDS, .defaulted = true);
DECL_DESCRIBE(spt_component_style, SPT_COMPONENT_STYLE_FIELDS, .defaulted = true);

static void palette_defaults(void *value, struct allocator *a) {
    (void)a;
    struct spt_palette *p = value;
    p->black.color = TUI_COLOR(black);
    p->red.color = TUI_COLOR(red);
    p->green.color = TUI_COLOR(green);
    p->yellow.color = TUI_COLOR(yellow);
    p->blue.color = TUI_COLOR(blue);
    p->magenta.color = TUI_COLOR(magenta);
    p->cyan.color = TUI_COLOR(cyan);
    p->white.color = TUI_COLOR(gray);
    p->bright_black.color = TUI_COLOR(dark_gray);
    p->bright_red.color = TUI_COLOR(light_red);
    p->bright_green.color = TUI_COLOR(light_green);
    p->bright_yellow.color = TUI_COLOR(light_yellow);
    p->bright_blue.color = TUI_COLOR(light_blue);
    p->bright_magenta.color = TUI_COLOR(light_magenta);
    p->bright_cyan.color = TUI_COLOR(light_cyan);
    p->bright_white.color = TUI_COLOR(white);
}
DECL_DESCRIBE(spt_palette, SPT_PALETTE_FIELDS, .defaulted = true, .defaults = palette_defaults);

static void theme_defaults(void *value, struct allocator *a) {
    struct spt_theme *t = value;
    palette_defaults(&t->palette, a);
}
DECL_DESCRIBE(spt_theme, SPT_THEME_FIELDS, .defaults = theme_defaults);
DECL_DESCRIBE(spt_theme_config, SPT_THEME_CONFIG_FIELDS, .defaulted = true);

void spt_theme_config_default(struct spt_theme_config *config, struct allocator *a) {
    *config = (struct spt_theme_config){0};
    struct spt_theme *t = DECL_PUSH(config->themes, a);
    set_string(&t->name, STR("default"), a);
    theme_defaults(t, a);
}

void spt_theme_config_drop(struct spt_theme_config *config) {
    decl_drop(&spt_theme_config_decl, config);
}

const struct spt_theme *spt_theme_find(const struct spt_theme_config *config, str name) {
    for (size_t i = 0; i < config->themes.len; i++) {
        if (str_eq(buf_str(&config->themes.items[i].name), name)) return &config->themes.items[i];
    }
    return nullptr;
}

static struct tui_color color_of(struct spt_style_color c, const struct spt_palette *p) {
    switch (c.kind) {
    case spt_color_black:
        return p->black.color;
    case spt_color_blue:
        return p->blue.color;
    case spt_color_cyan:
        return p->cyan.color;
    case spt_color_green:
        return p->green.color;
    case spt_color_magenta:
        return p->magenta.color;
    case spt_color_red:
        return p->red.color;
    case spt_color_white:
        return p->white.color;
    case spt_color_yellow:
        return p->yellow.color;
    case spt_color_bright_black:
        return p->bright_black.color;
    case spt_color_bright_white:
        return p->bright_white.color;
    case spt_color_bright_red:
        return p->bright_red.color;
    case spt_color_bright_magenta:
        return p->bright_magenta.color;
    case spt_color_bright_green:
        return p->bright_green.color;
    case spt_color_bright_cyan:
        return p->bright_cyan.color;
    case spt_color_bright_blue:
        return p->bright_blue.color;
    case spt_color_bright_yellow:
        return p->bright_yellow.color;
    case spt_color_rgb:
        return tui_rgb(c.r, c.g, c.b);
    }
    return TUI_RESET;
}

static const tui_modifier modifier_bits[] = {
    TUI_BOLD, TUI_DIM, TUI_ITALIC, TUI_UNDERLINED, TUI_RAPID_BLINK, TUI_REVERSED, TUI_HIDDEN, TUI_CROSSED_OUT,
};

// A theme's style for a component as ratatui's: fg, then bg, then each modifier.
static struct tui_style style_of(const struct spt_theme_style *s, const struct spt_palette *p) {
    struct tui_style style = tui_style();
    if (s->fg.some) style = tui_style_fg(style, color_of(s->fg.value, p));
    if (s->bg.some) style = tui_style_bg(style, color_of(s->bg.value, p));
    for (size_t i = 0; i < s->modifiers.len; i++) style = tui_style_add(style, modifier_bits[s->modifiers.items[i]]);
    return style;
}

// Each component's style when the theme gives none.
static const struct {
    bool has_fg, has_bg;
    enum spt_style_color_kind fg, bg;
    tui_modifier modifiers;
} component_defaults[spt_component_count] = {
    [spt_component_block_title] = {.has_fg = true, .fg = spt_color_magenta},
    [spt_component_playback_status] = {.has_fg = true, .fg = spt_color_cyan, .modifiers = TUI_BOLD},
    [spt_component_playback_track] = {.has_fg = true, .fg = spt_color_cyan, .modifiers = TUI_BOLD},
    [spt_component_playback_artists] = {.has_fg = true, .fg = spt_color_cyan, .modifiers = TUI_BOLD},
    [spt_component_playback_album] = {.has_fg = true, .fg = spt_color_yellow},
    [spt_component_playback_genres] = {.has_fg = true, .fg = spt_color_bright_black, .modifiers = TUI_ITALIC},
    [spt_component_playback_metadata] = {.has_fg = true, .fg = spt_color_bright_black},
    [spt_component_playback_progress_bar] = {.has_fg = true,
                                             .fg = spt_color_green,
                                             .has_bg = true,
                                             .bg = spt_color_bright_black},
    [spt_component_playback_progress_bar_unfilled] = {.has_bg = true, .bg = spt_color_bright_black},
    [spt_component_current_playing] = {.has_fg = true, .fg = spt_color_green, .modifiers = TUI_BOLD},
    [spt_component_page_desc] = {.has_fg = true, .fg = spt_color_cyan, .modifiers = TUI_BOLD},
    [spt_component_playlist_desc] = {.has_fg = true, .fg = spt_color_bright_black, .modifiers = TUI_DIM},
    [spt_component_table_header] = {.has_fg = true, .fg = spt_color_blue},
    // Reversed, then Bold
    [spt_component_selection] = {.modifiers = TUI_REVERSED | TUI_BOLD},
    [spt_component_lyrics_played] = {.modifiers = TUI_DIM},
    [spt_component_lyrics_playing] = {.has_fg = true, .fg = spt_color_green, .modifiers = TUI_BOLD},
};

struct tui_style spt_theme_app(const struct spt_theme *theme) {
    struct tui_style style = tui_style();
    if (theme->palette.background.some) style = tui_style_bg(style, theme->palette.background.value.color);
    if (theme->palette.foreground.some) style = tui_style_fg(style, theme->palette.foreground.value.color);
    return style;
}

// The theme's own style for a component, or nullptr when it gives none.
static const struct spt_theme_style *given_style(const struct spt_component_style *cs, enum spt_component c) {
#define SPT_COMPONENT_CASE_(name)                                                                                          case spt_component_##name:                                                                                                 return cs->name.some ? &cs->name.value : nullptr;
    switch (c) {
        SPT_COMPONENTS(SPT_COMPONENT_CASE_)
    case spt_component_count:
        break;
    }
#undef SPT_COMPONENT_CASE_
    return nullptr;
}

struct tui_style spt_theme_component(const struct spt_theme *theme, enum spt_component component) {
    const struct spt_theme_style *given = given_style(&theme->component_style, component);
    if (given != nullptr) return style_of(given, &theme->palette);
    struct tui_style style = tui_style();
    const typeof(component_defaults[0]) *d = &component_defaults[component];
    struct spt_style_color fg = {.kind = d->fg}, bg = {.kind = d->bg};
    if (d->has_fg) style = tui_style_fg(style, color_of(fg, &theme->palette));
    if (d->has_bg) style = tui_style_bg(style, color_of(bg, &theme->palette));
    if (d->modifiers != 0) style = tui_style_add(style, d->modifiers);
    return style;
}

struct tui_style spt_theme_selection(const struct spt_theme *theme, bool active) {
    return active ? spt_theme_component(theme, spt_component_selection) : tui_style();
}

bool spt_theme_visualization(const struct spt_theme *theme, struct tui_color *low, struct tui_color *mid,
                             struct tui_color *high) {
    const struct spt_palette *p = &theme->palette;
    if (!theme->component_style.visualization.some) return false;
    const struct spt_visualization_style *v = &theme->component_style.visualization.value;
    *low = color_of(v->low.some ? v->low.value : (struct spt_style_color){.kind = spt_color_blue}, p);
    *mid = color_of(v->mid.some ? v->mid.value : (struct spt_style_color){.kind = spt_color_green}, p);
    *high = color_of(v->high.some ? v->high.value : (struct spt_style_color){.kind = spt_color_red}, p);
    return true;
}

// --- The configs together -----------------------------------------------------------------------------

str spt_session_folder(const struct spt_configs *configs) {
    if (configs->app.session_file.len > 0) return platform_path_parent(configs->app.session_file);
    return buf_str(&configs->cache_folder);
}

STATUS enum status spt_configs_load(struct spt_configs *configs, const struct spt_settings *saved, str cache_folder,
                                    struct allocator *a, struct error *err) {
    *configs = (struct spt_configs){.a = a};
    struct spt_settings in_force = spt_settings_of(saved);
    if (spt_settings_check(&in_force, err) != status_ok) return status_failed;
    // the strings are saved's or the defaults': the configs keep their own
    struct spt_settings *own = lang_copy(a, &spt_settings_desc, &in_force);
    configs->app = *own;
    alloc_drop(a, own, 1, sizeof *own, alignof(struct spt_settings), ALLOC_SITE);
    spt_keymap_config_default(&configs->keymap, a);
    spt_theme_config_default(&configs->theme, a);
    buf_init(&configs->cache_folder, a);
    buf_put(&configs->cache_folder, cache_folder);
    return status_ok;
}

void spt_configs_drop(struct spt_configs *configs) {
    if (configs->a != nullptr) lang_clear(configs->a, &spt_settings_desc, &configs->app);
    spt_keymap_config_drop(&configs->keymap);
    spt_theme_config_drop(&configs->theme);
    buf_drop(&configs->cache_folder);
    *configs = (struct spt_configs){0};
}

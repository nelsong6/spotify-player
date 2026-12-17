// The configuration (config/mod.rs, config/keymap.rs, config/theme.rs).
#include "config.h"

#include <stddef.h>
#include <string.h>

#include "platform.h"
#include "tomlc17.h"
#include "yyjson.h"

DECL_DESCRIBE_CHOICE(spt_position, SPT_POSITIONS);
DECL_DESCRIBE_CHOICE(spt_border_type, SPT_BORDER_TYPES);
DECL_DESCRIBE_CHOICE(spt_progress_bar_type, SPT_PROGRESS_BAR_TYPES);
DECL_DESCRIBE_CHOICE(spt_progress_bar_position, SPT_PROGRESS_BAR_POSITIONS);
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

// A custom type's TOML error, placed as decl places its own.
STATUS [[gnu::format(printf, 3, 4)]] static enum status toml_fail(struct error *err, const toml_datum_t *d,
                                                                   const char *format, ...) {
    char why[1024];
    va_list args;
    va_start(args, format);
    (void)vsnprintf(why, sizeof why, format, args);
    va_end(args);
    error_set(err, "TOML parse error at line %d, column %d\n%s", d->lineno > 0 ? d->lineno : 1,
              d->colno > 0 ? d->colno : 1, why);
    return status_failed;
}

static void set_string(struct buf *b, str s, struct allocator *a) {
    buf_init(b, a);
    buf_put(b, s);
}

static void no_drop(void *value) {
    (void)value;
}

// --- app.toml --------------------------------------------------------------------------------------

DECL_DESCRIBE(spt_exec, SPT_EXEC_FIELDS);

static void kept_playlist_defaults(void *value, struct allocator *a) {
    (void)a;
    struct spt_kept_playlist *p = value;
    p->buffer = 200;
}
DECL_DESCRIBE(spt_kept_playlist, SPT_KEPT_PLAYLIST_FIELDS, .defaults = kept_playlist_defaults);

static void library_layout_defaults(void *value, struct allocator *a) {
    (void)a;
    struct spt_library_layout *l = value;
    l->playlist_percent = 40;
    l->album_percent = 40;
}
DECL_DESCRIBE(spt_library_layout, SPT_LIBRARY_LAYOUT_FIELDS, .defaulted = true, .defaults = library_layout_defaults);

static void layout_defaults(void *value, struct allocator *a) {
    struct spt_layout *l = value;
    library_layout_defaults(&l->library, a);
    l->playback_window_position = spt_position_top;
    l->playback_window_height = 6;
}
DECL_DESCRIBE(spt_layout, SPT_LAYOUT_FIELDS, .defaulted = true, .defaults = layout_defaults);

static void device_defaults(void *value, struct allocator *a) {
    struct spt_device *d = value;
    set_string(&d->name, STR("spotify-player"), a);
    set_string(&d->device_type, STR("speaker"), a);
    d->volume = 70;
    d->bitrate = 320;
    d->audio_cache = false;
    d->normalization = false;
    d->autoplay = false;
}
DECL_DESCRIBE(spt_device, SPT_DEVICE_FIELDS, .defaulted = true, .defaults = device_defaults);

// ncspot's client id, the default client_id (auth.rs' NCSPOT_CLIENT_ID).
#define SPT_NCSPOT_CLIENT_ID "d420a117a32841c2b3474932e49fb54b"

static void app_defaults(void *value, struct allocator *a) {
    struct spt_app_config *c = value;
    set_string(&c->theme, STR("dracula"), a);
    set_string(&c->client_id, STR(SPT_NCSPOT_CLIENT_ID), a);
    set_string(&c->login_redirect_uri, STR("http://127.0.0.1:8989/login"), a);
    set_string(&c->playback_format, STR("{status} {track} • {artists} {liked}\n{album} • {genres}\n{metadata}"), a);
    static const char *const fields[] = {"repeat", "shuffle", "volume", "device"};
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++) {
        set_string(DECL_PUSH(c->playback_metadata_fields, a), str_from(fields[i]), a);
    }
    c->tracks_playback_limit = 50;
    c->top_tracks_limit = 100;
    c->app_refresh_duration_in_ms = 32;
    c->playback_refresh_duration_in_ms = 0;
    c->page_size_in_rows = 20;
    set_string(&c->play_icon, STR("▶"), a);
    set_string(&c->pause_icon, STR("▌▌"), a);
    set_string(&c->liked_icon, STR("♥"), a);
    set_string(&c->explicit_icon, STR("(E)"), a);
    c->border_type = spt_border_plain;
    c->progress_bar_type = spt_progress_bar_rectangle;
    c->progress_bar_position = spt_progress_bar_at_bottom;
    layout_defaults(&c->layout, a);
    c->genre_num = 2;
    // Windows' default (the Rust's is true on Linux)
    c->enable_media_control = false;
    set_string(&c->cast_server, STR("spt.home.romaine.life"), a);
    c->enable_audio_visualization = false;
    c->ascii_cover = spt_ascii_cover_pulse;
    c->enable_cover_image_cache = true;
    device_defaults(&c->device, a);
    c->seek_duration_secs = 5;
    c->sort_artist_albums_by_type = false;
    c->volume_scroll_step = 5;
    c->enable_mouse_scroll_volume = false;
    c->custom_queue = true;
    c->enable_relative_line_number = false;
}
DECL_DESCRIBE(spt_app_config, SPT_APP_FIELDS, .defaulted = true, .defaults = app_defaults);

void spt_app_config_default(struct spt_app_config *config, struct allocator *a) {
    *config = (struct spt_app_config){0};
    app_defaults(config, a);
}

void spt_app_config_drop(struct spt_app_config *config) {
    decl_drop(&spt_app_config_decl, config);
}

// The Option fields: config_parser2 leaves one that can't be read as it was (None).
static bool is_optional_key(str key) {
    size_t count;
    const struct decl_field *fields = spt_app_config_decl.fields(&count);
    for (size_t i = 0; i < count; i++) {
        if (fields[i].opt && str_eq(fields[i].key, key)) return true;
    }
    return false;
}

static struct decl_toml_value empty_table(struct allocator *a) {
    struct decl_toml_value t = {.kind = decl_toml_table};
    t.items.a = a;
    t.keys.a = a;
    buf_init(&t.text, a);
    return t;
}

// Whether a table holding only key = value reads as an app config.
static bool reads_alone(str key, struct decl_toml_value *value, struct allocator *a) {
    struct decl_toml_value one = empty_table(a);
    decl_toml_set(&one, key, value);
    struct buf text;
    buf_init(&text, a);
    decl_toml_write_value(&one, &text);
    struct spt_app_config scratch = {0};
    struct error err;
    bool ok = decl_toml_read(&spt_app_config_decl, buf_str(&text), &scratch, a, &err) == status_ok;
    if (ok) spt_app_config_drop(&scratch);
    // the value goes back where it was taken from
    *value = one.items.items[0];
    one.items.items[0] = (struct decl_toml_value){0};
    decl_toml_value_drop(&one);
    buf_drop(&text);
    return ok;
}

STATUS enum status spt_app_config_parse(str text, struct spt_app_config *config, struct allocator *a,
                                        struct error *err) {
    *config = (struct spt_app_config){0};
    if (decl_toml_read(&spt_app_config_decl, text, config, a, err) == status_ok) return status_ok;
    // Read again without the optional values that can't be read, when there are any: any other
    // failure is the first read's.
    struct decl_toml_value doc;
    struct error parse_err;
    if (decl_toml_parse(text, &doc, a, &parse_err) != status_ok) return status_failed;
    struct decl_toml_value kept = empty_table(a);
    bool left_out = false;
    for (size_t i = 0; i < doc.keys.len; i++) {
        str key = buf_str(&doc.keys.items[i]);
        struct decl_toml_value *value = &doc.items.items[i];
        if (is_optional_key(key) && !reads_alone(key, value, a)) {
            left_out = true;
            continue;
        }
        decl_toml_set(&kept, key, value);
    }
    decl_toml_value_drop(&doc);
    enum status result = status_failed;
    if (left_out) {
        struct buf again;
        buf_init(&again, a);
        decl_toml_write_value(&kept, &again);
        result = decl_toml_read(&spt_app_config_decl, buf_str(&again), config, a, err);
        buf_drop(&again);
    }
    decl_toml_value_drop(&kept);
    return result;
}

// The arrays to_string_pretty writes a value a line: two or more values, none of them tables.
static bool is_pretty_array(const struct decl_toml_value *v) {
    if (v->kind != decl_toml_array || v->items.len < 2) return false;
    for (size_t i = 0; i < v->items.len; i++) {
        if (v->items.items[i].kind == decl_toml_table) return false;
    }
    return true;
}

// Each such array in the tree, moved to arrays and left as a placeholder string naming its place.
static void take_pretty_arrays(struct decl_toml_value *table, struct decl_toml_values *arrays, struct allocator *a) {
    for (size_t i = 0; i < table->items.len; i++) {
        struct decl_toml_value *v = &table->items.items[i];
        if (v->kind == decl_toml_table) {
            take_pretty_arrays(v, arrays, a);
        } else if (v->kind == decl_toml_array && !is_pretty_array(v)) {
            for (size_t j = 0; j < v->items.len; j++) {
                if (v->items.items[j].kind == decl_toml_table) take_pretty_arrays(&v->items.items[j], arrays, a);
            }
        } else if (is_pretty_array(v)) {
            *DECL_PUSH(*arrays, a) = *v;
            *v = (struct decl_toml_value){.kind = decl_toml_string};
            buf_init(&v->text, a);
            buf_format(&v->text, "@spt-pretty-array-%zu@", arrays->len - 1);
        }
    }
}

// One value as TOML writes it inline.
static void write_inline(struct buf *out, struct decl_toml_value *value, struct allocator *a) {
    struct decl_toml_value one = empty_table(a);
    decl_toml_set(&one, STR("v"), value);
    struct buf line;
    buf_init(&line, a);
    decl_toml_write_value(&one, &line);
    str s = buf_str(&line);
    // "v = <value>\n"
    s = str_slice(s, 4, s.len - 4);
    if (s.len > 0 && s.ptr[s.len - 1] == '\n') s.len--;
    buf_put(out, s);
    buf_drop(&line);
    decl_toml_value_drop(&one);
}

void spt_app_config_write(const struct spt_app_config *config, struct buf *out) {
    struct allocator *a = alloc_heap();
    struct decl_toml_value tree = {0};
    decl_toml_from(&spt_app_config_decl, config, &tree, a);
    struct decl_toml_values arrays = {0};
    take_pretty_arrays(&tree, &arrays, a);
    struct buf text;
    buf_init(&text, a);
    decl_toml_write_value(&tree, &text);
    // each placeholder, written as a quoted string, becomes its array a value a line
    str rest = buf_str(&text);
    for (size_t n = 0; n < arrays.len; n++) {
        char mark[64];
        int len = snprintf(mark, sizeof mark, "\"@spt-pretty-array-%zu@\"", n);
        size_t at = str_find(rest, (str){mark, (size_t)len});
        if (at >= rest.len) continue;
        buf_put(out, str_slice(rest, 0, at));
        buf_put(out, STR("[\n"));
        struct decl_toml_value *array = &arrays.items[n];
        for (size_t i = 0; i < array->items.len; i++) {
            buf_put(out, STR("    "));
            write_inline(out, &array->items.items[i], a);
            buf_put(out, STR(",\n"));
        }
        buf_put_byte(out, ']');
        rest = str_slice(rest, at + (size_t)len, rest.len - at - (size_t)len);
    }
    buf_put(out, rest);
    for (size_t n = 0; n < arrays.len; n++) decl_toml_value_drop(&arrays.items[n]);
    if (arrays.cap > 0) ALLOC_DROP(arrays.a, arrays.items, arrays.cap);
    buf_drop(&text);
    decl_toml_value_drop(&tree);
}

STATUS enum status spt_app_config_check(const struct spt_app_config *config, struct error *err) {
    if ((unsigned)config->layout.library.album_percent + config->layout.library.playlist_percent > 99) {
        error_set(err, "Invalid library layout: summation of album_percent and playlist_percent cannot be greater "
                       "than 99!");
        return status_failed;
    }
    return status_ok;
}

STATUS enum status spt_app_config_load(str folder, struct spt_app_config *config, struct allocator *a,
                                       struct error *err) {
    struct buf path;
    buf_init(&path, a);
    platform_path_join(&path, folder, STR("app.toml"));
    enum status result;
    if (!platform_file_exists(buf_str(&path))) {
        spt_app_config_default(config, a);
        struct buf text;
        buf_init(&text, a);
        spt_app_config_write(config, &text);
        result = platform_file_write(buf_str(&path), buf_str(&text), err);
        buf_drop(&text);
    } else {
        struct buf text;
        buf_init(&text, a);
        result = platform_file_read(buf_str(&path), &text, err);
        if (result == status_ok) {
            result = spt_app_config_parse(buf_str(&text), config, a, err);
        } else {
            *config = (struct spt_app_config){0};
        }
        buf_drop(&text);
    }
    buf_drop(&path);
    if (result == status_ok) result = spt_app_config_check(config, err);
    if (result != status_ok) spt_app_config_drop(config);
    return result;
}

// A value given on the command line as toml::Value's FromStr reads it, else as a string.
static void override_value(str value, struct decl_toml_value *out, struct allocator *a) {
    struct buf doc;
    buf_init(&doc, a);
    buf_put(&doc, STR("v = "));
    buf_put(&doc, value);
    struct decl_toml_value table;
    struct error err;
    bool parsed = decl_toml_parse(buf_str(&doc), &table, a, &err) == status_ok;
    buf_drop(&doc);
    if (parsed && table.keys.len == 1 && str_eq(buf_str(&table.keys.items[0]), STR("v"))) {
        *out = table.items.items[0];
        table.items.items[0] = (struct decl_toml_value){0};
        decl_toml_value_drop(&table);
        return;
    }
    if (parsed) decl_toml_value_drop(&table);
    *out = (struct decl_toml_value){.kind = decl_toml_string};
    set_string(&out->text, value, a);
}

// key in table set to value, which the table takes: in the old one's place when the key is there.
// decl_toml_set finds keys by byte order, and a record's table is in declared order.
static void set_key(struct decl_toml_value *table, str key, struct decl_toml_value *value) {
    for (size_t i = 0; i < table->keys.len; i++) {
        if (str_eq(buf_str(&table->keys.items[i]), key)) {
            decl_toml_value_drop(&table->items.items[i]);
            table->items.items[i] = *value;
            *value = (struct decl_toml_value){0};
            return;
        }
    }
    decl_toml_set(table, key, value);
    decl_toml_value_drop(value);
}

STATUS enum status spt_app_config_override(struct spt_app_config *config, str key, str value, struct allocator *a,
                                           struct error *err) {
    struct decl_toml_value tree = {0};
    decl_toml_from(&spt_app_config_decl, config, &tree, a);
    struct decl_toml_value *current = &tree;
    str rest = key;
    enum status result = status_ok;
    for (;;) {
        size_t dot = str_find(rest, STR("."));
        str part = str_slice(rest, 0, dot);
        if (dot >= rest.len) {
            if (current->kind != decl_toml_table) {
                error_set(err, "'%.*s' is not a valid config path", (int)key.len, key.ptr);
                result = status_failed;
                break;
            }
            struct decl_toml_value parsed;
            override_value(value, &parsed, a);
            set_key(current, part, &parsed);
            break;
        }
        // toml's get_mut: a table's key
        struct decl_toml_value *next = (struct decl_toml_value *)decl_toml_get(current, part);
        if (next == nullptr) {
            error_set(err, "Config key '%.*s' not found in path '%.*s'", (int)part.len, part.ptr, (int)key.len,
                      key.ptr);
            result = status_failed;
            break;
        }
        current = next;
        rest = str_slice(rest, dot + 1, rest.len - dot - 1);
    }
    if (result == status_ok) {
        struct buf text;
        buf_init(&text, a);
        decl_toml_write_value(&tree, &text);
        struct spt_app_config fresh;
        result = decl_toml_read(&spt_app_config_decl, buf_str(&text), &fresh, a, err);
        if (result == status_ok) {
            spt_app_config_drop(config);
            *config = fresh;
        }
        buf_drop(&text);
    }
    decl_toml_value_drop(&tree);
    return result;
}

// --- keymap.toml -------------------------------------------------------------------------------------

static void key_sequence_error(struct buf *msg, str s) {
    buf_format(msg, "failed to parse key sequence: invalid key sequence %.*s", (int)s.len, s.ptr);
}

STATUS static enum status key_sequence_read_toml(void *value, const toml_datum_t *d, struct allocator *a,
                                                 struct error *err) {
    (void)a;
    struct spt_key_sequence *seq = value;
    *seq = (struct spt_key_sequence){0};
    if (d->type != TOML_STRING) return toml_fail(err, d, "invalid type: expected a string");
    str s = {d->u.str.ptr, (size_t)d->u.str.len};
    if (spt_key_sequence_parse(s, seq)) return status_ok;
    *seq = (struct spt_key_sequence){0};
    return toml_fail(err, d, "failed to parse key sequence: invalid key sequence %.*s", (int)s.len, s.ptr);
}

STATUS static enum status key_sequence_read_json(void *value, struct yyjson_val *json, struct allocator *a,
                                                 struct error *err) {
    struct spt_key_sequence *seq = value;
    *seq = (struct spt_key_sequence){0};
    if (!yyjson_is_str(json)) {
        error_set(err, "invalid type: expected a string");
        return status_failed;
    }
    str s = {yyjson_get_str(json), yyjson_get_len(json)};
    if (spt_key_sequence_parse(s, seq)) return status_ok;
    *seq = (struct spt_key_sequence){0};
    struct buf msg;
    buf_init(&msg, a);
    key_sequence_error(&msg, s);
    error_set(err, "%.*s", (int)msg.len, msg.ptr);
    buf_drop(&msg);
    return status_failed;
}

static void key_sequence_write_json(const void *value, struct decl_json_writer *w) {
    struct buf s;
    buf_init(&s, alloc_heap());
    spt_key_sequence_write(&s, value);
    decl_json_string(w, buf_str(&s));
    buf_drop(&s);
}

static bool key_sequence_is_empty(const void *value) {
    return ((const struct spt_key_sequence *)value)->len == 0;
}

const struct decl_type spt_key_sequence_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_key_sequence),
    .align = alignof(struct spt_key_sequence),
    .name = STR("struct KeySequence"),
    .read_json = key_sequence_read_json,
    .write_json = key_sequence_write_json,
    .read_toml = key_sequence_read_toml,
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

STATUS enum status spt_keymap_config_parse(str text, struct spt_keymap_config *config, struct error *err) {
    struct allocator *a = config->keymaps.a != nullptr ? config->keymaps.a : alloc_heap();
    struct spt_keymap_config parsed;
    if (decl_toml_read(&spt_keymap_config_decl, text, &parsed, a, err) != status_ok) return status_failed;
    // the file's keymaps first, then each one before it whose key sequence the file doesn't map
    for (size_t i = 0; i < config->keymaps.len; i++) {
        const struct spt_keymap *old = &config->keymaps.items[i];
        bool mapped = false;
        for (size_t j = 0; j < parsed.keymaps.len && !mapped; j++) {
            mapped = spt_key_sequence_eq(&parsed.keymaps.items[j].key_sequence, &old->key_sequence);
        }
        if (!mapped) *DECL_PUSH(parsed.keymaps, a) = *old;
    }
    for (size_t i = 0; i < config->actions.len; i++) {
        const struct spt_action_map *old = &config->actions.items[i];
        bool mapped = false;
        for (size_t j = 0; j < parsed.actions.len && !mapped; j++) {
            mapped = spt_key_sequence_eq(&parsed.actions.items[j].key_sequence, &old->key_sequence);
        }
        if (!mapped) *DECL_PUSH(parsed.actions, a) = *old;
    }
    spt_keymap_config_drop(config);
    *config = parsed;
    return status_ok;
}

// A path as Rust's Debug writes it: quoted, with \ and " escaped.
static void put_path_debug(struct buf *out, str path) {
    buf_put_byte(out, '"');
    for (size_t i = 0; i < path.len; i++) {
        if (path.ptr[i] == '\\' || path.ptr[i] == '"') buf_put_byte(out, '\\');
        buf_put_byte(out, path.ptr[i]);
    }
    buf_put_byte(out, '"');
}

// A config file's text, *missing set when there is none to read: it may not be there, and is warned of when it is and
// can't be opened.
STATUS static enum status read_optional(str folder, str name, str what, struct buf *text, struct buf *warning,
                                        bool *missing, struct allocator *a) {
    struct buf path;
    buf_init(&path, a);
    platform_path_join(&path, folder, name);
    struct error err;
    *missing = platform_file_read(buf_str(&path), text, &err) != status_ok;
    if (*missing && platform_file_exists(buf_str(&path))) {
        buf_format(warning, "Failed to open the %.*s config file (path=", (int)what.len, what.ptr);
        put_path_debug(warning, buf_str(&path));
        buf_format(warning, "): %s. Use the default configurations instead", err.text);
    }
    buf_drop(&path);
    return status_ok;
}

STATUS enum status spt_keymap_config_load(str folder, struct spt_keymap_config *config, struct buf *warning,
                                          struct allocator *a, struct error *err) {
    spt_keymap_config_default(config, a);
    struct buf text;
    buf_init(&text, a);
    bool missing;
    enum status result = read_optional(folder, STR("keymap.toml"), STR("keymap"), &text, warning, &missing, a);
    if (result == status_ok && !missing) result = spt_keymap_config_parse(buf_str(&text), config, err);
    buf_drop(&text);
    if (result != status_ok) spt_keymap_config_drop(config);
    return result;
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

// --- theme.toml --------------------------------------------------------------------------------------

STATUS static enum status palette_color_read(str s, struct spt_palette_color *out, struct error *why) {
    if (tui_color_parse(s, &out->color)) return status_ok;
    error_set(why, "invalid color %.*s: Failed to parse Colors", (int)s.len, s.ptr);
    return status_failed;
}

STATUS static enum status palette_color_read_toml(void *value, const toml_datum_t *d, struct allocator *a,
                                                  struct error *err) {
    (void)a;
    if (d->type != TOML_STRING) return toml_fail(err, d, "invalid type: expected a string");
    struct error why;
    if (palette_color_read((str){d->u.str.ptr, (size_t)d->u.str.len}, value, &why) == status_ok) return status_ok;
    return toml_fail(err, d, "%s", why.text);
}

STATUS static enum status palette_color_read_json(void *value, struct yyjson_val *json, struct allocator *a,
                                                  struct error *err) {
    (void)a;
    if (!yyjson_is_str(json)) {
        error_set(err, "invalid type: expected a string");
        return status_failed;
    }
    return palette_color_read((str){yyjson_get_str(json), yyjson_get_len(json)}, value, err);
}

static void palette_color_write_json(const void *value, struct decl_json_writer *w) {
    struct buf s;
    buf_init(&s, alloc_heap());
    tui_color_write(&s, ((const struct spt_palette_color *)value)->color);
    decl_json_string(w, buf_str(&s));
    buf_drop(&s);
}

static bool never_empty(const void *value) {
    (void)value;
    return false;
}

const struct decl_type spt_palette_color_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_palette_color),
    .align = alignof(struct spt_palette_color),
    .name = STR("struct Color"),
    .read_json = palette_color_read_json,
    .write_json = palette_color_write_json,
    .read_toml = palette_color_read_toml,
    .drop = no_drop,
    .is_empty = never_empty,
};

static const str style_color_names[] = {
    STR("Black"),       STR("Blue"),      STR("Cyan"),          STR("Green"),         STR("Magenta"),
    STR("Red"),         STR("White"),     STR("Yellow"),        STR("BrightBlack"),   STR("BrightWhite"),
    STR("BrightRed"),   STR("BrightMagenta"), STR("BrightGreen"), STR("BrightCyan"),  STR("BrightBlue"),
    STR("BrightYellow"),
};

// One of #rrggbb's pairs, as u8::from_str_radix(.., 16) reads it: two hex digits, or + and one.
static bool hex_pair(str s, size_t at, uint8_t *out) {
    unsigned value = 0;
    size_t i = s.ptr[at] == '+' ? 1 : 0;
    for (; i < 2; i++) {
        char c = s.ptr[at + i];
        unsigned digit;
        if (c >= '0' && c <= '9') {
            digit = (unsigned)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = (unsigned)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = (unsigned)(c - 'A' + 10);
        } else {
            return false;
        }
        value = (value * 16) + digit;
    }
    *out = (uint8_t)value;
    return true;
}

STATUS static enum status style_color_read(str s, struct spt_style_color *out, struct error *why) {
    for (size_t i = 0; i < sizeof style_color_names / sizeof style_color_names[0]; i++) {
        if (str_eq(s, style_color_names[i])) {
            *out = (struct spt_style_color){.kind = (enum spt_style_color_kind)i};
            return status_ok;
        }
    }
    if (s.len == 7 && s.ptr[0] == '#' && hex_pair(s, 1, &out->r) && hex_pair(s, 3, &out->g) &&
        hex_pair(s, 5, &out->b)) {
        out->kind = spt_color_rgb;
        return status_ok;
    }
    error_set(why, "invalid hex color: %.*s", (int)s.len, s.ptr);
    return status_failed;
}

STATUS static enum status style_color_read_toml(void *value, const toml_datum_t *d, struct allocator *a,
                                                struct error *err) {
    (void)a;
    if (d->type != TOML_STRING) return toml_fail(err, d, "invalid type: expected a string");
    struct error why;
    if (style_color_read((str){d->u.str.ptr, (size_t)d->u.str.len}, value, &why) == status_ok) return status_ok;
    return toml_fail(err, d, "%s", why.text);
}

STATUS static enum status style_color_read_json(void *value, struct yyjson_val *json, struct allocator *a,
                                                struct error *err) {
    (void)a;
    if (!yyjson_is_str(json)) {
        error_set(err, "invalid type: expected a string");
        return status_failed;
    }
    return style_color_read((str){yyjson_get_str(json), yyjson_get_len(json)}, value, err);
}

static void style_color_write_json(const void *value, struct decl_json_writer *w) {
    const struct spt_style_color *c = value;
    if (c->kind == spt_color_rgb) {
        char hex[8];
        (void)snprintf(hex, sizeof hex, "#%02x%02x%02x", c->r, c->g, c->b);
        decl_json_string(w, str_from(hex));
    } else {
        decl_json_string(w, style_color_names[c->kind]);
    }
}

const struct decl_type spt_style_color_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_style_color),
    .align = alignof(struct spt_style_color),
    .name = STR("enum StyleColor"),
    .read_json = style_color_read_json,
    .write_json = style_color_write_json,
    .read_toml = style_color_read_toml,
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

STATUS enum status spt_theme_config_parse(str text, struct spt_theme_config *config, struct error *err) {
    struct allocator *a = config->themes.a != nullptr ? config->themes.a : alloc_heap();
    struct spt_theme_config parsed;
    if (decl_toml_read(&spt_theme_config_decl, text, &parsed, a, err) != status_ok) return status_failed;
    for (size_t i = 0; i < parsed.themes.len; i++) {
        struct spt_theme *t = &parsed.themes.items[i];
        if (spt_theme_find(config, buf_str(&t->name)) != nullptr) continue;
        *DECL_PUSH(config->themes, a) = *t;
        *t = (struct spt_theme){0};
    }
    spt_theme_config_drop(&parsed);
    return status_ok;
}

STATUS enum status spt_theme_config_load(str folder, struct spt_theme_config *config, struct buf *warning,
                                         struct allocator *a, struct error *err) {
    spt_theme_config_default(config, a);
    struct buf text;
    buf_init(&text, a);
    bool missing;
    enum status result = read_optional(folder, STR("theme.toml"), STR("theme"), &text, warning, &missing, a);
    if (result == status_ok && !missing) result = spt_theme_config_parse(buf_str(&text), config, err);
    buf_drop(&text);
    if (result != status_ok) spt_theme_config_drop(config);
    return result;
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
    if (configs->app.session_file.some && configs->app.session_file.value.len > 0) {
        return platform_path_parent(buf_str(&configs->app.session_file.value));
    }
    return buf_str(&configs->cache_folder);
}

// --- The configs together ----------------------------------------------------------------------------

STATUS enum status spt_configs_load(struct spt_configs *configs, str config_folder, str cache_folder,
                                    struct platform_buf_list *warnings, struct allocator *a, struct error *err) {
    *configs = (struct spt_configs){0};
    if (spt_app_config_load(config_folder, &configs->app, a, err) != status_ok) return status_failed;
    struct buf warning;
    buf_init(&warning, a);
    if (spt_keymap_config_load(config_folder, &configs->keymap, &warning, a, err) != status_ok) {
        buf_drop(&warning);
        spt_app_config_drop(&configs->app);
        return status_failed;
    }
    if (warning.len > 0) platform_buf_list_push(warnings, buf_str(&warning));
    buf_clear(&warning);
    if (spt_theme_config_load(config_folder, &configs->theme, &warning, a, err) != status_ok) {
        buf_drop(&warning);
        spt_keymap_config_drop(&configs->keymap);
        spt_app_config_drop(&configs->app);
        return status_failed;
    }
    if (warning.len > 0) platform_buf_list_push(warnings, buf_str(&warning));
    buf_drop(&warning);
    buf_init(&configs->config_folder, a);
    buf_put(&configs->config_folder, config_folder);
    buf_init(&configs->cache_folder, a);
    buf_put(&configs->cache_folder, cache_folder);
    return status_ok;
}

void spt_configs_drop(struct spt_configs *configs) {
    spt_app_config_drop(&configs->app);
    spt_keymap_config_drop(&configs->keymap);
    spt_theme_config_drop(&configs->theme);
    buf_drop(&configs->config_folder);
    buf_drop(&configs->cache_folder);
    *configs = (struct spt_configs){0};
}

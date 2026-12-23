// What the screen shows (state/ui).
#include "ui_state.h"
#include "base/utf8.h"
#include "utils.h"

#include "yyjson.h"

#include <stdlib.h>
#include <string.h>

DECL_DESCRIBE(spt_list_state, SPT_LIST_STATE_FIELDS);
DECL_DESCRIBE(spt_table_state, SPT_TABLE_STATE_FIELDS);
DECL_DESCRIBE(spt_line_input, SPT_LINE_INPUT_FIELDS);
DECL_DESCRIBE_CHOICE(spt_library_focus, SPT_LIBRARY_FOCUSES);
DECL_DESCRIBE_CHOICE(spt_artist_focus, SPT_ARTIST_FOCUSES);
DECL_DESCRIBE_CHOICE(spt_search_focus, SPT_SEARCH_FOCUSES);
DECL_DESCRIBE(spt_library_page, SPT_LIBRARY_PAGE_FIELDS);
DECL_DESCRIBE(spt_search_page, SPT_SEARCH_PAGE_FIELDS);
DECL_DESCRIBE(spt_track_table_page, SPT_ONE_TABLE_FIELDS);
DECL_DESCRIBE(spt_episode_table_page, SPT_EPISODE_TABLE_FIELDS);
DECL_DESCRIBE(spt_artist_page, SPT_ARTIST_PAGE_FIELDS);
DECL_DESCRIBE(spt_context_page_state, SPT_CONTEXT_PAGE_STATE_FIELDS);
DECL_DESCRIBE(spt_category_list_page, SPT_CATEGORY_LIST_FIELDS);
DECL_DESCRIBE(spt_category_playlists_page, SPT_CATEGORY_PLAYLISTS_FIELDS);
DECL_DESCRIBE(spt_browse_page, SPT_BROWSE_PAGE_FIELDS);
DECL_DESCRIBE(spt_library_variant, SPT_LIBRARY_VARIANT_FIELDS);
DECL_DESCRIBE(spt_context_variant, SPT_CONTEXT_VARIANT_FIELDS);
DECL_DESCRIBE(spt_search_variant, SPT_SEARCH_VARIANT_FIELDS);
DECL_DESCRIBE(spt_lyrics_variant, SPT_LYRICS_VARIANT_FIELDS);
DECL_DESCRIBE(spt_browse_variant, SPT_BROWSE_VARIANT_FIELDS);
DECL_DESCRIBE(spt_scroll_variant, SPT_SCROLL_VARIANT_FIELDS);
DECL_DESCRIBE(spt_page, SPT_PAGE_FIELDS);
DECL_DESCRIBE_CHOICE(spt_artist_popup_action, SPT_ARTIST_POPUP_ACTIONS);
DECL_DESCRIBE_CHOICE(spt_playlist_create_field, SPT_PLAYLIST_CREATE_FIELDS_);
DECL_DESCRIBE(spt_playlist_browse, SPT_PLAYLIST_BROWSE_FIELDS);
DECL_DESCRIBE(spt_playlist_add_track, SPT_PLAYLIST_ADD_TRACK_FIELDS);
DECL_DESCRIBE(spt_playlist_add_episode, SPT_PLAYLIST_ADD_EPISODE_FIELDS);
DECL_DESCRIBE(spt_playlist_popup_action, SPT_PLAYLIST_POPUP_ACTION_FIELDS);
DECL_DESCRIBE(spt_playlist_popup, SPT_PLAYLIST_POPUP_FIELDS);
DECL_DESCRIBE(spt_artist_popup, SPT_ARTIST_POPUP_FIELDS);
DECL_DESCRIBE(spt_track_actions, SPT_TRACK_ACTIONS_FIELDS);
DECL_DESCRIBE(spt_artist_actions, SPT_ARTIST_ACTIONS_FIELDS);
DECL_DESCRIBE(spt_album_actions, SPT_ALBUM_ACTIONS_FIELDS);
DECL_DESCRIBE(spt_playlist_actions, SPT_PLAYLIST_ACTIONS_FIELDS);
DECL_DESCRIBE(spt_show_actions, SPT_SHOW_ACTIONS_FIELDS);
DECL_DESCRIBE(spt_episode_actions, SPT_EPISODE_ACTIONS_FIELDS);
DECL_DESCRIBE(spt_action_item, SPT_ACTION_ITEM_FIELDS);
DECL_DESCRIBE(spt_action_popup, SPT_ACTION_POPUP_FIELDS);
DECL_DESCRIBE(spt_delete_track, SPT_DELETE_TRACK_FIELDS);
DECL_DESCRIBE(spt_confirmable, SPT_CONFIRMABLE_FIELDS);
DECL_DESCRIBE(spt_search_popup, SPT_SEARCH_POPUP_FIELDS);
DECL_DESCRIBE(spt_playlist_create_popup, SPT_PLAYLIST_CREATE_POPUP_FIELDS);
DECL_DESCRIBE(spt_confirm_popup, SPT_CONFIRM_POPUP_FIELDS);
DECL_DESCRIBE(spt_palette_popup, SPT_PALETTE_POPUP_FIELDS);
DECL_DESCRIBE(spt_popup, SPT_POPUP_FIELDS);
DECL_DESCRIBE(spt_screen, SPT_SCREEN_FIELDS);

// --- JSON values within a custom type's hooks --------------------------------------------------------

// yyjson's memory hooks over an allocator (kb c-world-memory-model).
static void *ui_alc_malloc(void *ctx, size_t size) {
    return alloc_c_malloc(ctx, size, ALLOC_SITE);
}
static void *ui_alc_realloc(void *ctx, void *ptr, size_t old_size, size_t size) {
    (void)old_size;
    return alloc_c_realloc(ctx, ptr, size, ALLOC_SITE);
}
static void ui_alc_free(void *ctx, void *ptr) {
    alloc_c_free(ctx, ptr, ALLOC_SITE);
}

// A yyjson value's text, appended to out.
static void ui_json_text(yyjson_val *v, struct buf *out) {
    yyjson_alc alc = {.malloc = ui_alc_malloc, .realloc = ui_alc_realloc, .free = ui_alc_free, .ctx = alloc_heap()};
    size_t len = 0;
    char *text = yyjson_val_write_opts(v, 0, &alc, &len, nullptr);
    if (text == nullptr) fault("a JSON value couldn't be written");
    buf_put(out, (str){text, len});
    alc.free(alc.ctx, text);
}

// Reads a declared value from a yyjson value, through its text: decl reads only text.
STATUS static enum status ui_read_value(const struct decl_type *type, yyjson_val *v, void *value, struct allocator *a,
                                     struct error *err) {
    struct buf text;
    buf_init(&text, alloc_heap());
    ui_json_text(v, &text);
    enum status s = decl_json_read(type, buf_str(&text), value, a, err);
    buf_drop(&text);
    return s;
}

// --- Tuple variants ----------------------------------------------------------------------------------
//
// serde writes a tuple variant's body as an array. Each is declared as a record with keys "0",
// "1", ...: read by turning the array into that object, and written as the object's values.

STATUS static enum status tuple_read(const struct decl_type *record, void *value, yyjson_val *json,
                                     struct allocator *a, struct error *err) {
    if (!yyjson_is_arr(json)) {
        error_set(err, "invalid type: expected tuple variant");
        return status_failed;
    }
    struct buf text;
    buf_init(&text, alloc_heap());
    buf_put_byte(&text, '{');
    size_t i = 0, max = 0;
    yyjson_val *item = nullptr;
    yyjson_arr_foreach(json, i, max, item) {
        if (i > 0) buf_put_byte(&text, ',');
        buf_format(&text, "\"%zu\":", i);
        ui_json_text(item, &text);
    }
    buf_put_byte(&text, '}');
    enum status s = decl_json_read(record, buf_str(&text), value, a, err);
    buf_drop(&text);
    return s;
}

static void tuple_write(const struct decl_type *record, const void *value, struct decl_json_writer *w) {
    struct buf text;
    buf_init(&text, alloc_heap());
    decl_json_write(record, value, decl_json_compact, &text);
    yyjson_doc *doc = yyjson_read(text.ptr, text.len, 0);
    if (doc == nullptr) fault("a tuple's JSON didn't read back");
    decl_json_array_begin(w);
    size_t i = 0, max = 0;
    yyjson_val *k = nullptr, *v = nullptr;
    struct buf item;
    buf_init(&item, alloc_heap());
    yyjson_obj_foreach(yyjson_doc_get_root(doc), i, max, k, v) {
        buf_clear(&item);
        ui_json_text(v, &item);
        decl_json_raw(w, buf_str(&item));
    }
    decl_json_array_end(w);
    buf_drop(&item);
    yyjson_doc_free(doc);
    buf_drop(&text);
}

static bool ui_never_empty(const void *value) {
    (void)value;
    return false;
}

// Each tuple's read hook, written out so the checker sees each one's STATUS.
STATUS static enum status playlist_popup_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_playlist_popup_decl, v, j, a, err);
}
STATUS static enum status artist_popup_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_artist_popup_decl, v, j, a, err);
}
STATUS static enum status action_popup_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_action_popup_decl, v, j, a, err);
}
STATUS static enum status track_actions_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_track_actions_decl, v, j, a, err);
}
STATUS static enum status artist_actions_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_artist_actions_decl, v, j, a, err);
}
STATUS static enum status album_actions_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_album_actions_decl, v, j, a, err);
}
STATUS static enum status playlist_actions_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_playlist_actions_decl, v, j, a, err);
}
STATUS static enum status show_actions_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_show_actions_decl, v, j, a, err);
}
STATUS static enum status episode_actions_read(void *v, yyjson_val *j, struct allocator *a, struct error *err) {
    return tuple_read(&spt_episode_actions_decl, v, j, a, err);
}

// The rest of each tuple's hooks, and its custom type.
#define SPT_TUPLE_(t)                                                                                                  \
    static void t##_write(const void *v, struct decl_json_writer *w) {                                                 \
        tuple_write(&spt_##t##_decl, v, w);                                                                            \
    }                                                                                                                  \
    static void t##_drop(void *v) {                                                                                    \
        decl_drop(&spt_##t##_decl, v);                                                                                 \
    }                                                                                                                  \
    const struct decl_type spt_##t##_tuple_decl = {                                                                    \
        .kind = decl_kind_custom,                                                                                      \
        .size = sizeof(struct spt_##t##_tuple),                                                                        \
        .align = alignof(struct spt_##t##_tuple),                                                                      \
        .name = STR("tuple variant"),                                                                                  \
        .read_json = t##_read,                                                                                         \
        .write_json = t##_write,                                                                                       \
        .drop = t##_drop,                                                                                              \
        .is_empty = ui_never_empty,                                                                                    \
    };
SPT_TUPLE_(playlist_popup)
SPT_TUPLE_(artist_popup)
SPT_TUPLE_(action_popup)
SPT_TUPLE_(track_actions)
SPT_TUPLE_(artist_actions)
SPT_TUPLE_(album_actions)
SPT_TUPLE_(playlist_actions)
SPT_TUPLE_(show_actions)
SPT_TUPLE_(episode_actions)
#undef SPT_TUPLE_

// --- The context page's type -------------------------------------------------------------------------

STATUS static enum status page_type_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    struct spt_context_page_type *t = value;
    *t = (struct spt_context_page_type){0};
    if (yyjson_is_str(json)) {
        if (yyjson_equals_str(json, "CurrentPlaying")) return status_ok;
        error_set(err, "unknown variant `%s`, expected `CurrentPlaying` or `Browsing`", yyjson_get_str(json));
        return status_failed;
    }
    yyjson_val *id = yyjson_is_obj(json) && yyjson_obj_size(json) == 1 ? yyjson_obj_get(json, "Browsing") : nullptr;
    if (id == nullptr) {
        error_set(err, "invalid type: expected enum ContextPageType");
        return status_failed;
    }
    t->browsing = true;
    return ui_read_value(&spt_context_id_decl, id, &t->id, a, err);
}

static void page_type_write(const void *value, struct decl_json_writer *w) {
    const struct spt_context_page_type *t = value;
    if (!t->browsing) {
        decl_json_string(w, STR("CurrentPlaying"));
        return;
    }
    decl_json_object_begin(w);
    decl_json_key(w, STR("Browsing"));
    decl_json_value(w, &spt_context_id_decl, &t->id);
    decl_json_object_end(w);
}

static void page_type_drop(void *value) {
    struct spt_context_page_type *t = value;
    decl_drop(&spt_context_id_decl, &t->id);
    t->browsing = false;
}

const struct decl_type spt_context_page_type_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_context_page_type),
    .align = alignof(struct spt_context_page_type),
    .name = STR("enum ContextPageType"),
    .read_json = page_type_read,
    .write_json = page_type_write,
    .drop = page_type_drop,
    .is_empty = ui_never_empty,
};

void spt_context_page_title(const struct spt_context_page_type *t, struct buf *out) {
    if (!t->browsing) {
        buf_put(out, STR("Current Playing"));
        return;
    }
    switch (spt_context_id_kind(&t->id)) {
    case spt_context_playlist:
        buf_put(out, STR("Playlist"));
        return;
    case spt_context_album:
        buf_put(out, STR("Album"));
        return;
    case spt_context_artist:
        buf_put(out, STR("Artist"));
        return;
    case spt_context_tracks: {
        // the radio's name is already on the description line below the title
        bool radio = str_starts_with(buf_str(&t->id.tracks.value.uri), STR("radio:"));
        buf_put(out, radio ? STR("Radio") : buf_str(&t->id.tracks.value.kind));
        return;
    }
    case spt_context_show:
        buf_put(out, STR("Show"));
        return;
    }
}

// --- The text field ----------------------------------------------------------------------------------

enum spt_input_effect spt_line_input_key(struct spt_line_input *in, enum spt_input_key key, str ch,
                                         struct allocator *a) {
    switch (key) {
    case spt_input_char: {
        (void)DECL_PUSH(in->line, a);
        memmove(&in->line.items[in->cursor + 1], &in->line.items[in->cursor],
                (in->line.len - 1 - in->cursor) * sizeof in->line.items[0]);
        buf_init(&in->line.items[in->cursor], a);
        buf_put(&in->line.items[in->cursor], ch);
        in->cursor++;
        return spt_input_text_changed;
    }
    case spt_input_backspace:
        if (in->line.len == 0 || in->cursor == 0) return spt_input_ack;
        in->cursor--;
        buf_drop(&in->line.items[in->cursor]);
        memmove(&in->line.items[in->cursor], &in->line.items[in->cursor + 1],
                (in->line.len - 1 - in->cursor) * sizeof in->line.items[0]);
        in->line.len--;
        return spt_input_text_changed;
    case spt_input_left:
        if (in->cursor == 0) return spt_input_ack;
        in->cursor--;
        return spt_input_cursor_moved;
    case spt_input_right:
        if (in->cursor == in->line.len) return spt_input_ack;
        in->cursor++;
        return spt_input_cursor_moved;
    }
    return spt_input_none;
}

void spt_line_input_text(const struct spt_line_input *in, struct buf *out) {
    for (size_t i = 0; i < in->line.len; i++) buf_put(out, buf_str(&in->line.items[i]));
}

void spt_line_input_set(struct spt_line_input *in, str text, struct allocator *a) {
    decl_drop(&spt_line_input_decl, in);
    *in = (struct spt_line_input){0};
    for (size_t i = 0; i < text.len;) {
        // one character (a bad byte alone)
        size_t n = 0;
        (void)utf8_decode(text, i, &n);
        struct buf *c = DECL_PUSH(in->line, a);
        buf_init(c, a);
        buf_put(c, str_slice(text, i, n));
        i += n;
    }
    in->cursor = in->line.len;
}

// --- Pages -------------------------------------------------------------------------------------------

enum spt_page_type spt_page_type(const struct spt_page *p) {
    if (p->context.some) return spt_page_context;
    if (p->search.some) return spt_page_search;
    if (p->browse.some) return spt_page_browse;
    if (p->lyrics.some) return spt_page_lyrics;
    if (p->queue.some) return spt_page_queue;
    if (p->command_help.some) return spt_page_command_help;
    if (p->logs.some) return spt_page_logs;
    return spt_page_library;
}

void spt_page_new_library(struct spt_page *out) {
    *out = (struct spt_page){.library.some = true};
}

void spt_page_new_search(struct spt_page *out) {
    *out = (struct spt_page){.search.some = true};
}

void spt_page_new_context(struct spt_page *out, bool browsing, const struct spt_context_id *id,
                          struct allocator *a) {
    *out = (struct spt_page){.context.some = true};
    out->context.value.context_page_type.browsing = browsing;
    if (browsing) spt_context_id_copy(&out->context.value.context_page_type.id, id, a);
}

void spt_page_new_scroll(struct spt_page *out, enum spt_page_type type) {
    *out = (struct spt_page){0};
    switch (type) {
    case spt_page_queue:
        out->queue.some = true;
        return;
    case spt_page_command_help:
        out->command_help.some = true;
        return;
    case spt_page_logs:
        out->logs.some = true;
        return;
    case spt_page_library:
    case spt_page_context:
    case spt_page_search:
    case spt_page_browse:
    case spt_page_lyrics:
        fault("spt_page_new_scroll: page %d has no scroll offset", (int)type);
    }
}

void spt_context_page_state_new(struct spt_context_page_state *out, enum spt_context_kind kind) {
    *out = (struct spt_context_page_state){0};
    switch (kind) {
    case spt_context_playlist:
        out->playlist.some = true;
        return;
    case spt_context_album:
        out->album.some = true;
        return;
    case spt_context_artist:
        out->artist.some = true;
        return;
    case spt_context_tracks:
        out->tracks.some = true;
        return;
    case spt_context_show:
        out->show.some = true;
        return;
    }
}

static struct spt_window list_window(struct spt_list_state *l) {
    return (struct spt_window){.list = l};
}

static struct spt_window table_window(struct spt_table_state *t) {
    return (struct spt_window){.table = t};
}

static struct spt_window context_window(struct spt_context_page_state *s) {
    if (s->playlist.some) return table_window(&s->playlist.value.track_table);
    if (s->album.some) return table_window(&s->album.value.track_table);
    if (s->tracks.some) return table_window(&s->tracks.value.track_table);
    if (s->show.some) return table_window(&s->show.value.episode_table);
    if (s->artist.some) {
        struct spt_artist_page *p = &s->artist.value;
        switch (p->focus) {
        case spt_artist_focus_top_tracks:
            return table_window(&p->top_track_table);
        case spt_artist_focus_albums:
            return table_window(&p->album_table);
        case spt_artist_focus_related_artists:
            return list_window(&p->related_artist_list);
        case spt_artist_focus_liked_songs:
            return table_window(&p->liked_track_table);
        }
    }
    return (struct spt_window){0};
}

static struct spt_window search_window(struct spt_search_page *s) {
    switch (s->focus) {
    case spt_search_focus_input:
        return (struct spt_window){0};
    case spt_search_focus_tracks:
        return list_window(&s->track_list);
    case spt_search_focus_albums:
        return list_window(&s->album_list);
    case spt_search_focus_artists:
        return list_window(&s->artist_list);
    case spt_search_focus_playlists:
        return list_window(&s->playlist_list);
    case spt_search_focus_shows:
        return list_window(&s->show_list);
    case spt_search_focus_episodes:
        return list_window(&s->episode_list);
    }
    return (struct spt_window){0};
}

struct spt_window spt_page_focus_window(struct spt_page *p) {
    switch (spt_page_type(p)) {
    case spt_page_library: {
        struct spt_library_page *l = &p->library.value.state;
        switch (l->focus) {
        case spt_library_focus_playlists:
            return list_window(&l->playlist_list);
        case spt_library_focus_saved_albums:
            return list_window(&l->saved_album_list);
        case spt_library_focus_followed_artists:
            return list_window(&l->followed_artist_list);
        }
        return (struct spt_window){0};
    }
    case spt_page_search:
        return search_window(&p->search.value.state);
    case spt_page_context:
        if (!p->context.value.state.some) return (struct spt_window){0};
        return context_window(&p->context.value.state.value);
    case spt_page_browse: {
        struct spt_browse_page *b = &p->browse.value.state;
        if (b->category_list.some) return list_window(&b->category_list.value.state);
        if (b->category_playlist_list.some) return list_window(&b->category_playlist_list.value.state);
        return (struct spt_window){0};
    }
    case spt_page_lyrics:
        return (struct spt_window){0};
    case spt_page_queue:
        return (struct spt_window){.scroll = &p->queue.value.scroll_offset};
    case spt_page_command_help:
        return (struct spt_window){.scroll = &p->command_help.value.scroll_offset};
    case spt_page_logs:
        return (struct spt_window){.scroll = &p->logs.value.scroll_offset};
    }
    return (struct spt_window){0};
}

static void window_select(struct spt_window w, size_t id) {
    if (w.list != nullptr) {
        // ListState::select: a selection keeps the offset
        w.list->selected.some = true;
        w.list->selected.value = id;
    } else if (w.table != nullptr) {
        w.table->selected.some = true;
        w.table->selected.value = id;
    } else if (w.scroll != nullptr) {
        *w.scroll = id;
    }
}

void spt_page_select(struct spt_page *p, size_t id) {
    window_select(spt_page_focus_window(p), id);
}

bool spt_page_selected(struct spt_page *p, size_t *id) {
    struct spt_window w = spt_page_focus_window(p);
    if (w.list != nullptr) {
        *id = w.list->selected.value;
        return w.list->selected.some;
    }
    if (w.table != nullptr) {
        *id = w.table->selected.value;
        return w.table->selected.some;
    }
    if (w.scroll != nullptr) {
        *id = *w.scroll;
        return true;
    }
    return false;
}

// The focus orders (impl_focusable!).
static const enum spt_library_focus library_next[] = {
    [spt_library_focus_playlists] = spt_library_focus_saved_albums,
    [spt_library_focus_saved_albums] = spt_library_focus_followed_artists,
    [spt_library_focus_followed_artists] = spt_library_focus_playlists,
};
static const enum spt_artist_focus artist_next[] = {
    [spt_artist_focus_top_tracks] = spt_artist_focus_liked_songs,
    [spt_artist_focus_liked_songs] = spt_artist_focus_albums,
    [spt_artist_focus_albums] = spt_artist_focus_related_artists,
    [spt_artist_focus_related_artists] = spt_artist_focus_top_tracks,
};
static const enum spt_search_focus search_next[] = {
    [spt_search_focus_input] = spt_search_focus_tracks,     [spt_search_focus_tracks] = spt_search_focus_albums,
    [spt_search_focus_albums] = spt_search_focus_artists,   [spt_search_focus_artists] = spt_search_focus_playlists,
    [spt_search_focus_playlists] = spt_search_focus_shows,  [spt_search_focus_shows] = spt_search_focus_episodes,
    [spt_search_focus_episodes] = spt_search_focus_input,
};

// The focus before one: the one whose next it is.
#define PREVIOUS_(table, focus)                                                                                        \
    do {                                                                                                               \
        for (size_t i_ = 0; i_ < sizeof(table) / sizeof((table)[0]); i_++) {                                           \
            if ((table)[i_] == (focus)) {                                                                              \
                (focus) = (typeof(focus))i_;                                                                           \
                break;                                                                                                 \
            }                                                                                                          \
        }                                                                                                              \
    } while (false)

static void focus_move(struct spt_page *p, bool next) {
    switch (spt_page_type(p)) {
    case spt_page_search: {
        enum spt_search_focus *f = &p->search.value.state.focus;
        if (next) {
            *f = search_next[*f];
        } else {
            PREVIOUS_(search_next, *f);
        }
        break;
    }
    case spt_page_library: {
        enum spt_library_focus *f = &p->library.value.state.focus;
        if (next) {
            *f = library_next[*f];
        } else {
            PREVIOUS_(library_next, *f);
        }
        break;
    }
    case spt_page_context:
        if (p->context.value.state.some && p->context.value.state.value.artist.some) {
            enum spt_artist_focus *f = &p->context.value.state.value.artist.value.focus;
            if (next) {
                *f = artist_next[*f];
            } else {
                PREVIOUS_(artist_next, *f);
            }
        }
        break;
    case spt_page_browse:
    case spt_page_lyrics:
    case spt_page_queue:
    case spt_page_command_help:
    case spt_page_logs:
        break;
    }
    // the newly focused window starts at its first item
    spt_page_select(p, 0);
}

void spt_page_focus_next(struct spt_page *p) {
    focus_move(p, true);
}

void spt_page_focus_previous(struct spt_page *p) {
    focus_move(p, false);
}

bool spt_page_eq(const struct spt_page *x, const struct spt_page *y) {
    struct buf a, b;
    buf_init(&a, alloc_heap());
    buf_init(&b, alloc_heap());
    decl_json_write(&spt_page_decl, x, decl_json_compact, &a);
    decl_json_write(&spt_page_decl, y, decl_json_compact, &b);
    bool same = str_eq(buf_str(&a), buf_str(&b));
    buf_drop(&a);
    buf_drop(&b);
    return same;
}

// --- Popups ------------------------------------------------------------------------------------------

size_t spt_playlist_popup_folder(const struct spt_playlist_popup_action *a) {
    if (a->add_track.some) return a->add_track.value.folder_id;
    if (a->add_episode.some) return a->add_episode.value.folder_id;
    return a->browse.value.folder_id;
}

str spt_playlist_popup_query(const struct spt_playlist_popup_action *a) {
    if (a->add_track.some) return buf_str(&a->add_track.value.search_query);
    if (a->add_episode.some) return buf_str(&a->add_episode.value.search_query);
    return buf_str(&a->browse.value.search_query);
}

size_t spt_playlist_popup_items(const struct spt_user_data *data, const struct spt_playlist_popup_action *action,
                                const struct spt_playlist_folder_item ***out, struct allocator *a) {
    size_t folder = spt_playlist_popup_folder(action);
    struct buf lower, text;
    buf_init(&lower, a);
    buf_init(&text, a);
    spt_lowercase(&lower, spt_playlist_popup_query(action));
    const struct spt_playlist_folder_item **items =
        data->playlists.len > 0 ? ALLOC(a, const struct spt_playlist_folder_item *, data->playlists.len) : nullptr;
    size_t count = 0;
    for (size_t i = 0; i < data->playlists.len; i++) {
        const struct spt_playlist_folder_item *item = &data->playlists.items[i];
        if (!spt_playlist_item_in_folder(item, folder)) continue;
        if (!action->browse.some && !spt_playlist_item_modifiable(data, item)) continue;
        buf_clear(&text);
        spt_playlist_folder_item_display(&text, item);
        if (spt_query_matches(buf_str(&lower), buf_str(&text))) items[count++] = item;
    }
    *out = items;
    return count;
}

str spt_action_item_name(const struct spt_action_item *item) {
    if (item->track.some) return buf_str(&item->track.value.t.item.name);
    if (item->artist.some) return buf_str(&item->artist.value.t.item.name);
    if (item->album.some) return buf_str(&item->album.value.t.item.name);
    if (item->playlist.some) return buf_str(&item->playlist.value.t.item.name);
    if (item->show.some) return buf_str(&item->show.value.t.item.name);
    return buf_str(&item->episode.value.t.item.name);
}

const enum spt_action *spt_action_item_actions(const struct spt_action_item *item, size_t *count) {
#define ACTIONS_(f)                                                                                                    \
    if (item->f.some) {                                                                                                \
        *count = item->f.value.t.actions.len;                                                                          \
        return item->f.value.t.actions.items;                                                                          \
    }
    ACTIONS_(track)
    ACTIONS_(artist)
    ACTIONS_(album)
    ACTIONS_(playlist)
    ACTIONS_(show)
    ACTIONS_(episode)
#undef ACTIONS_
    *count = 0;
    return nullptr;
}

bool spt_popup_is_set(const struct spt_popup *p) {
    return p->search.some || p->user_playlist_list.some || p->user_followed_artist_list.some ||
           p->user_saved_album_list.some || p->pc_list.some || p->artist_list.some || p->action_list.some ||
           p->playlist_create.some || p->confirm_action.some || p->command_palette.some;
}

struct spt_list_state *spt_popup_list(struct spt_popup *p) {
    if (p->user_playlist_list.some) return &p->user_playlist_list.value.t.list;
    if (p->user_followed_artist_list.some) return &p->user_followed_artist_list.value;
    if (p->user_saved_album_list.some) return &p->user_saved_album_list.value;
    if (p->pc_list.some) return &p->pc_list.value;
    if (p->artist_list.some) return &p->artist_list.value.t.list;
    if (p->action_list.some) return &p->action_list.value.t.list;
    return nullptr;
}

// --- The UI state ------------------------------------------------------------------------------------

enum spt_orientation spt_orientation_from_size(uint16_t columns, uint16_t rows) {
    double ratio = (double)columns / (double)rows;
    return ratio > 2.3 ? spt_orientation_horizontal : spt_orientation_vertical;
}

void spt_ui_state_init(struct spt_ui_state *ui, struct allocator *a) {
    *ui = (struct spt_ui_state){.a = a, .is_running = true, .mouse_capture = true};
    ui->orientation = spt_orientation_horizontal;
    spt_page_new_library(DECL_PUSH(ui->screen.history, a));
    platform_buf_list_init(&ui->local_items, a);
    platform_buf_list_init(&ui->info_labels, a);
    platform_buf_list_init(&ui->info_values, a);
    buf_init(&ui->local_frame, a);
    buf_init(&ui->local_said, a);
}

void spt_ui_state_drop(struct spt_ui_state *ui) {
    decl_drop(&spt_screen_decl, &ui->screen);
    platform_buf_list_drop(&ui->local_items);
    platform_buf_list_drop(&ui->info_labels);
    platform_buf_list_drop(&ui->info_values);
    buf_drop(&ui->local_frame);
    buf_drop(&ui->local_said);
    *ui = (struct spt_ui_state){0};
}

struct spt_page *spt_ui_current_page(struct spt_ui_state *ui) {
    if (ui->screen.history.len == 0) fault("the page history is empty");
    return &ui->screen.history.items[ui->screen.history.len - 1];
}

void spt_ui_close_popup(struct spt_ui_state *ui) {
    if (ui->screen.popup.some) decl_drop(&spt_popup_decl, &ui->screen.popup.value);
    ui->screen.popup = (typeof(ui->screen.popup)){0};
    ui->local_popup = spt_popup_shared;
    ui->local_list = (struct spt_list_state){0};
}

void spt_ui_new_page(struct spt_ui_state *ui, struct spt_page *page) {
    spt_ui_close_popup(ui);
    if (ui->screen.history.len > 0 && spt_page_eq(page, spt_ui_current_page(ui))) {
        decl_drop(&spt_page_decl, page);
        return;
    }
    *DECL_PUSH(ui->screen.history, ui->a) = *page;
    *page = (struct spt_page){0};
}

void spt_ui_new_search_popup(struct spt_ui_state *ui) {
    spt_page_select(spt_ui_current_page(ui), 0);
    spt_ui_close_popup(ui);
    ui->screen.popup.some = true;
    ui->screen.popup.value.search.some = true;
}

bool spt_ui_has_focused_popup(const struct spt_ui_state *ui) {
    if (ui->local_popup != spt_popup_shared) return true;
    return ui->screen.popup.some && !ui->screen.popup.value.search.some;
}

bool spt_ui_takes_mouse(const struct spt_ui_state *ui) {
    return ui->mouse_capture && ui->local_popup != spt_popup_info;
}

str spt_ui_search_query(const struct spt_ui_state *ui) {
    if (ui->screen.popup.some && ui->screen.popup.value.search.some) {
        return buf_str(&ui->screen.popup.value.search.value.query);
    }
    return STR("");
}

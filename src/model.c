// The app's model of Spotify (state/model.rs).
#include "model.h"

#include "yyjson.h"

#include <string.h>

DECL_DESCRIBE(spt_duration, SPT_DURATION_FIELDS);
DECL_DESCRIBE_CHOICE(spt_album_type, SPT_ALBUM_TYPES);
DECL_DESCRIBE(spt_artist, SPT_ARTIST_FIELDS);
DECL_DESCRIBE(spt_album, SPT_ALBUM_FIELDS);
DECL_DESCRIBE(spt_track, SPT_TRACK_FIELDS);
DECL_DESCRIBE(spt_playlist, SPT_PLAYLIST_FIELDS);
DECL_DESCRIBE(spt_show, SPT_SHOW_FIELDS);
DECL_DESCRIBE(spt_episode, SPT_EPISODE_FIELDS);
DECL_DESCRIBE(spt_playlist_folder, SPT_PLAYLIST_FOLDER_FIELDS);
DECL_DESCRIBE(spt_playlist_folder_item, SPT_PLAYLIST_FOLDER_ITEM_FIELDS);
DECL_DESCRIBE(spt_playlist_folder_node, SPT_PLAYLIST_FOLDER_NODE_FIELDS);
DECL_DESCRIBE(spt_category, SPT_CATEGORY_FIELDS);
DECL_DESCRIBE(spt_tracks_id, SPT_TRACKS_ID_FIELDS);
DECL_DESCRIBE(spt_search_results, SPT_SEARCH_RESULTS_FIELDS);
DECL_DESCRIBE_CHOICE(spt_context_kind, SPT_CONTEXT_KINDS);
DECL_DESCRIBE(spt_context_id, SPT_CONTEXT_ID_FIELDS);
DECL_DESCRIBE(spt_context, SPT_CONTEXT_FIELDS);
DECL_DESCRIBE_CHOICE(spt_item_kind, SPT_ITEM_KINDS);
DECL_DESCRIBE(spt_item_id, SPT_ITEM_ID_FIELDS);
DECL_DESCRIBE_CHOICE(spt_track_order, SPT_TRACK_ORDERS);

static void buf_set(struct buf *b, str s, struct allocator *a) {
    buf_init(b, a);
    buf_put(b, s);
}

// --- Ids ---------------------------------------------------------------------------------------------

#define SPT_ID_WORD_(name, word) STR(word),
static const str id_words[] = {SPT_ID_TYPES(SPT_ID_WORD_)};
#undef SPT_ID_WORD_

// rspotify's Type, every word a URI's type may be: the id types and two more.
static bool known_type(str word) {
    for (size_t i = 0; i < sizeof id_words / sizeof id_words[0]; i++) {
        if (str_eq(id_words[i], word)) return true;
    }
    return str_eq(word, STR("collection")) || str_eq(word, STR("collectionyourepisodes"));
}

str spt_id_type_word(enum spt_id_type type) {
    return id_words[type];
}

void spt_id_uri(struct buf *out, enum spt_id_type type, str id) {
    buf_put(out, STR("spotify:"));
    buf_put(out, id_words[type]);
    buf_put_byte(out, ':');
    buf_put(out, id);
}

bool spt_id_is_valid(enum spt_id_type type, str id) {
    if (type == spt_id_user) return true;
    for (size_t i = 0; i < id.len; i++) {
        char c = id.ptr[i];
        bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!alnum) return false;
    }
    return true;
}

// rspotify's IdError, by its name, which is how serde's error shows it.
enum id_error : uint8_t { id_ok, id_invalid_prefix, id_invalid_format, id_invalid_type, id_invalid_id };

static enum id_error uri_split(str uri, str *type_word, str *id) {
    if (!str_starts_with(uri, STR("spotify")) || uri.len < 8) return id_invalid_prefix;
    char sep = uri.ptr[7];
    if (sep != ':' && sep != '/') return id_invalid_prefix;
    str rest = str_slice(uri, 8, uri.len);
    size_t mid = rest.len;
    while (mid > 0 && rest.ptr[mid - 1] != sep) mid--;
    if (mid == 0) return id_invalid_format;
    *type_word = str_slice(rest, 0, mid - 1);
    *id = str_slice(rest, mid, rest.len);
    return known_type(*type_word) ? id_ok : id_invalid_type;
}

bool spt_uri_split(str uri, str *type_word, str *id) {
    return uri_split(uri, type_word, id) == id_ok;
}

static enum id_error id_parse(enum spt_id_type type, str text, str *id) {
    str word = {0};
    enum id_error e = uri_split(text, &word, id);
    if (e == id_invalid_prefix) {
        *id = text;
    } else if (e != id_ok) {
        return e;
    } else if (!str_eq(word, id_words[type])) {
        return id_invalid_type;
    }
    return spt_id_is_valid(type, *id) ? id_ok : id_invalid_id;
}

bool spt_id_parse(enum spt_id_type type, str text, str *id) {
    return id_parse(type, text, id) == id_ok;
}

static const char *id_error_name(enum id_error e) {
    static const char *const names[] = {"", "InvalidPrefix", "InvalidFormat", "InvalidType", "InvalidId"};
    return names[e];
}

STATUS static enum status id_read(enum spt_id_type type, struct buf *out, yyjson_val *json, struct allocator *a,
                                  struct error *err) {
    // a sequence's first item is read as the id (rspotify's visit_seq)
    yyjson_val *v = yyjson_is_arr(json) ? yyjson_arr_get_first(json) : json;
    if (!yyjson_is_str(v)) {
        error_set(err, "invalid type: expected ID or URI for struct %c%sId", id_words[type].ptr[0] - 'a' + 'A',
                  &id_words[type].ptr[1]);
        return status_failed;
    }
    str id = {0};
    enum id_error e = id_parse(type, (str){yyjson_get_str(v), yyjson_get_len(v)}, &id);
    if (e != id_ok) {
        error_set(err, "%s", id_error_name(e));
        return status_failed;
    }
    buf_set(out, id, a);
    return status_ok;
}

static void id_write(const void *value, struct decl_json_writer *w) {
    decl_json_string(w, buf_str(value));
}

static void id_drop(void *value) {
    buf_drop(value);
}

static bool id_is_empty(const void *value) {
    return ((const struct buf *)value)->len == 0;
}

// Each id type's read hook, written out so the checker sees each one's STATUS.
STATUS static enum status track_id_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    return id_read(spt_id_track, value, json, a, err);
}
STATUS static enum status album_id_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    return id_read(spt_id_album, value, json, a, err);
}
STATUS static enum status artist_id_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    return id_read(spt_id_artist, value, json, a, err);
}
STATUS static enum status playlist_id_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    return id_read(spt_id_playlist, value, json, a, err);
}
STATUS static enum status show_id_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    return id_read(spt_id_show, value, json, a, err);
}
STATUS static enum status episode_id_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    return id_read(spt_id_episode, value, json, a, err);
}
STATUS static enum status user_id_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    return id_read(spt_id_user, value, json, a, err);
}

#define SPT_ID_DECL_(t, word)                                                                                          \
    const struct decl_type spt_##t##_id_decl = {                                                                       \
        .kind = decl_kind_custom,                                                                                      \
        .size = sizeof(struct spt_##t##_id),                                                                           \
        .align = alignof(struct spt_##t##_id),                                                                         \
        .name = STR("ID or URI"),                                                                                      \
        .read_json = t##_id_read,                                                                                      \
        .write_json = id_write,                                                                                        \
        .drop = id_drop,                                                                                               \
        .is_empty = id_is_empty,                                                                                       \
    };
SPT_ID_TYPES(SPT_ID_DECL_)
#undef SPT_ID_DECL_

// --- The owner: a tuple ------------------------------------------------------------------------------

STATUS static enum status owner_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    struct spt_owner *o = value;
    *o = (struct spt_owner){0};
    if (!yyjson_is_arr(json) || yyjson_arr_size(json) != 2) {
        error_set(err, "invalid type: expected a tuple of size 2");
        return status_failed;
    }
    yyjson_val *name = yyjson_arr_get(json, 0);
    if (!yyjson_is_str(name)) {
        error_set(err, "invalid type: expected a string");
        return status_failed;
    }
    if (id_read(spt_id_user, &o->id.id, yyjson_arr_get(json, 1), a, err) != status_ok) return status_failed;
    buf_set(&o->name, (str){yyjson_get_str(name), yyjson_get_len(name)}, a);
    return status_ok;
}

static void owner_write(const void *value, struct decl_json_writer *w) {
    const struct spt_owner *o = value;
    decl_json_array_begin(w);
    decl_json_string(w, buf_str(&o->name));
    decl_json_string(w, buf_str(&o->id.id));
    decl_json_array_end(w);
}

static void owner_drop(void *value) {
    struct spt_owner *o = value;
    buf_drop(&o->name);
    buf_drop(&o->id.id);
}

static bool owner_is_empty(const void *value) {
    (void)value;
    return false;
}

const struct decl_type spt_owner_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_owner),
    .align = alignof(struct spt_owner),
    .name = STR("a tuple of size 2"),
    .read_json = owner_read,
    .write_json = owner_write,
    .drop = owner_drop,
    .is_empty = owner_is_empty,
};

// --- Durations ---------------------------------------------------------------------------------------

struct spt_duration spt_duration_from_ms(int64_t ms) {
    if (ms < 0) ms = 0;
    return (struct spt_duration){.secs = (uint64_t)ms / 1000, .nanos = (uint32_t)((uint64_t)ms % 1000) * 1000000U};
}

int64_t spt_duration_ms(struct spt_duration d) {
    return (int64_t)d.secs * 1000 + d.nanos / 1000000U;
}

// --- Context ids -------------------------------------------------------------------------------------

enum spt_context_kind spt_context_id_kind(const struct spt_context_id *id) {
    if (id->album.some) return spt_context_album;
    if (id->artist.some) return spt_context_artist;
    if (id->tracks.some) return spt_context_tracks;
    if (id->show.some) return spt_context_show;
    return spt_context_playlist;
}

str spt_context_id_id(const struct spt_context_id *id) {
    switch (spt_context_id_kind(id)) {
    case spt_context_playlist:
        return buf_str(&id->playlist.value.id);
    case spt_context_album:
        return buf_str(&id->album.value.id);
    case spt_context_artist:
        return buf_str(&id->artist.value.id);
    case spt_context_tracks:
        return buf_str(&id->tracks.value.uri);
    case spt_context_show:
        return buf_str(&id->show.value.id);
    }
    return (str){0};
}

void spt_context_id_set(struct spt_context_id *out, enum spt_context_kind kind, str id, struct allocator *a) {
    *out = (struct spt_context_id){0};
    switch (kind) {
    case spt_context_playlist:
        out->playlist.some = true;
        buf_set(&out->playlist.value.id, id, a);
        return;
    case spt_context_album:
        out->album.some = true;
        buf_set(&out->album.value.id, id, a);
        return;
    case spt_context_artist:
        out->artist.some = true;
        buf_set(&out->artist.value.id, id, a);
        return;
    case spt_context_tracks:
        fault("a tracks id is made with its uri and kind");
    case spt_context_show:
        out->show.some = true;
        buf_set(&out->show.value.id, id, a);
        return;
    }
}

void spt_context_id_uri(struct buf *out, const struct spt_context_id *id) {
    static const enum spt_id_type types[] = {
        [spt_context_playlist] = spt_id_playlist,
        [spt_context_album] = spt_id_album,
        [spt_context_artist] = spt_id_artist,
        [spt_context_show] = spt_id_show,
    };
    enum spt_context_kind kind = spt_context_id_kind(id);
    if (kind == spt_context_tracks) {
        buf_put(out, buf_str(&id->tracks.value.uri));
    } else {
        spt_id_uri(out, types[kind], spt_context_id_id(id));
    }
}

bool spt_context_id_eq(const struct spt_context_id *a, const struct spt_context_id *b) {
    enum spt_context_kind kind = spt_context_id_kind(a);
    if (kind != spt_context_id_kind(b)) return false;
    if (kind == spt_context_tracks) {
        return str_eq(buf_str(&a->tracks.value.uri), buf_str(&b->tracks.value.uri)) &&
               str_eq(buf_str(&a->tracks.value.kind), buf_str(&b->tracks.value.kind));
    }
    return str_eq(spt_context_id_id(a), spt_context_id_id(b));
}

void spt_context_id_copy(struct spt_context_id *out, const struct spt_context_id *id, struct allocator *a) {
    enum spt_context_kind kind = spt_context_id_kind(id);
    if (kind == spt_context_tracks) {
        spt_context_id_set_tracks(out, buf_str(&id->tracks.value.uri), buf_str(&id->tracks.value.kind), a);
    } else {
        spt_context_id_set(out, kind, spt_context_id_id(id), a);
    }
}

void spt_context_id_set_tracks(struct spt_context_id *out, str uri, str kind, struct allocator *a) {
    *out = (struct spt_context_id){.tracks.some = true};
    buf_set(&out->tracks.value.uri, uri, a);
    buf_set(&out->tracks.value.kind, kind, a);
}

// --- Starting a playback -----------------------------------------------------------------------------

DECL_DESCRIBE(spt_playback_start, SPT_PLAYBACK_START_FIELDS);

void spt_playback_start_at(const struct spt_playback_start *p, str uri, size_t limit, struct spt_playback_start *out,
                           struct allocator *a) {
    *out = (struct spt_playback_start){.is_uris = p->is_uris};
    spt_context_id_copy(&out->context, &p->context, a);
    size_t from = 0, to = p->uris.len;
    if (p->is_uris && p->uris.len >= limit) {
        size_t pos = 0;
        for (size_t i = 0; i < p->uris.len; i++) {
            if (str_eq(buf_str(&p->uris.items[i]), uri)) {
                pos = i;
                break;
            }
        }
        from = pos > limit / 2 ? pos - limit / 2 : 0;
        to = from + limit < p->uris.len ? from + limit : p->uris.len;
    }
    for (size_t i = from; i < to && p->is_uris; i++) buf_set(DECL_PUSH(out->uris, a), buf_str(&p->uris.items[i]), a);
    out->offset.some = true;
    buf_set(&out->offset.value, uri, a);
}

// --- Contexts ----------------------------------------------------------------------------------------

#define WRITE_LIST_(w, list, type)                                                                                     \
    do {                                                                                                               \
        decl_json_array_begin(w);                                                                                      \
        for (size_t i_ = 0; i_ < (list).len; i_++) decl_json_value((w), &(type), &(list).items[i_]);                   \
        decl_json_array_end(w);                                                                                        \
    } while (false)

void spt_context_write_json(const struct spt_context *c, struct decl_json_writer *w) {
    decl_json_object_begin(w);
    switch (c->kind) {
    case spt_context_playlist:
        decl_json_key(w, STR("playlist"));
        decl_json_value(w, &spt_playlist_decl, &c->playlist);
        decl_json_key(w, STR("tracks"));
        WRITE_LIST_(w, c->tracks, spt_track_decl);
        break;
    case spt_context_album:
        decl_json_key(w, STR("album"));
        decl_json_value(w, &spt_album_decl, &c->album);
        decl_json_key(w, STR("tracks"));
        WRITE_LIST_(w, c->tracks, spt_track_decl);
        break;
    case spt_context_artist:
        decl_json_key(w, STR("artist"));
        decl_json_value(w, &spt_artist_decl, &c->artist);
        decl_json_key(w, STR("top_tracks"));
        WRITE_LIST_(w, c->tracks, spt_track_decl);
        decl_json_key(w, STR("albums"));
        WRITE_LIST_(w, c->albums, spt_album_decl);
        decl_json_key(w, STR("related_artists"));
        WRITE_LIST_(w, c->related_artists, spt_artist_decl);
        break;
    case spt_context_tracks:
        decl_json_key(w, STR("tracks"));
        WRITE_LIST_(w, c->tracks, spt_track_decl);
        decl_json_key(w, STR("desc"));
        decl_json_string(w, buf_str(&c->desc));
        break;
    case spt_context_show:
        decl_json_key(w, STR("show"));
        decl_json_value(w, &spt_show_decl, &c->show);
        decl_json_key(w, STR("episodes"));
        WRITE_LIST_(w, c->episodes, spt_episode_decl);
        break;
    }
    decl_json_object_end(w);
}

static void tracks_play_time(struct buf *out, const struct spt_context *c) {
    uint64_t secs = 0, nanos = 0;
    for (size_t i = 0; i < c->tracks.len; i++) {
        secs += c->tracks.items[i].duration.secs;
        nanos += c->tracks.items[i].duration.nanos;
    }
    spt_play_time(out, secs + nanos / 1000000000U);
}

void spt_context_description(struct buf *out, const struct spt_context *c) {
    switch (c->kind) {
    case spt_context_album:
        buf_format(out, "%.*s | %.*s | %zu songs | ", (int)c->album.name.len, c->album.name.ptr,
                   (int)c->album.release_date.len, c->album.release_date.ptr, c->tracks.len);
        tracks_play_time(out, c);
        return;
    case spt_context_playlist:
        buf_format(out, "%.*s | %.*s | %zu songs | ", (int)c->playlist.name.len, c->playlist.name.ptr,
                   (int)c->playlist.owner.name.len, c->playlist.owner.name.ptr, c->tracks.len);
        tracks_play_time(out, c);
        return;
    case spt_context_artist:
        buf_put(out, buf_str(&c->artist.name));
        return;
    case spt_context_tracks:
        buf_format(out, "%.*s | %zu songs | ", (int)c->desc.len, c->desc.ptr, c->tracks.len);
        tracks_play_time(out, c);
        return;
    case spt_context_show:
        buf_format(out, "%.*s | %zu episodes", (int)c->show.name.len, c->show.name.ptr, c->episodes.len);
        return;
    }
}

void spt_play_time(struct buf *out, uint64_t total_secs) {
    uint64_t hours = total_secs / 3600, minutes = (total_secs / 60) % 60, seconds = total_secs % 60;
    if (hours > 0) buf_format(out, "%lluh ", (unsigned long long)hours);
    if (minutes > 0) buf_format(out, "%llum ", (unsigned long long)minutes);
    buf_format(out, "%llus", (unsigned long long)seconds);
}

// --- Displays ----------------------------------------------------------------------------------------

// utils::map_join: the separator goes only after something already joined.
static void join_artist_names(struct buf *out, const struct spt_artist *items, size_t len) {
    size_t start = out->len;
    for (size_t i = 0; i < len; i++) {
        if (out->len > start) buf_put(out, STR(", "));
        buf_put(out, buf_str(&items[i].name));
    }
}

void spt_track_artists_info(struct buf *out, const struct spt_track *t) {
    join_artist_names(out, t->artists.items, t->artists.len);
}

void spt_track_album_info(struct buf *out, const struct spt_track *t) {
    if (t->album.some) buf_put(out, buf_str(&t->album.value.name));
}

void spt_track_display_name(struct buf *out, const struct spt_track *t, str explicit_icon) {
    buf_put(out, buf_str(&t->name));
    if (t->explicit_) {
        buf_put_byte(out, ' ');
        buf_put(out, explicit_icon);
    }
}

void spt_track_display(struct buf *out, const struct spt_track *t, str explicit_icon) {
    spt_track_display_name(out, t, explicit_icon);
    buf_put(out, STR(" \xE2\x80\xA2 "));
    spt_track_artists_info(out, t);
    buf_put(out, STR(" \xE2\x96\x8E "));
    spt_track_album_info(out, t);
}

str spt_album_year(const struct spt_album *a) {
    str date = buf_str(&a->release_date);
    size_t dash = str_find(date, STR("-"));
    return str_slice(date, 0, dash);
}

str spt_album_type_word(const struct spt_album *a) {
    if (!a->typ.some) return (str){0};
    return spt_album_type_decl.words[a->typ.value];
}

void spt_album_display(struct buf *out, const struct spt_album *a) {
    buf_put(out, buf_str(&a->name));
    buf_put(out, STR(" \xE2\x80\xA2 "));
    join_artist_names(out, a->artists.items, a->artists.len);
    buf_put(out, STR(" ("));
    buf_put(out, spt_album_year(a));
    buf_put_byte(out, ')');
}

void spt_playlist_display(struct buf *out, const struct spt_playlist *p) {
    buf_put(out, buf_str(&p->name));
    buf_put(out, STR(" \xE2\x80\xA2 "));
    buf_put(out, buf_str(&p->owner.name));
}

void spt_episode_display(struct buf *out, const struct spt_episode *e) {
    buf_put(out, buf_str(&e->name));
    if (e->show.some) {
        buf_put(out, STR(" \xE2\x80\xA2 "));
        buf_put(out, buf_str(&e->show.value.name));
    }
}

void spt_playlist_folder_display(struct buf *out, const struct spt_playlist_folder *f) {
    buf_put(out, buf_str(&f->name));
    buf_put_byte(out, '/');
}

void spt_playlist_folder_item_display(struct buf *out, const struct spt_playlist_folder_item *item) {
    if (item->folder.some) {
        spt_playlist_folder_display(out, &item->folder.value);
    } else if (item->playlist.some) {
        spt_playlist_display(out, &item->playlist.value);
    }
}

static int u64_compare(uint64_t a, uint64_t b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

int spt_track_compare(enum spt_track_order order, const struct spt_track *x, const struct spt_track *y) {
    switch (order) {
    case spt_track_order_added_at:
        return u64_compare(x->added_at, y->added_at);
    case spt_track_order_track_name:
        return str_compare(buf_str(&x->name), buf_str(&y->name));
    case spt_track_order_duration: {
        int c = u64_compare(x->duration.secs, y->duration.secs);
        return c != 0 ? c : u64_compare(x->duration.nanos, y->duration.nanos);
    }
    case spt_track_order_album:
    case spt_track_order_artists: {
        struct buf a, b;
        buf_init(&a, alloc_heap());
        buf_init(&b, alloc_heap());
        if (order == spt_track_order_album) {
            spt_track_album_info(&a, x);
            spt_track_album_info(&b, y);
        } else {
            spt_track_artists_info(&a, x);
            spt_track_artists_info(&b, y);
        }
        int c = str_compare(buf_str(&a), buf_str(&b));
        buf_drop(&a);
        buf_drop(&b);
        return c;
    }
    }
    return 0;
}

// --- From the Web API --------------------------------------------------------------------------------

static str jstr(yyjson_val *v) {
    return yyjson_is_str(v) ? (str){yyjson_get_str(v), yyjson_get_len(v)} : (str){0};
}

// The string at key, false when it is missing, null or not a string.
static bool get_str(yyjson_val *obj, const char *key, str *out) {
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (!yyjson_is_str(v)) return false;
    *out = jstr(v);
    return true;
}

// An id of the type at key, false when it is missing, null or not one.
static bool get_id(yyjson_val *obj, const char *key, enum spt_id_type type, str *out) {
    str text = {0};
    return get_str(obj, key, &text) && spt_id_parse(type, text, out);
}

static int64_t get_int(yyjson_val *obj, const char *key) {
    yyjson_val *v = yyjson_obj_get(obj, key);
    return yyjson_is_int(v) ? yyjson_get_sint(v) : 0;
}

static bool get_bool(yyjson_val *obj, const char *key, bool missing) {
    yyjson_val *v = yyjson_obj_get(obj, key);
    return yyjson_is_bool(v) ? yyjson_get_bool(v) : missing;
}

static uint64_t time_at(yyjson_val *obj, const char *key) {
    str text = {0};
    int64_t secs = 0;
    if (!get_str(obj, key, &text) || !spt_rfc3339_seconds(text, &secs)) return 0;
    return (uint64_t)secs;
}

bool spt_artist_from_api(yyjson_val *simplified, struct spt_artist *out, struct allocator *a) {
    *out = (struct spt_artist){0};
    str id = {0}, name = {0};
    if (!get_id(simplified, "id", spt_id_artist, &id) || !get_str(simplified, "name", &name)) return false;
    buf_set(&out->id.id, id, a);
    buf_set(&out->name, name, a);
    return true;
}

bool spt_artist_from_full(yyjson_val *full, struct spt_artist *out, struct allocator *a) {
    return spt_artist_from_api(full, out, a);
}

// The artists with ids in a JSON array of simplified artists, pushed onto list.
#define ARTISTS_FROM_API_(arr, list, a)                                                                                \
    do {                                                                                                               \
        size_t i_, max_;                                                                                               \
        yyjson_val *v_;                                                                                                \
        yyjson_arr_foreach((arr), i_, max_, v_) {                                                                      \
            struct spt_artist artist_;                                                                                 \
            if (spt_artist_from_api(v_, &artist_, (a))) *DECL_PUSH((list), (a)) = artist_;                             \
        }                                                                                                              \
    } while (false)

// An album type's word in any case, as model.rs reads it.
static bool album_type_from(str word, enum spt_album_type *out) {
    char lower[16];
    if (word.len >= sizeof lower) return false;
    for (size_t i = 0; i < word.len; i++) {
        char c = word.ptr[i];
        lower[i] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    str w = {lower, word.len};
    for (size_t i = 0; i < spt_album_type_decl.word_count; i++) {
        if (str_eq(spt_album_type_decl.words[i], w)) {
            *out = (enum spt_album_type)i;
            return true;
        }
    }
    return false;
}

bool spt_album_from_api(yyjson_val *simplified, struct spt_album *out, struct allocator *a) {
    *out = (struct spt_album){0};
    str id = {0}, name = {0}, date = {0}, type = {0};
    if (!get_id(simplified, "id", spt_id_album, &id) || !get_str(simplified, "name", &name)) return false;
    buf_set(&out->id.id, id, a);
    buf_set(&out->name, name, a);
    (void)get_str(simplified, "release_date", &date);
    buf_set(&out->release_date, date, a);
    ARTISTS_FROM_API_(yyjson_obj_get(simplified, "artists"), out->artists, a);
    if (get_str(simplified, "album_type", &type)) out->typ.some = album_type_from(type, &out->typ.value);
    return true;
}

bool spt_album_from_full(yyjson_val *full, bool saved, struct spt_album *out, struct allocator *a) {
    yyjson_val *album = saved ? yyjson_obj_get(full, "album") : full;
    if (!spt_album_from_api(album, out, a)) return false;
    if (saved) out->added_at = time_at(full, "added_at");
    return true;
}

bool spt_track_from_api(yyjson_val *track, uint64_t added_at, struct spt_track *out, struct allocator *a) {
    *out = (struct spt_track){0};
    if (!get_bool(track, "is_playable", true)) return false;
    str id = {0}, name = {0};
    yyjson_val *linked = yyjson_obj_get(track, "linked_from");
    // a relinked track is known by the id it was linked from
    bool has_id = get_id(yyjson_is_obj(linked) ? linked : track, "id", spt_id_track, &id);
    if (!has_id || !get_str(track, "name", &name)) return false;
    buf_set(&out->id.id, id, a);
    buf_set(&out->name, name, a);
    ARTISTS_FROM_API_(yyjson_obj_get(track, "artists"), out->artists, a);
    yyjson_val *album = yyjson_obj_get(track, "album");
    if (yyjson_is_obj(album)) out->album.some = spt_album_from_api(album, &out->album.value, a);
    out->duration = spt_duration_from_ms(get_int(track, "duration_ms"));
    out->explicit_ = get_bool(track, "explicit", false);
    out->added_at = added_at;
    return true;
}

bool spt_track_from_item(yyjson_val *item, struct spt_track *out, struct allocator *a) {
    yyjson_val *track = yyjson_obj_get(item, "item");
    if (!yyjson_is_obj(track)) track = yyjson_obj_get(item, "track");
    *out = (struct spt_track){0};
    if (!yyjson_is_obj(track)) return false;
    str type = {0};
    if (get_str(track, "type", &type) && !str_eq(type, STR("track"))) return false;
    return spt_track_from_api(track, time_at(item, "added_at"), out, a);
}

bool spt_playlist_from_api(yyjson_val *playlist, bool full, struct spt_playlist *out, struct allocator *a) {
    *out = (struct spt_playlist){0};
    str id = {0}, name = {0}, owner_name = {0}, owner_id = {0}, snapshot = {0}, desc = {0};
    yyjson_val *owner = yyjson_obj_get(playlist, "owner");
    if (!get_id(playlist, "id", spt_id_playlist, &id) || !get_str(playlist, "name", &name) ||
        !get_id(owner, "id", spt_id_user, &owner_id)) {
        return false;
    }
    (void)get_str(owner, "display_name", &owner_name);
    (void)get_str(playlist, "snapshot_id", &snapshot);
    buf_set(&out->id.id, id, a);
    buf_set(&out->name, name, a);
    out->collaborative = get_bool(playlist, "collaborative", false);
    buf_set(&out->owner.name, owner_name, a);
    buf_set(&out->owner.id.id, owner_id, a);
    buf_init(&out->desc, a);
    if (full && get_str(playlist, "description", &desc)) spt_strip_html(&out->desc, desc);
    buf_set(&out->snapshot_id, snapshot, a);
    return true;
}

bool spt_show_from_api(yyjson_val *show, struct spt_show *out, struct allocator *a) {
    *out = (struct spt_show){0};
    str id = {0}, name = {0};
    if (!get_id(show, "id", spt_id_show, &id) || !get_str(show, "name", &name)) return false;
    buf_set(&out->id.id, id, a);
    buf_set(&out->name, name, a);
    return true;
}

bool spt_episode_from_api(yyjson_val *episode, struct spt_episode *out, struct allocator *a) {
    *out = (struct spt_episode){0};
    str id = {0}, name = {0}, description = {0}, date = {0};
    if (!get_id(episode, "id", spt_id_episode, &id) || !get_str(episode, "name", &name)) return false;
    (void)get_str(episode, "description", &description);
    (void)get_str(episode, "release_date", &date);
    buf_set(&out->id.id, id, a);
    buf_set(&out->name, name, a);
    buf_set(&out->description, description, a);
    out->duration = spt_duration_from_ms(get_int(episode, "duration_ms"));
    buf_set(&out->release_date, date, a);
    yyjson_val *show = yyjson_obj_get(episode, "show");
    if (yyjson_is_obj(show)) out->show.some = spt_show_from_api(show, &out->show.value, a);
    return true;
}

bool spt_category_from_api(yyjson_val *category, struct spt_category *out, struct allocator *a) {
    *out = (struct spt_category){0};
    str id = {0}, name = {0};
    if (!get_str(category, "id", &id) || !get_str(category, "name", &name)) return false;
    buf_set(&out->id, id, a);
    buf_set(&out->name, name, a);
    return true;
}

// --- Times -------------------------------------------------------------------------------------------

static bool digits(str s, size_t at, size_t n, int *out) {
    if (at + n > s.len) return false;
    int v = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s.ptr[at + i];
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    *out = v;
    return true;
}

// Days from 1970-01-01 to the date (Howard Hinnant's days_from_civil).
static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

bool spt_rfc3339_seconds(str t, int64_t *out) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!digits(t, 0, 4, &year) || t.len < 20 || t.ptr[4] != '-' || !digits(t, 5, 2, &month) || t.ptr[7] != '-' ||
        !digits(t, 8, 2, &day) || (t.ptr[10] != 'T' && t.ptr[10] != 't' && t.ptr[10] != ' ') ||
        !digits(t, 11, 2, &hour) || t.ptr[13] != ':' || !digits(t, 14, 2, &minute) || t.ptr[16] != ':' ||
        !digits(t, 17, 2, &second)) {
        return false;
    }
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return false;
    size_t at = 19;
    if (at < t.len && t.ptr[at] == '.') {
        at++;
        size_t start = at;
        while (at < t.len && t.ptr[at] >= '0' && t.ptr[at] <= '9') at++;
        if (at == start) return false;
    }
    int64_t offset = 0;
    if (at < t.len && (t.ptr[at] == 'Z' || t.ptr[at] == 'z')) {
        at++;
    } else if (at < t.len && (t.ptr[at] == '+' || t.ptr[at] == '-')) {
        int oh = 0, om = 0;
        if (!digits(t, at + 1, 2, &oh) || at + 3 >= t.len || t.ptr[at + 3] != ':' || !digits(t, at + 4, 2, &om)) {
            return false;
        }
        offset = (int64_t)(oh * 3600 + om * 60) * (t.ptr[at] == '-' ? -1 : 1);
        at += 6;
    } else {
        return false;
    }
    if (at != t.len) return false;
    *out = days_from_civil(year, month, day) * 86400 + (int64_t)hour * 3600 + (int64_t)minute * 60 + second - offset;
    return true;
}

// --- HTML --------------------------------------------------------------------------------------------

static const struct {
    const char *name;
    const char *text;
} entities[] = {
    {"amp", "&"},         {"lt", "<"},          {"gt", ">"},           {"quot", "\""},       {"apos", "'"},
    {"nbsp", "\xC2\xA0"}, {"ndash", "\xE2\x80\x93"}, {"mdash", "\xE2\x80\x94"}, {"hellip", "\xE2\x80\xA6"},
    {"lsquo", "\xE2\x80\x98"}, {"rsquo", "\xE2\x80\x99"}, {"ldquo", "\xE2\x80\x9C"}, {"rdquo", "\xE2\x80\x9D"},
    {"bull", "\xE2\x80\xA2"}, {"middot", "\xC2\xB7"}, {"copy", "\xC2\xA9"},   {"reg", "\xC2\xAE"},
    {"trade", "\xE2\x84\xA2"}, {"eacute", "\xC3\xA9"}, {"egrave", "\xC3\xA8"}, {"aacute", "\xC3\xA1"},
    {"oacute", "\xC3\xB3"}, {"uacute", "\xC3\xBA"}, {"iacute", "\xC3\xAD"}, {"ntilde", "\xC3\xB1"},
    {"uuml", "\xC3\xBC"}, {"ouml", "\xC3\xB6"}, {"auml", "\xC3\xA4"},   {"ccedil", "\xC3\xA7"},
};

static void put_code_point(struct buf *out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) {
        buf_put_byte(out, (char)cp);
    } else if (cp < 0x800) {
        buf_put_byte(out, (char)(0xC0 | (cp >> 6)));
        buf_put_byte(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        buf_put_byte(out, (char)(0xE0 | (cp >> 12)));
        buf_put_byte(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_put_byte(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        buf_put_byte(out, (char)(0xF0 | (cp >> 18)));
        buf_put_byte(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        buf_put_byte(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_put_byte(out, (char)(0x80 | (cp & 0x3F)));
    }
}

// The entity at the front of s ("&amp;"), decoded into out; its length, or 0 when it isn't one.
static size_t entity(str s, struct buf *out) {
    size_t semi = str_find(s, STR(";"));
    if (semi >= s.len || semi < 2 || semi > 33) return 0;
    str body = str_slice(s, 1, semi - 1);
    if (body.ptr[0] == '#') {
        bool hex = body.len > 1 && (body.ptr[1] == 'x' || body.ptr[1] == 'X');
        size_t start = hex ? 2 : 1;
        if (start >= body.len) return 0;
        uint32_t cp = 0;
        for (size_t i = start; i < body.len; i++) {
            char c = body.ptr[i];
            uint32_t d = 0;
            if (c >= '0' && c <= '9') {
                d = (uint32_t)(c - '0');
            } else if (hex && c >= 'a' && c <= 'f') {
                d = (uint32_t)(c - 'a' + 10);
            } else if (hex && c >= 'A' && c <= 'F') {
                d = (uint32_t)(c - 'A' + 10);
            } else {
                return 0;
            }
            cp = cp * (hex ? 16 : 10) + d;
            if (cp > 0x10FFFF) cp = 0x110000;
        }
        put_code_point(out, cp);
        return semi + 1;
    }
    for (size_t i = 0; i < sizeof entities / sizeof entities[0]; i++) {
        if (str_eq(body, str_from(entities[i].name))) {
            buf_put(out, str_from(entities[i].text));
            return semi + 1;
        }
    }
    return 0;
}

void spt_strip_html(struct buf *out, str html) {
    // regex (<.*?>|</.*?>): from a '<' to the next '>' on the same line
    struct buf text;
    buf_init(&text, alloc_heap());
    for (size_t i = 0; i < html.len; i++) {
        if (html.ptr[i] == '<') {
            size_t j = i + 1;
            while (j < html.len && html.ptr[j] != '>' && html.ptr[j] != '\n') j++;
            if (j < html.len && html.ptr[j] == '>') {
                i = j;
                continue;
            }
        }
        buf_put_byte(&text, html.ptr[i]);
    }
    str t = buf_str(&text);
    for (size_t i = 0; i < t.len; i++) {
        if (t.ptr[i] == '&') {
            size_t used = entity(str_slice(t, i, t.len), out);
            if (used > 0) {
                i += used - 1;
                continue;
            }
        }
        buf_put_byte(out, t.ptr[i]);
    }
    buf_drop(&text);
}

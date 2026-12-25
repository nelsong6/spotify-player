// The app's data (state/data.rs, playlist_folders.rs).
#include "library.h"

#include "platform.h"
#include "utils.h"
#include "web_api.h"

#include <string.h>

DECL_DESCRIBE(spt_user, SPT_USER_FIELDS);
DECL_DESCRIBE(spt_user_data, SPT_USER_DATA_FIELDS);
DECL_DESCRIBE_CHOICE(spt_file_cache, SPT_FILE_CACHES);
DECL_DESCRIBE_CHOICE(spt_search_state, SPT_SEARCH_STATES);
DECL_DESCRIBE(spt_search_entry, SPT_SEARCH_ENTRY_FIELDS);
DECL_DESCRIBE(spt_lyrics_line, SPT_LYRICS_LINE_FIELDS);
DECL_DESCRIBE(spt_lyrics, SPT_LYRICS_FIELDS);
DECL_DESCRIBE(spt_genres, SPT_GENRES_FIELDS);
DECL_DESCRIBE(spt_cover_image, SPT_COVER_IMAGE_FIELDS);
DECL_DESCRIBE(spt_browse_data, SPT_BROWSE_DATA_FIELDS);

DECL_DESCRIBE(spt_saved_tracks, SPT_SAVED_TRACKS_FIELDS);
DECL_DESCRIBE(spt_liked_track, SPT_LIKED_TRACK_FIELDS);
DECL_DESCRIBE(spt_liked_file, SPT_LIKED_FILE_FIELDS);
DECL_DESCRIBE(spt_playlist_list, SPT_PLAYLIST_LIST_FIELDS);

// --- The cache files ---------------------------------------------------------------------------------

void spt_file_cache_path(struct buf *out, enum spt_file_cache key, str cache_folder) {
    struct buf name;
    buf_init(&name, alloc_heap());
    buf_put(&name, spt_file_cache_decl.words[key]);
    buf_put(&name, STR("_cache.json"));
    platform_path_join(out, cache_folder, buf_str(&name));
    buf_drop(&name);
}

// The file's part read into data.
STATUS static enum status read_part(struct spt_user_data *data, enum spt_file_cache key, str text,
                                    struct allocator *a, struct error *err) {
    switch (key) {
    case spt_file_cache_playlists:
        return decl_json_read_list(&spt_playlist_folder_item_decl, text, &data->playlists, a, err);
    case spt_file_cache_playlist_folders:
        if (decl_json_read(&spt_playlist_folder_node_decl, text, &data->playlist_folder_node.value, a, err) !=
            status_ok) {
            return status_failed;
        }
        data->playlist_folder_node.some = true;
        return status_ok;
    case spt_file_cache_followed_artists:
        return decl_json_read_list(&spt_artist_decl, text, &data->followed_artists, a, err);
    case spt_file_cache_saved_shows:
        return decl_json_read_list(&spt_show_decl, text, &data->saved_shows, a, err);
    case spt_file_cache_saved_albums:
        return decl_json_read_list(&spt_album_decl, text, &data->saved_albums, a, err);
    case spt_file_cache_saved_tracks: {
        struct spt_liked_file file;
        if (decl_json_read(&spt_liked_file_decl, text, &file, a, err) != status_ok) return status_failed;
        data->saved_tracks.left_out = file.left_out;
        data->saved_tracks.read_at = file.read_at;
        for (size_t i = 0; i < file.tracks.len; i++) {
            struct spt_liked_track *from = &file.tracks.items[i].value;
            typeof(data->saved_tracks.tracks.items) to = DECL_PUSH(data->saved_tracks.tracks, a); // in key order too
            to->key = file.tracks.items[i].key;
            to->value = from->track;
            to->value.added_at = from->added_at;
            to->value.place = from->place;
            file.tracks.items[i].key = (struct buf){0};
            from->track = (struct spt_track){0};
        }
        decl_drop(&spt_liked_file_decl, &file);
        return status_ok;
    }
    }
    return status_failed;
}

void spt_user_data_load(struct spt_user_data *out, str cache_folder, struct allocator *a) {
    *out = (struct spt_user_data){0};
    for (size_t key = 0; key < spt_file_cache_decl.word_count; key++) {
        str name = spt_file_cache_decl.words[key];
        struct buf path, text;
        buf_init(&path, alloc_heap());
        buf_init(&text, alloc_heap());
        spt_file_cache_path(&path, (enum spt_file_cache)key, cache_folder);
        if (platform_file_exists(buf_str(&path))) {
            spt_log(spt_log_info, "Loading %.*s data from %.*s...", (int)name.len, name.ptr, (int)path.len, path.ptr);
            struct error err;
            if (platform_file_read(buf_str(&path), &text, &err) != status_ok ||
                read_part(out, (enum spt_file_cache)key, buf_str(&text), a, &err) != status_ok) {
                spt_log(spt_log_error, "Failed to load %.*s data: %s", (int)name.len, name.ptr, err.text);
            } else {
                spt_log(spt_log_info, "Successfully loaded %.*s data!", (int)name.len, name.ptr);
            }
        }
        buf_drop(&path);
        buf_drop(&text);
    }
}

#define WRITE_ITEMS_(w, list, type)                                                                                    \
    do {                                                                                                               \
        decl_json_array_begin(w);                                                                                      \
        for (size_t i_ = 0; i_ < (list).len; i_++) decl_json_value((w), &(type), &(list).items[i_]);                   \
        decl_json_array_end(w);                                                                                        \
    } while (false)

STATUS enum status spt_user_data_store(const struct spt_user_data *data, enum spt_file_cache key, str cache_folder,
                                       struct error *err) {
    struct buf out;
    buf_init(&out, alloc_heap());
    struct decl_json_writer w;
    decl_json_writer_init(&w, &out, decl_json_compact);
    switch (key) {
    case spt_file_cache_playlists:
        WRITE_ITEMS_(&w, data->playlists, spt_playlist_folder_item_decl);
        break;
    case spt_file_cache_playlist_folders:
        if (data->playlist_folder_node.some) {
            decl_json_value(&w, &spt_playlist_folder_node_decl, &data->playlist_folder_node.value);
        } else {
            decl_json_null(&w);
        }
        break;
    case spt_file_cache_followed_artists:
        WRITE_ITEMS_(&w, data->followed_artists, spt_artist_decl);
        break;
    case spt_file_cache_saved_shows:
        WRITE_ITEMS_(&w, data->saved_shows, spt_show_decl);
        break;
    case spt_file_cache_saved_albums:
        WRITE_ITEMS_(&w, data->saved_albums, spt_album_decl);
        break;
    case spt_file_cache_saved_tracks:
        decl_json_object_begin(&w);
        decl_json_key(&w, STR("left_out"));
        decl_json_u64(&w, data->saved_tracks.left_out);
        decl_json_key(&w, STR("read_at"));
        decl_json_u64(&w, data->saved_tracks.read_at);
        decl_json_key(&w, STR("tracks"));
        decl_json_object_begin(&w);
        for (size_t i = 0; i < data->saved_tracks.tracks.len; i++) {
            const struct spt_track *track = &data->saved_tracks.tracks.items[i].value;
            decl_json_key(&w, buf_str(&data->saved_tracks.tracks.items[i].key));
            decl_json_object_begin(&w);
            decl_json_key(&w, STR("track"));
            decl_json_value(&w, &spt_track_decl, track);
            decl_json_key(&w, STR("added_at"));
            decl_json_u64(&w, track->added_at);
            decl_json_key(&w, STR("place"));
            decl_json_u64(&w, track->place);
            decl_json_object_end(&w);
        }
        decl_json_object_end(&w);
        decl_json_object_end(&w);
        break;
    }
    struct buf path;
    buf_init(&path, alloc_heap());
    spt_file_cache_path(&path, key, cache_folder);
    enum status s = platform_file_write(buf_str(&path), buf_str(&out), err);
    buf_drop(&path);
    buf_drop(&out);
    return s;
}

// --- The library's questions -------------------------------------------------------------------------

bool spt_playlist_item_in_folder(const struct spt_playlist_folder_item *item, size_t folder_id) {
    if (item->playlist.some) return item->playlist.value.current_folder_id == folder_id;
    return item->folder.some && item->folder.value.current_id == folder_id;
}

bool spt_playlist_item_modifiable(const struct spt_user_data *data, const struct spt_playlist_folder_item *item) {
    if (!data->user.some) return false;
    if (!item->playlist.some) return true;
    const struct spt_playlist *p = &item->playlist.value;
    return str_eq(buf_str(&p->owner.id.id), buf_str(&data->user.value.id.id)) || p->collaborative;
}

// Where key is in the saved tracks, or where it would go; *found says which.
static size_t saved_track_at(const struct spt_user_data *data, str key, bool *found) {
    size_t lo = 0, hi = data->saved_tracks.tracks.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = str_compare(buf_str(&data->saved_tracks.tracks.items[mid].key), key);
        if (c == 0) {
            *found = true;
            return mid;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    *found = false;
    return lo;
}

const struct spt_track *spt_user_data_saved_track(const struct spt_user_data *data, str uri) {
    bool found = false;
    size_t at = saved_track_at(data, uri, &found);
    return found ? &data->saved_tracks.tracks.items[at].value : nullptr;
}

bool spt_user_data_is_liked_uri(const struct spt_user_data *data, str uri) {
    return spt_user_data_saved_track(data, uri) != nullptr;
}

bool spt_user_data_is_liked(const struct spt_user_data *data, const struct spt_track *track) {
    struct buf uri;
    buf_init(&uri, alloc_heap());
    spt_id_uri(&uri, spt_id_track, buf_str(&track->id.id));
    bool liked = spt_user_data_is_liked_uri(data, buf_str(&uri));
    buf_drop(&uri);
    return liked;
}

// A deep copy of a declared value, through JSON: what the Rust's clone gives.
static void copy_value(const struct decl_type *type, const void *from, void *to, struct allocator *a) {
    struct buf json;
    buf_init(&json, alloc_heap());
    decl_json_write(type, from, decl_json_compact, &json);
    struct error err;
    if (decl_json_read(type, buf_str(&json), to, a, &err) != status_ok) {
        fault("a copy of %.*s didn't read back: %s", (int)type->name.len, type->name.ptr, err.text);
    }
    buf_drop(&json);
}

void spt_track_copy(const struct spt_track *from, struct spt_track *to, struct allocator *a) {
    copy_value(&spt_track_decl, from, to, a);
    to->added_at = from->added_at;
    to->place = from->place;
}

void spt_user_data_save_track(struct spt_user_data *data, const struct spt_track *track) {
    struct allocator *a = data->saved_tracks.tracks.a != nullptr ? data->saved_tracks.tracks.a : alloc_heap();
    struct buf uri;
    buf_init(&uri, a);
    spt_id_uri(&uri, spt_id_track, buf_str(&track->id.id));
    bool found = false;
    size_t at = saved_track_at(data, buf_str(&uri), &found);
    typeof(data->saved_tracks.tracks.items) entry = nullptr;
    if (found) {
        entry = &data->saved_tracks.tracks.items[at];
        buf_drop(&entry->key);
        decl_drop(&spt_track_decl, &entry->value);
    } else {
        (void)DECL_PUSH(data->saved_tracks.tracks, a);
        entry = &data->saved_tracks.tracks.items[at];
        size_t after = data->saved_tracks.tracks.len - 1 - at;
        memmove(&data->saved_tracks.tracks.items[at + 1], entry, after * sizeof *entry);
    }
    entry->key = uri;
    spt_track_copy(track, &entry->value, a);
}

void spt_user_data_unsave_track(struct spt_user_data *data, str uri) {
    bool found = false;
    size_t at = saved_track_at(data, uri, &found);
    if (!found) return;
    typeof(data->saved_tracks.tracks.items) entry = &data->saved_tracks.tracks.items[at];
    buf_drop(&entry->key);
    decl_drop(&spt_track_decl, &entry->value);
    memmove(entry, &data->saved_tracks.tracks.items[at + 1], (data->saved_tracks.tracks.len - 1 - at) * sizeof *entry);
    data->saved_tracks.tracks.len--;
}

// The liked track that is this one, or nullptr.
static const struct spt_track *liked_as(const struct spt_user_data *data, const struct spt_track *track) {
    struct buf uri;
    buf_init(&uri, alloc_heap());
    spt_id_uri(&uri, spt_id_track, buf_str(&track->id.id));
    const struct spt_track *liked = spt_user_data_saved_track(data, buf_str(&uri));
    buf_drop(&uri);
    return liked;
}

bool spt_user_data_liked_now(struct spt_user_data *data, const struct spt_track *newest, size_t count, size_t total) {
    typeof(data->saved_tracks.tracks) *known = &data->saved_tracks.tracks;
    if (count == 0) return false;
    const uint64_t oldest = newest[count - 1].added_at;
    // One known as newer than the oldest of these isn't liked any more, unless it is among them.
    size_t met = 0, gone = 0;
    for (size_t i = 0; i < known->len; i++) gone += known->items[i].value.added_at > oldest ? 1 : 0;
    for (size_t i = 0; i < count; i++) {
        const struct spt_track *liked = liked_as(data, &newest[i]);
        if (liked == nullptr) continue;
        met++;
        gone -= liked->added_at > oldest && gone > 0 ? 1 : 0;
    }
    // None met: more were liked since than these.
    if (met == 0 || count + known->len + data->saved_tracks.left_out != total + met + gone) return false;
    for (size_t i = 0; i < known->len; i++) known->items[i].value.place += count;
    for (size_t i = 0; i < count; i++) {
        struct spt_track track = newest[i]; // its texts stay the caller's
        track.place = i;
        spt_user_data_save_track(data, &track);
    }
    size_t kept = 0;
    for (size_t i = 0; i < known->len; i++) {
        typeof(known->items) one = &known->items[i];
        if (one->value.added_at > oldest && one->value.place >= count) {
            buf_drop(&one->key);
            decl_drop(&spt_track_decl, &one->value);
        } else {
            known->items[kept++] = *one;
        }
    }
    known->len = kept;
    return true;
}

void spt_user_data_liked_all(struct spt_user_data *data, const struct spt_track *tracks, size_t count, size_t total,
                             uint64_t read_at) {
    decl_drop(&spt_saved_tracks_decl, &data->saved_tracks);
    data->saved_tracks = (struct spt_saved_tracks){.read_at = read_at};
    for (size_t i = 0; i < count; i++) {
        struct spt_track track = tracks[i]; // its texts stay the caller's
        track.place = i;
        // one that is there already was liked twice, as two songs, or read twice, as the list moved between two pages
        if (liked_as(data, &track) == nullptr) spt_user_data_save_track(data, &track);
    }
    const size_t kept = data->saved_tracks.tracks.len;
    data->saved_tracks.left_out = total > kept ? total - kept : 0;
}

static int liked_compare(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const struct spt_track *a = *(const struct spt_track *const *)x, *b = *(const struct spt_track *const *)y;
    if (a->added_at != b->added_at) return a->added_at > b->added_at ? -1 : 1;
    return a->place < b->place ? -1 : a->place > b->place ? 1 : 0;
}

void spt_user_data_liked(const struct spt_user_data *data, struct spt_track_list *out, struct allocator *a) {
    *out = (struct spt_track_list){0};
    const size_t len = data->saved_tracks.tracks.len;
    if (len == 0) return;
    const struct spt_track **liked = ALLOC(alloc_heap(), const struct spt_track *, len);
    for (size_t i = 0; i < len; i++) liked[i] = &data->saved_tracks.tracks.items[i].value;
    spt_stable_sort(liked, len, sizeof *liked, liked_compare, nullptr, alloc_heap());
    for (size_t i = 0; i < len; i++) spt_track_copy(liked[i], DECL_PUSH(out->items, a), a);
    ALLOC_DROP(alloc_heap(), liked, len);
}

bool spt_user_data_follows_playlist(const struct spt_user_data *data, const struct spt_playlist *playlist) {
    for (size_t i = 0; i < data->playlists.len; i++) {
        const struct spt_playlist_folder_item *item = &data->playlists.items[i];
        if (item->playlist.some && str_eq(buf_str(&item->playlist.value.id.id), buf_str(&playlist->id.id))) {
            return true;
        }
    }
    return false;
}

size_t spt_user_data_liked_by_artist(const struct spt_user_data *data, str artist_id, const struct spt_track ***out,
                                     struct allocator *a) {
    size_t n = 0;
    for (size_t i = 0; i < data->saved_tracks.tracks.len; i++) {
        const struct spt_track *t = &data->saved_tracks.tracks.items[i].value;
        for (size_t j = 0; j < t->artists.len; j++) {
            if (str_eq(buf_str(&t->artists.items[j].id.id), artist_id)) {
                n++;
                break;
            }
        }
    }
    *out = n > 0 ? ALLOC(a, const struct spt_track *, n) : nullptr;
    size_t k = 0;
    for (size_t i = 0; i < data->saved_tracks.tracks.len && k < n; i++) {
        const struct spt_track *t = &data->saved_tracks.tracks.items[i].value;
        for (size_t j = 0; j < t->artists.len; j++) {
            if (str_eq(buf_str(&t->artists.items[j].id.id), artist_id)) {
                // newest first, and in the found order among equals: an insertion sort is stable
                size_t at = k;
                while (at > 0 && (*out)[at - 1]->added_at < t->added_at) {
                    (*out)[at] = (*out)[at - 1];
                    at--;
                }
                (*out)[at] = t;
                k++;
                break;
            }
        }
    }
    return n;
}

// --- The library's order -------------------------------------------------------------------------------

// Two lower-cased texts, reused by each comparison.
struct library_sort_keys {
    struct buf x, y;
};

static int library_compare_lowercase(struct library_sort_keys *keys) {
    str x = buf_str(&keys->x), y = buf_str(&keys->y);
    int byte = memcmp(x.ptr, y.ptr, x.len < y.len ? x.len : y.len);
    if (byte != 0) return byte;
    return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
}

static int library_lowercase_pair(struct library_sort_keys *keys, str x, str y) {
    buf_clear(&keys->x);
    buf_clear(&keys->y);
    spt_lowercase(&keys->x, x);
    spt_lowercase(&keys->y, y);
    return library_compare_lowercase(keys);
}

// Folders first, then by the Display in lower case.
static int library_compare_alphabetically(const void *x, const void *y, void *ctx) {
    const struct spt_playlist_folder_item *a = x, *b = y;
    if (a->folder.some != b->folder.some) return a->folder.some ? -1 : 1;
    struct library_sort_keys *keys = ctx;
    struct buf ta, tb;
    buf_init(&ta, keys->x.a);
    buf_init(&tb, keys->x.a);
    spt_playlist_folder_item_display(&ta, a);
    spt_playlist_folder_item_display(&tb, b);
    int result = library_lowercase_pair(keys, buf_str(&ta), buf_str(&tb));
    buf_drop(&ta);
    buf_drop(&tb);
    return result;
}

static int library_compare_album_names(const void *x, const void *y, void *ctx) {
    return library_lowercase_pair(ctx, buf_str(&((const struct spt_album *)x)->name),
                               buf_str(&((const struct spt_album *)y)->name));
}

static int library_compare_artist_names(const void *x, const void *y, void *ctx) {
    return library_lowercase_pair(ctx, buf_str(&((const struct spt_artist *)x)->name),
                               buf_str(&((const struct spt_artist *)y)->name));
}

static int library_compare_usize(size_t x, size_t y) {
    return x < y ? -1 : x > y ? 1 : 0;
}

// Folders first (in their place), then the playlists by their folder and snapshot id.
static int library_compare_recent(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const struct spt_playlist_folder_item *a = x, *b = y;
    if (a->folder.some || b->folder.some) {
        if (a->folder.some && b->folder.some) return 0;
        return a->folder.some ? -1 : 1;
    }
    const struct spt_playlist *p = &a->playlist.value, *q = &b->playlist.value;
    if (p->current_folder_id != q->current_folder_id) {
        return library_compare_usize(p->current_folder_id, q->current_folder_id);
    }
    str s = buf_str(&p->snapshot_id), t = buf_str(&q->snapshot_id);
    int byte = memcmp(s.ptr, t.ptr, s.len < t.len ? s.len : t.len);
    if (byte != 0) return byte;
    return library_compare_usize(s.len, t.len);
}

// The newest added first.
static int library_compare_added(const void *x, const void *y, void *ctx) {
    (void)ctx;
    uint64_t a = ((const struct spt_album *)x)->added_at, b = ((const struct spt_album *)y)->added_at;
    return a > b ? -1 : a < b ? 1 : 0;
}

void spt_library_sort(struct spt_user_data *data, enum spt_library_order order, struct allocator *a) {
    if (order == spt_library_as_given) return;
    if (order == spt_library_by_recent) {
        spt_stable_sort(data->playlists.items, data->playlists.len, sizeof *data->playlists.items,
                        library_compare_recent, nullptr, a);
        spt_stable_sort(data->saved_albums.items, data->saved_albums.len, sizeof *data->saved_albums.items,
                        library_compare_added, nullptr, a);
        return;
    }
    struct library_sort_keys keys;
    buf_init(&keys.x, a);
    buf_init(&keys.y, a);
    spt_stable_sort(data->playlists.items, data->playlists.len, sizeof *data->playlists.items,
                    library_compare_alphabetically, &keys, a);
    spt_stable_sort(data->saved_albums.items, data->saved_albums.len, sizeof *data->saved_albums.items,
                    library_compare_album_names, &keys, a);
    spt_stable_sort(data->followed_artists.items, data->followed_artists.len, sizeof *data->followed_artists.items,
                    library_compare_artist_names, &keys, a);
    buf_drop(&keys.x);
    buf_drop(&keys.y);
}

// --- Folders -----------------------------------------------------------------------------------------

static void add_folders(const struct spt_playlist_folder_node *nodes, size_t count, struct spt_playlist *playlists,
                        bool *taken, size_t playlist_count, size_t *folder_id, struct spt_user_data *data,
                        struct allocator *a) {
    size_t current = *folder_id;
    for (size_t i = 0; i < count; i++) {
        const struct spt_playlist_folder_node *f = &nodes[i];
        str uri = buf_str(&f->uri);
        size_t colon = uri.len;
        while (colon > 0 && uri.ptr[colon - 1] != ':') colon--;
        if (colon == 0) continue;
        str id = str_slice(uri, colon, uri.len);
        if (str_eq(buf_str(&f->node_type), STR("folder"))) {
            ++*folder_id;
            struct buf name;
            buf_init(&name, a);
            if (f->name.some) {
                buf_put(&name, buf_str(&f->name.value));
            } else {
                buf_format(&name, "folder_%zu", current);
            }
            struct spt_playlist_folder_item *folder = DECL_PUSH(data->playlists, a);
            folder->folder.some = true;
            buf_init(&folder->folder.value.name, a);
            buf_put(&folder->folder.value.name, buf_str(&name));
            folder->folder.value.current_id = current;
            folder->folder.value.target_id = *folder_id;
            struct spt_playlist_folder_item *up = DECL_PUSH(data->playlists, a);
            up->folder.some = true;
            buf_init(&up->folder.value.name, a);
            buf_put(&up->folder.value.name, STR("\xE2\x86\x90 "));
            buf_put(&up->folder.value.name, buf_str(&name));
            up->folder.value.current_id = *folder_id;
            up->folder.value.target_id = current;
            buf_drop(&name);
            add_folders(f->children.items, f->children.len, playlists, taken, playlist_count, folder_id, data, a);
        } else {
            for (size_t p = 0; p < playlist_count; p++) {
                if (!taken[p] && str_eq(buf_str(&playlists[p].id.id), id)) {
                    taken[p] = true;
                    playlists[p].current_folder_id = current;
                    struct spt_playlist_folder_item *item = DECL_PUSH(data->playlists, a);
                    item->playlist.some = true;
                    item->playlist.value = playlists[p];
                    playlists[p] = (struct spt_playlist){0};
                    break;
                }
            }
        }
    }
}

void spt_structurize(struct spt_playlist *playlists, size_t count, const struct spt_playlist_folder_node *nodes,
                     size_t node_count, struct spt_user_data *data) {
    struct allocator *a = data->playlists.a != nullptr ? data->playlists.a : alloc_heap();
    bool *taken = count > 0 ? ALLOC_ZEROED(alloc_heap(), bool, count) : nullptr;
    size_t folder_id = 0;
    add_folders(nodes, node_count, playlists, taken, count, &folder_id, data, a);
    for (size_t p = 0; p < count; p++) {
        if (taken[p]) continue;
        playlists[p].current_folder_id = 0;
        struct spt_playlist_folder_item *item = DECL_PUSH(data->playlists, a);
        item->playlist.some = true;
        item->playlist.value = playlists[p];
        playlists[p] = (struct spt_playlist){0};
    }
    if (taken != nullptr) ALLOC_DROP(alloc_heap(), taken, count);
}

// --- Memory caches -----------------------------------------------------------------------------------

void spt_cache_init(struct spt_cache *c, const struct decl_type *type, size_t capacity, struct allocator *a) {
    *c = (struct spt_cache){.a = a, .type = type, .capacity = capacity};
    c->entries = ALLOC_ZEROED(a, struct spt_cache_entry, capacity + 1);
}

static void entry_drop(struct spt_cache *c, struct spt_cache_entry *e) {
    buf_drop(&e->key);
    decl_drop(c->type, e->value);
    alloc_drop(c->a, e->value, 1, c->type->size, c->type->align, ALLOC_SITE);
    *e = (struct spt_cache_entry){0};
}

static void remove_at(struct spt_cache *c, size_t at) {
    entry_drop(c, &c->entries[at]);
    memmove(&c->entries[at], &c->entries[at + 1], (c->len - 1 - at) * sizeof c->entries[0]);
    c->len--;
}

void spt_cache_drop(struct spt_cache *c) {
    while (c->len > 0) remove_at(c, c->len - 1);
    ALLOC_DROP(c->a, c->entries, c->capacity + 1);
    *c = (struct spt_cache){0};
}

static size_t find(const struct spt_cache *c, str key) {
    for (size_t i = 0; i < c->len; i++) {
        if (str_eq(buf_str(&c->entries[i].key), key)) return i;
    }
    return c->len;
}

void *spt_cache_get(struct spt_cache *c, str key, uint64_t now_ms) {
    size_t at = find(c, key);
    if (at == c->len || c->entries[at].expires_ms <= now_ms) return nullptr;
    return c->entries[at].value;
}

void *spt_cache_shown(struct spt_cache *c, str key) {
    size_t at = find(c, key);
    return at < c->len ? c->entries[at].value : nullptr;
}

uint64_t spt_cache_ends(const struct spt_cache *c, str key, uint64_t now_ms) {
    size_t at = find(c, key);
    return at == c->len || c->entries[at].expires_ms <= now_ms ? 0 : c->entries[at].expires_ms;
}

void spt_cache_insert(struct spt_cache *c, str key, void *value, uint64_t ttl_ms, uint64_t now_ms) {
    for (size_t i = c->len; i > 0 && !c->keeps; i--) {
        if (c->entries[i - 1].expires_ms <= now_ms) remove_at(c, i - 1);
    }
    size_t at = find(c, key);
    if (at < c->len) remove_at(c, at);
    struct spt_cache_entry *e = &c->entries[c->len++];
    buf_init(&e->key, c->a);
    buf_put(&e->key, key);
    e->value = alloc_grab(c->a, 1, c->type->size, c->type->align, ALLOC_SITE);
    memcpy(e->value, value, c->type->size);
    memset(value, 0, c->type->size);
    e->expires_ms = now_ms + ttl_ms;
    if (c->len > c->capacity) remove_at(c, 0);
}

void spt_cache_remove(struct spt_cache *c, str key) {
    size_t at = find(c, key);
    if (at < c->len) remove_at(c, at);
}

void spt_memory_caches_init(struct spt_memory_caches *c, struct allocator *a) {
    spt_cache_init(&c->context, &spt_context_decl, 64, a);
    spt_cache_init(&c->search, &spt_search_entry_decl, 64, a);
    spt_cache_init(&c->lyrics, &spt_lyrics_decl, 64, a);
    spt_cache_init(&c->genres, &spt_genres_decl, 64, a);
    spt_cache_init(&c->images, &spt_cover_image_decl, 64, a);
    c->context.keeps = true;
    c->search.keeps = true;
}

void spt_memory_caches_drop(struct spt_memory_caches *c) {
    spt_cache_drop(&c->context);
    spt_cache_drop(&c->search);
    spt_cache_drop(&c->lyrics);
    spt_cache_drop(&c->genres);
    spt_cache_drop(&c->images);
}

static void search_put(struct spt_memory_caches *c, str query, enum spt_search_state state,
                       struct spt_search_results *results, uint64_t now_ms) {
    struct spt_search_entry entry = {.state = state};
    if (results != nullptr) {
        entry.results = *results;
        *results = (struct spt_search_results){0};
    }
    spt_cache_insert(&c->search, query, &entry, SPT_TTL_MS, now_ms);
}

bool spt_search_begin(struct spt_memory_caches *c, str query, uint64_t now_ms) {
    const struct spt_search_entry *e = spt_cache_get(&c->search, query, now_ms);
    if (e != nullptr && e->state != spt_search_failed) return false;
    // results past their hour stay on the page until the new ones come
    if (spt_search_results(c, query) == nullptr) search_put(c, query, spt_search_loading, nullptr, now_ms);
    return true;
}

void spt_search_complete(struct spt_memory_caches *c, str query, struct spt_search_results *results, uint64_t now_ms) {
    search_put(c, query, spt_search_ready, results, now_ms);
}

void spt_search_fail(struct spt_memory_caches *c, str query, uint64_t now_ms) {
    const struct spt_search_entry *e = spt_cache_shown(&c->search, query);
    if (e != nullptr && e->state == spt_search_loading) search_put(c, query, spt_search_failed, nullptr, now_ms);
}

const struct spt_search_results *spt_search_results(struct spt_memory_caches *c, str query) {
    const struct spt_search_entry *e = spt_cache_shown(&c->search, query);
    return e != nullptr && e->state == spt_search_ready ? &e->results : nullptr;
}

// --- The app's data ----------------------------------------------------------------------------------

void spt_app_data_init(struct spt_app_data *d, str cache_folder, struct allocator *a) {
    *d = (struct spt_app_data){0};
    spt_user_data_load(&d->user_data, cache_folder, a);
    spt_memory_caches_init(&d->caches, a);
}

void spt_app_data_drop(struct spt_app_data *d) {
    decl_drop(&spt_user_data_decl, &d->user_data);
    spt_memory_caches_drop(&d->caches);
    decl_drop(&spt_browse_data_decl, &d->browse);
}

void spt_app_data_playlist_remove(struct spt_app_data *d, str playlist_id, str track_id) {
    struct buf uri;
    buf_init(&uri, alloc_heap());
    spt_id_uri(&uri, spt_id_playlist, playlist_id);
    struct spt_context *context = spt_cache_shown(&d->caches.context, buf_str(&uri));
    buf_drop(&uri);
    if (context == nullptr || context->kind != spt_context_playlist) return;
    struct spt_track *tracks = context->tracks.items;
    for (size_t gone = 0; gone < context->tracks.len; gone++) {
        if (!str_eq(buf_str(&tracks[gone].id.id), track_id)) continue;
        const size_t place = tracks[gone].place;
        for (size_t i = 0; i < context->tracks.len; i++) {
            if (tracks[i].place > place) tracks[i].place--;
        }
    }
    size_t kept = 0;
    for (size_t i = 0; i < context->tracks.len; i++) {
        if (str_eq(buf_str(&tracks[i].id.id), track_id)) decl_drop(&spt_track_decl, &tracks[i]);
        else tracks[kept++] = tracks[i];
    }
    context->tracks.len = kept;
}

struct spt_track *spt_app_data_context_tracks(struct spt_app_data *d, const struct spt_context_id *id, size_t *len) {
    struct buf uri;
    buf_init(&uri, alloc_heap());
    spt_context_id_uri(&uri, id);
    struct spt_context *c = spt_cache_shown(&d->caches.context, buf_str(&uri));
    buf_drop(&uri);
    *len = 0;
    if (c == nullptr || c->kind == spt_context_show) return nullptr;
    *len = c->tracks.len;
    return c->tracks.items;
}

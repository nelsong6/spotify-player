// The app's data (state/data.rs, playlist_folders.rs): the user's library, kept in cache files
// between runs, and the memory caches of contexts, searches, lyrics and genres.
#ifndef SPT_LIBRARY_H
#define SPT_LIBRARY_H

#include "base.h"
#include "decl.h"
#include "model.h"

// --- The library -------------------------------------------------------------------------------------

// Spotify's user, as far as the app looks: who owns a playlist it may change.
#define SPT_USER_FIELDS(X)                                                                                             \
    X(custom(spt_user_id), id, "id")                                                                                   \
    X(opt(string), display_name, "display_name")
DECL_RECORD(spt_user, SPT_USER_FIELDS);

// The liked tracks, keyed by the track's URI, in key order (a HashMap in the Rust); a track's place says which is first
// of those liked in one second. left_out: how many more Spotify counts, that can't be played, or that it gives as a
// track that is here already (one song of two albums). read_at: when they were last read to the end, in ms since 1970;
// 0: never, or Spotify's list changed while they were.
#define SPT_SAVED_TRACKS_FIELDS(X)                                                                                     \
    X(map(record(spt_track)), tracks, "tracks")                                                                        \
    X(usize, left_out, "left_out")                                                                                     \
    X(u64, read_at, "read_at")
DECL_RECORD(spt_saved_tracks, SPT_SAVED_TRACKS_FIELDS);

// The SavedTracks file: the same, with what a track's own JSON hasn't.
#define SPT_LIKED_TRACK_FIELDS(X)                                                                                      \
    X(record(spt_track), track, "track")                                                                               \
    X(u64, added_at, "added_at")                                                                                       \
    X(usize, place, "place")
DECL_RECORD(spt_liked_track, SPT_LIKED_TRACK_FIELDS);
#define SPT_LIKED_FILE_FIELDS(X)                                                                                       \
    X(map(record(spt_liked_track)), tracks, "tracks")                                                                  \
    X(usize, left_out, "left_out")                                                                                     \
    X(u64, read_at, "read_at")
DECL_RECORD(spt_liked_file, SPT_LIKED_FILE_FIELDS);

#define SPT_USER_DATA_FIELDS(X)                                                                                        \
    X(opt(record(spt_user)), user, "user")                                                                             \
    X(list(record(spt_playlist_folder_item)), playlists, "playlists")                                                  \
    X(opt(record(spt_playlist_folder_node)), playlist_folder_node, "playlist_folder_node")                             \
    X(list(record(spt_artist)), followed_artists, "followed_artists")                                                  \
    X(list(record(spt_show)), saved_shows, "saved_shows")                                                              \
    X(list(record(spt_album)), saved_albums, "saved_albums")                                                           \
    X(record(spt_saved_tracks), saved_tracks, "saved_tracks")
DECL_RECORD(spt_user_data, SPT_USER_DATA_FIELDS);

// The cache files, by FileCacheKey's Debug: "<Name>_cache.json" in the cache folder.
#define SPT_FILE_CACHES(X)                                                                                             \
    X(spt_file_cache_playlists, "Playlists")                                                                           \
    X(spt_file_cache_playlist_folders, "PlaylistFolders")                                                              \
    X(spt_file_cache_followed_artists, "FollowedArtists")                                                              \
    X(spt_file_cache_saved_shows, "SavedShows")                                                                        \
    X(spt_file_cache_saved_albums, "SavedAlbums")                                                                      \
    X(spt_file_cache_saved_tracks, "SavedTracks")
DECL_CHOICE(spt_file_cache, SPT_FILE_CACHES);

// The user data the cache files hold; a file that is missing or can't be read leaves its part
// empty, logged as the Rust logs it.
void spt_user_data_load(struct spt_user_data *out, str cache_folder, struct allocator *a);
// One part of the user data written to its cache file, as serde_json's to_writer writes it.
STATUS enum status spt_user_data_store(const struct spt_user_data *data, enum spt_file_cache key, str cache_folder,
                                       struct error *err);
// The cache file's path, appended to out.
void spt_file_cache_path(struct buf *out, enum spt_file_cache key, str cache_folder);

// Whether a playlist folder item is shown in the folder: a playlist in it, or a folder (or a folder's
// way up) shown from it.
bool spt_playlist_item_in_folder(const struct spt_playlist_folder_item *item, size_t folder_id);
// Whether the user may (possibly) change it: a folder, or a playlist the user owns or that is
// collaborative. Nothing is, before the user is known.
bool spt_playlist_item_modifiable(const struct spt_user_data *data, const struct spt_playlist_folder_item *item);
bool spt_user_data_is_liked(const struct spt_user_data *data, const struct spt_track *track);
bool spt_user_data_is_liked_uri(const struct spt_user_data *data, str uri);
bool spt_user_data_follows_playlist(const struct spt_user_data *data, const struct spt_playlist *playlist);
// The track saved under its URI, or nullptr.
const struct spt_track *spt_user_data_saved_track(const struct spt_user_data *data, str uri);
// Saves the track (a copy) under its URI, replacing one there.
void spt_user_data_save_track(struct spt_user_data *data, const struct spt_track *track);
void spt_user_data_unsave_track(struct spt_user_data *data, str uri);
// A copy of the track, with when it was added and its place.
void spt_track_copy(const struct spt_track *from, struct spt_track *to, struct allocator *a);

// The liked tracks by what Spotify says now: newest, the first count of its list, and total, how many it counts. The
// others stay as they are known, when the count says that they are the same; else false, and nothing is changed.
bool spt_user_data_liked_now(struct spt_user_data *data, const struct spt_track *newest, size_t count, size_t total);
// All the liked tracks, read to the end in Spotify's order, and total, how many it counts.
void spt_user_data_liked_all(struct spt_user_data *data, const struct spt_track *tracks, size_t count, size_t total,
                             uint64_t read_at);
// Copies of the liked tracks in Spotify's order, the newest first, into out.
struct spt_track_list;
void spt_user_data_liked(const struct spt_user_data *data, struct spt_track_list *out, struct allocator *a);

// The liked tracks by the artist, newest liked first: pointers into the user data, into out (which
// grows from a), and how many.
size_t spt_user_data_liked_by_artist(const struct spt_user_data *data, str artist_id,
                                     const struct spt_track ***out, struct allocator *a);

// How the library's lists are sorted: as Spotify gives them, by name, or the newest first.
enum spt_library_order : uint8_t { spt_library_as_given, spt_library_by_name, spt_library_by_recent };

// Sorts the playlists, the albums and (by name) the artists; the spare memory comes from a.
void spt_library_sort(struct spt_user_data *data, enum spt_library_order order, struct allocator *a);

// playlist_folders::structurize: the playlists, as folder items by the folder tree, appended to
// data's playlists; those in no folder follow at the root. Each playlist's contents move into the
// items (the array itself stays the caller's).
void spt_structurize(struct spt_playlist *playlists, size_t count, const struct spt_playlist_folder_node *nodes,
                     size_t node_count, struct spt_user_data *data);

// --- Memory caches -----------------------------------------------------------------------------------
//
// ttl_cache's TtlCache: at most capacity values of one declared type, each until its time runs out;
// an insert moves its key to the newest and drops the oldest past capacity.

struct spt_cache_entry {
    struct buf key;
    void *value;
    uint64_t expires_ms;
};

struct spt_cache {
    struct allocator *a;
    const struct decl_type *type;
    size_t capacity;
    struct spt_cache_entry *entries; // oldest first
    size_t len;
    bool keeps; // what is past its time stays until it is replaced, or the oldest of too many (spt_cache_shown)
};

// One hour, the Rust's TTL_CACHE_DURATION.
#define SPT_TTL_MS (60ULL * 60ULL * 1000ULL)

void spt_cache_init(struct spt_cache *c, const struct decl_type *type, size_t capacity, struct allocator *a);
void spt_cache_drop(struct spt_cache *c);
// The value under key, or nullptr when there is none or its time ran out.
void *spt_cache_get(struct spt_cache *c, str key, uint64_t now_ms);
// The value under key whatever its age, or nullptr: what a page shows while a newer one is asked for, which may not come
// while home is away. Only a cache that keeps has one past its time.
void *spt_cache_shown(struct spt_cache *c, str key);
// When the value under key runs out; 0 when there is none, or its time ran out.
uint64_t spt_cache_ends(const struct spt_cache *c, str key, uint64_t now_ms);
// Puts a value under key, taking what *value owns (it is left empty), for ttl_ms.
void spt_cache_insert(struct spt_cache *c, str key, void *value, uint64_t ttl_ms, uint64_t now_ms);
void spt_cache_remove(struct spt_cache *c, str key);

// A search: running, its results, or failed.
#define SPT_SEARCH_STATES(X)                                                                                           \
    X(spt_search_loading, "Loading")                                                                                   \
    X(spt_search_ready, "Ready")                                                                                       \
    X(spt_search_failed, "Failed")
DECL_CHOICE(spt_search_state, SPT_SEARCH_STATES);

#define SPT_SEARCH_ENTRY_FIELDS(X)                                                                                     \
    X(choice(spt_search_state), state, "state")                                                                        \
    X(record(spt_search_results), results, "results")
DECL_RECORD(spt_search_entry, SPT_SEARCH_ENTRY_FIELDS);

// Synced lyrics: each line's start, in milliseconds, in order. none is a song with no lyrics.
#define SPT_LYRICS_LINE_FIELDS(X)                                                                                      \
    X(i64, start_ms, "start_ms")                                                                                       \
    X(string, words, "words")
DECL_RECORD(spt_lyrics_line, SPT_LYRICS_LINE_FIELDS);

#define SPT_LYRICS_FIELDS(X)                                                                                           \
    X(bool, none, "none")                                                                                              \
    X(list(record(spt_lyrics_line)), lines, "lines")
DECL_RECORD(spt_lyrics, SPT_LYRICS_FIELDS);

#define SPT_GENRES_FIELDS(X) X(list(string), genres, "genres")
DECL_RECORD(spt_genres, SPT_GENRES_FIELDS);

// A cover, decoded: 8-bit RGB, rows top to bottom (image's DynamicImage, as the ASCII cover reads it).
#define SPT_COVER_IMAGE_FIELDS(X)                                                                                      \
    X(u32, width, "width")                                                                                             \
    X(u32, height, "height")                                                                                           \
    X(raw, rgb, "rgb")
DECL_RECORD(spt_cover_image, SPT_COVER_IMAGE_FIELDS);

struct spt_memory_caches {
    struct spt_cache context; // spt_context, by the context's URI
    struct spt_cache search;  // spt_search_entry, by the query
    struct spt_cache lyrics;  // spt_lyrics, by the track's URI
    struct spt_cache genres;  // spt_genres, by the artist's name
    struct spt_cache images;  // spt_cover_image, by the cover's URL
};

void spt_memory_caches_init(struct spt_memory_caches *c, struct allocator *a);
void spt_memory_caches_drop(struct spt_memory_caches *c);
// Whether a search for the query should start: none ran, or the last failed. It is then loading.
bool spt_search_begin(struct spt_memory_caches *c, str query, uint64_t now_ms);
// The results arrive, taking what *results owns.
void spt_search_complete(struct spt_memory_caches *c, str query, struct spt_search_results *results, uint64_t now_ms);
// It failed, when it is still loading.
void spt_search_fail(struct spt_memory_caches *c, str query, uint64_t now_ms);
// Its results, when they have arrived.
const struct spt_search_results *spt_search_results(struct spt_memory_caches *c, str query);

#define SPT_PLAYLIST_LIST_FIELDS(X) X(list(record(spt_playlist)), items, "items")
DECL_RECORD(spt_playlist_list, SPT_PLAYLIST_LIST_FIELDS);

// Browse's data: the categories, and each category's playlists by the category's id.
#define SPT_BROWSE_DATA_FIELDS(X)                                                                                      \
    X(opt(list(record(spt_category))), categories, "categories")                                                       \
    X(map(record(spt_playlist_list)), category_playlists, "category_playlists")
DECL_RECORD(spt_browse_data, SPT_BROWSE_DATA_FIELDS);

struct spt_app_data {
    struct spt_user_data user_data;
    enum spt_library_order order; // the last one asked for, kept as a list is loaded again
    struct spt_memory_caches caches;
    struct spt_browse_data browse;
};

void spt_app_data_init(struct spt_app_data *d, str cache_folder, struct allocator *a);
void spt_app_data_drop(struct spt_app_data *d);
// Takes a track out of a playlist's page, each time it is there: those after it move up in the playlist, however they are
// sorted here.
void spt_app_data_playlist_remove(struct spt_app_data *d, str playlist_id, str track_id);
// The tracks of a cached context (a show's has none), or nullptr; *len is how many.
struct spt_track *spt_app_data_context_tracks(struct spt_app_data *d, const struct spt_context_id *id, size_t *len);

#endif

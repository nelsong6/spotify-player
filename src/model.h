// The app's model of Spotify (state/model.rs): ids, tracks, albums, artists, playlists, shows,
// episodes, playlist folders and contexts. Each is read from the Web API's JSON (as rspotify read
// it) and read and written as serde wrote it, which is what the library's cache files, the saved
// session and the shared screen hold.
#ifndef SPT_MODEL_H
#define SPT_MODEL_H

#include "base.h"
#include "decl.h"

struct yyjson_val;

// --- Ids ---------------------------------------------------------------------------------------------
//
// rspotify's ids: the bare id, written as a JSON string, read from an id or a URI
// ("spotify:track:<id>" or "spotify/track/<id>") of the id's own type.

#define SPT_ID_TYPES(X)                                                                                                \
    X(track, "track")                                                                                                  \
    X(album, "album")                                                                                                  \
    X(artist, "artist")                                                                                                \
    X(playlist, "playlist")                                                                                            \
    X(show, "show")                                                                                                    \
    X(episode, "episode")                                                                                              \
    X(user, "user")

enum spt_id_type : uint8_t {
#define SPT_ID_TYPE_(name, word) spt_id_##name,
    SPT_ID_TYPES(SPT_ID_TYPE_)
#undef SPT_ID_TYPE_
};

#define SPT_ID_STRUCT_(name, word)                                                                                     \
    struct spt_##name##_id {                                                                                           \
        struct buf id;                                                                                                 \
    };                                                                                                                 \
    extern const struct decl_type spt_##name##_id_decl;
SPT_ID_TYPES(SPT_ID_STRUCT_)
#undef SPT_ID_STRUCT_

// The type's word in a URI ("track").
str spt_id_type_word(enum spt_id_type type);
// "spotify:<type>:<id>", appended to out.
void spt_id_uri(struct buf *out, enum spt_id_type type, str id);
// Whether id is valid for the type: ASCII letters and digits, any text for a user.
bool spt_id_is_valid(enum spt_id_type type, str id);
// rspotify's from_id_or_uri: the id in text, a URI of the type or a bare id; false when it is
// neither.
bool spt_id_parse(enum spt_id_type type, str text, str *id);
// rspotify's parse_uri: a URI's type word and id, unchecked; false when it isn't a URI of a known
// type. A URI's type is the part between "spotify:" and its last separator.
bool spt_uri_split(str uri, str *type_word, str *id);

// --- Items -------------------------------------------------------------------------------------------

// std::time::Duration as serde writes it.
#define SPT_DURATION_FIELDS(X)                                                                                         \
    X(u64, secs, "secs")                                                                                               \
    X(u32, nanos, "nanos")
DECL_RECORD(spt_duration, SPT_DURATION_FIELDS);

struct spt_duration spt_duration_from_ms(int64_t ms);
int64_t spt_duration_ms(struct spt_duration d);

#define SPT_ALBUM_TYPES(X)                                                                                             \
    X(spt_album_type_album, "album")                                                                                   \
    X(spt_album_type_single, "single")                                                                                 \
    X(spt_album_type_appears_on, "appears_on")                                                                         \
    X(spt_album_type_compilation, "compilation")
DECL_CHOICE(spt_album_type, SPT_ALBUM_TYPES);

#define SPT_ARTIST_FIELDS(X)                                                                                           \
    X(custom(spt_artist_id), id, "id")                                                                                 \
    X(string, name, "name")
DECL_RECORD(spt_artist, SPT_ARTIST_FIELDS);

#define SPT_ALBUM_FIELDS(X)                                                                                            \
    X(custom(spt_album_id), id, "id")                                                                                  \
    X(string, release_date, "release_date")                                                                            \
    X(string, name, "name")                                                                                            \
    X(list(record(spt_artist)), artists, "artists")                                                                    \
    X(opt(choice(spt_album_type)), typ, "typ")                                                                         \
    X(u64, added_at, "added_at")
DECL_RECORD(spt_album, SPT_ALBUM_FIELDS);

// added_at is the time it was added to a playlist or the library, in seconds since the epoch; serde
// skips it, so a cache file never holds it. place is where it stands in the playlist it was read from, counted with what
// isn't shown there (an episode, a local file); no file holds it either.
#define SPT_TRACK_FIELDS(X)                                                                                            \
    X(custom(spt_track_id), id, "id")                                                                                  \
    X(string, name, "name")                                                                                            \
    X(list(record(spt_artist)), artists, "artists")                                                                    \
    X(opt(record(spt_album)), album, "album")                                                                          \
    X(record(spt_duration), duration, "duration")                                                                      \
    X(bool, explicit_, "explicit")                                                                                     \
    X(u64, added_at, "added_at", .flags = DECL_SKIP)                                                                   \
    X(usize, place, "place", .flags = DECL_SKIP)
DECL_RECORD(spt_track, SPT_TRACK_FIELDS);

// A playlist's owner: serde's tuple of the display name and the user id, a two-item array.
struct spt_owner {
    struct buf name;
    struct spt_user_id id;
};
extern const struct decl_type spt_owner_decl;

// page tells one reading of its songs from the next (a move goes by the places of one); no file holds it.
#define SPT_PLAYLIST_FIELDS(X)                                                                                         \
    X(custom(spt_playlist_id), id, "id")                                                                               \
    X(bool, collaborative, "collaborative")                                                                            \
    X(string, name, "name")                                                                                            \
    X(custom(spt_owner), owner, "owner")                                                                               \
    X(string, desc, "desc")                                                                                            \
    X(usize, current_folder_id, "current_folder_id", .flags = DECL_DEFAULT)                                            \
    X(string, snapshot_id, "snapshot_id")                                                                              \
    X(u64, page, "page", .flags = DECL_SKIP)
DECL_RECORD(spt_playlist, SPT_PLAYLIST_FIELDS);

#define SPT_SHOW_FIELDS(X)                                                                                             \
    X(custom(spt_show_id), id, "id")                                                                                   \
    X(string, name, "name")
DECL_RECORD(spt_show, SPT_SHOW_FIELDS);

#define SPT_EPISODE_FIELDS(X)                                                                                          \
    X(custom(spt_episode_id), id, "id")                                                                                \
    X(string, name, "name")                                                                                            \
    X(string, description, "description")                                                                              \
    X(record(spt_duration), duration, "duration")                                                                      \
    X(opt(record(spt_show)), show, "show")                                                                             \
    X(string, release_date, "release_date")
DECL_RECORD(spt_episode, SPT_EPISODE_FIELDS);

// A folder of playlists: the folder current_id shows it, and it opens the folder target_id.
#define SPT_PLAYLIST_FOLDER_FIELDS(X)                                                                                  \
    X(string, name, "name")                                                                                            \
    X(usize, current_id, "current_id")                                                                                 \
    X(usize, target_id, "target_id")
DECL_RECORD(spt_playlist_folder, SPT_PLAYLIST_FOLDER_FIELDS);

// serde's externally tagged enums ({"Playlist": {...}}) are records of options, each left out
// when none: exactly one is some.

// A playlist or a folder.
#define SPT_PLAYLIST_FOLDER_ITEM_FIELDS(X)                                                                             \
    X(opt(record(spt_playlist)), playlist, "Playlist", .flags = DECL_OMIT_EMPTY)                                       \
    X(opt(record(spt_playlist_folder)), folder, "Folder", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_playlist_folder_item, SPT_PLAYLIST_FOLDER_ITEM_FIELDS);

// A node of the folder tree that mikez/spotify-folders writes.
struct spt_playlist_folder_node;
#define SPT_PLAYLIST_FOLDER_NODE_FIELDS(X)                                                                             \
    X(opt(string), name, "name")                                                                                       \
    X(string, node_type, "type")                                                                                       \
    X(string, uri, "uri", .flags = DECL_DEFAULT)                                                                       \
    X(list(record(spt_playlist_folder_node)), children, "children", .flags = DECL_DEFAULT)
DECL_RECORD(spt_playlist_folder_node, SPT_PLAYLIST_FOLDER_NODE_FIELDS);

#define SPT_CATEGORY_FIELDS(X)                                                                                         \
    X(string, id, "id")                                                                                                \
    X(string, name, "name")
DECL_RECORD(spt_category, SPT_CATEGORY_FIELDS);

// A list of tracks Spotify's playback doesn't name, such as the liked songs or a radio.
#define SPT_TRACKS_ID_FIELDS(X)                                                                                        \
    X(string, uri, "uri")                                                                                              \
    X(string, kind, "kind")
DECL_RECORD(spt_tracks_id, SPT_TRACKS_ID_FIELDS);

#define SPT_SEARCH_RESULTS_FIELDS(X)                                                                                   \
    X(list(record(spt_track)), tracks, "tracks")                                                                       \
    X(list(record(spt_artist)), artists, "artists")                                                                    \
    X(list(record(spt_album)), albums, "albums")                                                                       \
    X(list(record(spt_playlist)), playlists, "playlists")                                                              \
    X(list(record(spt_show)), shows, "shows")                                                                          \
    X(list(record(spt_episode)), episodes, "episodes")
DECL_RECORD(spt_search_results, SPT_SEARCH_RESULTS_FIELDS);

// --- Contexts ----------------------------------------------------------------------------------------

#define SPT_CONTEXT_KINDS(X)                                                                                           \
    X(spt_context_playlist, "Playlist")                                                                                \
    X(spt_context_album, "Album")                                                                                      \
    X(spt_context_artist, "Artist")                                                                                    \
    X(spt_context_tracks, "Tracks")                                                                                    \
    X(spt_context_show, "Show")
DECL_CHOICE(spt_context_kind, SPT_CONTEXT_KINDS);

// A context's id: a playlist's, album's, artist's or show's id, or a tracks id.
#define SPT_CONTEXT_ID_FIELDS(X)                                                                                       \
    X(opt(custom(spt_playlist_id)), playlist, "Playlist", .flags = DECL_OMIT_EMPTY)                                    \
    X(opt(custom(spt_album_id)), album, "Album", .flags = DECL_OMIT_EMPTY)                                             \
    X(opt(custom(spt_artist_id)), artist, "Artist", .flags = DECL_OMIT_EMPTY)                                          \
    X(opt(record(spt_tracks_id)), tracks, "Tracks", .flags = DECL_OMIT_EMPTY)                                          \
    X(opt(custom(spt_show_id)), show, "Show", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_context_id, SPT_CONTEXT_ID_FIELDS);

// Which one it is; a context id read with none set is a playlist's with an empty id.
enum spt_context_kind spt_context_id_kind(const struct spt_context_id *id);
// The id, or a tracks id's URI.
str spt_context_id_id(const struct spt_context_id *id);
// A context id of the kind (any but tracks) and id.
void spt_context_id_set(struct spt_context_id *out, enum spt_context_kind kind, str id, struct allocator *a);
// The context's URI: "spotify:playlist:<id>", or a tracks id's own.
void spt_context_id_uri(struct buf *out, const struct spt_context_id *id);
bool spt_context_id_eq(const struct spt_context_id *a, const struct spt_context_id *b);
void spt_context_id_copy(struct spt_context_id *out, const struct spt_context_id *id, struct allocator *a);

// A context's contents: the playlist's, album's or tracks' tracks, or the artist's top tracks,
// albums and related artists, or the show's episodes. Written (never read) as serde's untagged enum,
// by spt_context_write_json; decl_drop gives it back.
#define SPT_CONTEXT_FIELDS(X)                                                                                          \
    X(choice(spt_context_kind), kind, "kind")                                                                          \
    X(record(spt_playlist), playlist, "playlist")                                                                      \
    X(record(spt_album), album, "album")                                                                               \
    X(record(spt_artist), artist, "artist")                                                                            \
    X(record(spt_show), show, "show")                                                                                  \
    X(list(record(spt_track)), tracks, "tracks")                                                                       \
    X(list(record(spt_album)), albums, "albums")                                                                       \
    X(list(record(spt_artist)), related_artists, "related_artists")                                                    \
    X(list(record(spt_episode)), episodes, "episodes")                                                                 \
    X(string, desc, "desc")
DECL_RECORD(spt_context, SPT_CONTEXT_FIELDS);

void spt_context_write_json(const struct spt_context *c, struct decl_json_writer *w);
// Context::description: "<name> | <owner or date> | N songs | 1h 2m 3s", and the like.
void spt_context_description(struct buf *out, const struct spt_context *c);

// The lists of tracks Spotify's playback doesn't name (state/constant.rs): their URIs and kinds.
#define SPT_USER_TOP_TRACKS_URI "tracks:user-top-tracks"
#define SPT_USER_TOP_TRACKS_KIND "Top Tracks"
#define SPT_USER_RECENTLY_PLAYED_TRACKS_URI "tracks:user-recently-played-tracks"
#define SPT_USER_RECENTLY_PLAYED_TRACKS_KIND "Recently Played Tracks"
#define SPT_USER_LIKED_TRACKS_URI "tracks:user-liked-tracks"
#define SPT_USER_LIKED_TRACKS_KIND "Liked Tracks"

// A tracks context id.
void spt_context_id_set_tracks(struct spt_context_id *out, str uri, str kind, struct allocator *a);

// --- Starting a playback -----------------------------------------------------------------------------

// What a new playback plays (model.rs's Playback): a context, or a list of track and episode URIs,
// and the URI it starts at (the only offset the app gives).
#define SPT_PLAYBACK_START_FIELDS(X)                                                                                   \
    X(bool, is_uris, "is_uris")                                                                                        \
    X(record(spt_context_id), context, "context")                                                                      \
    X(list(string), uris, "uris")                                                                                      \
    X(opt(string), offset, "offset")
DECL_RECORD(spt_playback_start, SPT_PLAYBACK_START_FIELDS);

// Playback::uri_offset: the same playback starting at uri. A list of limit or more URIs is cut to
// limit of them around uri's place (or the start), so the request stays under Spotify's size.
void spt_playback_start_at(const struct spt_playback_start *p, str uri, size_t limit, struct spt_playback_start *out,
                           struct allocator *a);

// --- Item ids ----------------------------------------------------------------------------------------

#define SPT_ITEM_KINDS(X)                                                                                              \
    X(spt_item_track, "Track")                                                                                         \
    X(spt_item_album, "Album")                                                                                         \
    X(spt_item_artist, "Artist")                                                                                       \
    X(spt_item_playlist, "Playlist")                                                                                   \
    X(spt_item_show, "Show")
DECL_CHOICE(spt_item_kind, SPT_ITEM_KINDS);

#define SPT_ITEM_ID_FIELDS(X)                                                                                          \
    X(opt(custom(spt_track_id)), track, "Track", .flags = DECL_OMIT_EMPTY)                                             \
    X(opt(custom(spt_album_id)), album, "Album", .flags = DECL_OMIT_EMPTY)                                             \
    X(opt(custom(spt_artist_id)), artist, "Artist", .flags = DECL_OMIT_EMPTY)                                          \
    X(opt(custom(spt_playlist_id)), playlist, "Playlist", .flags = DECL_OMIT_EMPTY)                                    \
    X(opt(custom(spt_show_id)), show, "Show", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_item_id, SPT_ITEM_ID_FIELDS);

// --- Displays ----------------------------------------------------------------------------------------
//
// Each item's Display, as the lists show and search it, appended to out. The explicit label is
// the app's explicit_icon.

void spt_track_artists_info(struct buf *out, const struct spt_track *t);
void spt_track_album_info(struct buf *out, const struct spt_track *t);
// The name, then " <icon>" when explicit.
void spt_track_display_name(struct buf *out, const struct spt_track *t, str explicit_icon);
// "<name> • <artists> ▎ <album>"
void spt_track_display(struct buf *out, const struct spt_track *t, str explicit_icon);
// "<name> • <artists> (<year>)"
void spt_album_display(struct buf *out, const struct spt_album *a);
// The release date's year: what comes before its first '-'.
str spt_album_year(const struct spt_album *a);
// The type's word, or nothing.
str spt_album_type_word(const struct spt_album *a);
// "<name> • <owner>"
void spt_playlist_display(struct buf *out, const struct spt_playlist *p);
// "<name> • <show>", or the name.
void spt_episode_display(struct buf *out, const struct spt_episode *e);
// "<name>/"
void spt_playlist_folder_display(struct buf *out, const struct spt_playlist_folder *f);
void spt_playlist_folder_item_display(struct buf *out, const struct spt_playlist_folder_item *item);
// "1h 2m 3s", leaving out a zero hour or minute.
void spt_play_time(struct buf *out, uint64_t total_secs);

// TrackOrder::compare: <0, 0 or >0.
#define SPT_TRACK_ORDERS(X)                                                                                            \
    X(spt_track_order_added_at, "AddedAt")                                                                             \
    X(spt_track_order_track_name, "TrackName")                                                                         \
    X(spt_track_order_album, "Album")                                                                                  \
    X(spt_track_order_artists, "Artists")                                                                              \
    X(spt_track_order_duration, "Duration")
DECL_CHOICE(spt_track_order, SPT_TRACK_ORDERS);
int spt_track_compare(enum spt_track_order order, const struct spt_track *x, const struct spt_track *y);

// --- From the Web API --------------------------------------------------------------------------------
//
// rspotify's models read from Spotify's JSON, turned into the app's as model.rs's conversions do.
// Each returns false, leaving out empty, for what the Rust skipped (a track that can't be played, an
// item without an id) or JSON rspotify would have refused.

bool spt_artist_from_api(struct yyjson_val *simplified, struct spt_artist *out, struct allocator *a);
bool spt_album_from_api(struct yyjson_val *simplified, struct spt_album *out, struct allocator *a);
// A FullAlbum, or a SavedAlbum ({"added_at", "album"}) when saved is set.
bool spt_album_from_full(struct yyjson_val *full, bool saved, struct spt_album *out, struct allocator *a);
bool spt_artist_from_full(struct yyjson_val *full, struct spt_artist *out, struct allocator *a);
// A SimplifiedTrack (no album) or a FullTrack, with added_at in seconds.
bool spt_track_from_api(struct yyjson_val *track, uint64_t added_at, struct spt_track *out, struct allocator *a);
// A PlaylistItem or a SavedTrack: {"added_at", "track"} (or "item").
bool spt_track_from_item(struct yyjson_val *item, struct spt_track *out, struct allocator *a);
// A SimplifiedPlaylist, or a FullPlaylist when full is set, whose description loses its HTML.
bool spt_playlist_from_api(struct yyjson_val *playlist, bool full, struct spt_playlist *out, struct allocator *a);
bool spt_show_from_api(struct yyjson_val *show, struct spt_show *out, struct allocator *a);
// A SimplifiedEpisode, or a FullEpisode (with its show).
bool spt_episode_from_api(struct yyjson_val *episode, struct spt_episode *out, struct allocator *a);
bool spt_category_from_api(struct yyjson_val *category, struct spt_category *out, struct allocator *a);
// A playlist description without its HTML: tags dropped, entities decoded.
void spt_strip_html(struct buf *out, str html);

#endif

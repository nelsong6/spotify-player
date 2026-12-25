// The Web API calls a PC makes (client/mod.rs), through the session's relay: the requests rspotify
// sent (the relay passes them to Spotify as the session's own), and their answers read into the
// app's model. A PC signs in to nothing (kb spt-one-spotify-sign-in).
#ifndef SPT_WEB_API_H
#define SPT_WEB_API_H

#include "base.h"
#include "decl.h"
#include "library.h"
#include "model.h"
#include "player.h"
#include "relay.h"

// Lists of the model's items, as the calls give them.
#define SPT_TRACK_LIST_FIELDS(X) X(list(record(spt_track)), items, "items")
DECL_RECORD(spt_track_list, SPT_TRACK_LIST_FIELDS);
#define SPT_ALBUM_LIST_FIELDS(X) X(list(record(spt_album)), items, "items")
DECL_RECORD(spt_album_list, SPT_ALBUM_LIST_FIELDS);
#define SPT_ARTIST_LIST_FIELDS(X) X(list(record(spt_artist)), items, "items")
DECL_RECORD(spt_artist_list, SPT_ARTIST_LIST_FIELDS);
#define SPT_SHOW_LIST_FIELDS(X) X(list(record(spt_show)), items, "items")
DECL_RECORD(spt_show_list, SPT_SHOW_LIST_FIELDS);
#define SPT_CATEGORIES_FIELDS(X) X(list(record(spt_category)), items, "items")
DECL_RECORD(spt_categories, SPT_CATEGORIES_FIELDS);

// A Spotify Connect device with an id (model.rs's Device; a PC's client has no integrated one).
#define SPT_WEB_DEVICE_FIELDS(X)                                                                                       \
    X(string, id, "id")                                                                                                \
    X(string, name, "name")
DECL_RECORD(spt_web_device, SPT_WEB_DEVICE_FIELDS);
#define SPT_WEB_DEVICE_LIST_FIELDS(X) X(list(record(spt_web_device)), items, "items")
DECL_RECORD(spt_web_device_list, SPT_WEB_DEVICE_LIST_FIELDS);

struct spt_web {
    struct spt_relay *relay;
    struct allocator *a;
};

// --- Requests ----------------------------------------------------------------------------------------

// Sends method to the Web API's endpoint (after "/v1/", with its query) with a JSON body when json
// isn't nullptr, and appends the answer's body to out. A status that isn't a success fails as
// rspotify's did: "http error: status code 404 Not Found"; a request that got no answer, "http
// error: request: <why>".
STATUS enum status spt_web_call(struct spt_web *w, str method, str endpoint, const str *json, struct buf *out,
                                struct error *err);
STATUS enum status spt_web_get(struct spt_web *w, str endpoint, struct buf *out, struct error *err);

// Calls each item of every page of a paged endpoint (rspotify's Page): 50 at a time with
// market=from_token, one after another, until a page comes back short or count items are asked for (0: until a short
// page).
typedef void spt_web_item_fn(void *ctx, struct yyjson_val *item);
STATUS enum status spt_web_all_pages(struct spt_web *w, str endpoint, size_t count, spt_web_item_fn *each, void *ctx,
                                     struct error *err);

// --- The library -----------------------------------------------------------------------------------

STATUS enum status spt_web_current_user(struct spt_web *w, struct spt_user *out, struct error *err);
STATUS enum status spt_web_browse_categories(struct spt_web *w, struct spt_categories *out, struct error *err);
STATUS enum status spt_web_browse_category_playlists(struct spt_web *w, str category_id, struct spt_playlist_list *out,
                                                     struct error *err);
STATUS enum status spt_web_devices(struct spt_web *w, struct spt_web_device_list *out, struct error *err);
// The device to play on: the session's player, which has the config's device name. *found false
// when no device has it.
STATUS enum status spt_web_find_device(struct spt_web *w, str session_name, struct buf *id, bool *found,
                                       struct error *err);
STATUS enum status spt_web_saved_tracks(struct spt_web *w, struct spt_track_list *out, struct error *err);
// One page of them, from the from-th on, the newest first.
struct spt_liked_page {
    struct spt_track_list tracks;
    size_t left_out; // how many more it has: they can't be played
    size_t total;    // how many Spotify counts in all
    bool last;
};
STATUS enum status spt_web_liked_page(struct spt_web *w, size_t from, struct spt_liked_page *out, struct error *err);
// The last 50 plays' tracks, each name once.
STATUS enum status spt_web_recently_played(struct spt_web *w, struct spt_track_list *out, struct error *err);
STATUS enum status spt_web_top_tracks(struct spt_web *w, size_t limit, struct spt_track_list *out, struct error *err);
STATUS enum status spt_web_playlists(struct spt_web *w, struct spt_playlist_list *out, struct error *err);
STATUS enum status spt_web_followed_artists(struct spt_web *w, struct spt_artist_list *out, struct error *err);
STATUS enum status spt_web_saved_albums(struct spt_web *w, struct spt_album_list *out, struct error *err);
STATUS enum status spt_web_saved_shows(struct spt_web *w, struct spt_show_list *out, struct error *err);
// An artist's albums and singles, newest first, then by type when by_type is set.
STATUS enum status spt_web_artist_albums(struct spt_web *w, str artist_id, bool by_type, struct spt_album_list *out,
                                         struct error *err);
// process_artist_albums: newest first, then (by_type) albums, singles, appearances, compilations.
void spt_artist_albums_order(struct spt_album_list *albums, bool by_type);

// --- Contexts and items ----------------------------------------------------------------------------

STATUS enum status spt_web_track(struct spt_web *w, str track_id, struct spt_track *out, struct error *err);
STATUS enum status spt_web_playlist_context(struct spt_web *w, str playlist_id, struct spt_context *out,
                                            struct error *err);
STATUS enum status spt_web_album_context(struct spt_web *w, str album_id, struct spt_context *out, struct error *err);
STATUS enum status spt_web_artist_context(struct spt_web *w, str artist_id, bool by_type, struct spt_context *out,
                                          struct error *err);
STATUS enum status spt_web_show_context(struct spt_web *w, str show_id, struct spt_context *out, struct error *err);
STATUS enum status spt_web_search(struct spt_web *w, str query, struct spt_search_results *out, struct error *err);
// A random track of a playlist, in two requests for one item instead of the whole playlist: one for
// its size, then up to 5 at random offsets until one is a track.
STATUS enum status spt_web_random_playlist_track(struct spt_web *w, str playlist_id, struct spt_track *out,
                                                 struct error *err);
// The same over any way to GET an endpoint of the Web API (the session's own, as it goes on after the end).
typedef enum status spt_web_get_fn(void *ctx, str endpoint, struct buf *out, struct error *err);
STATUS enum status spt_random_playlist_track(struct allocator *a, spt_web_get_fn *get, void *ctx, str playlist_id,
                                             struct spt_track *out, struct error *err);
// Several tracks' details in one GET, which ix's own session answers from the player's metadata: "<this><id>,<id>...". A
// development-mode app is refused it by the Web API. The answer is {"tracks":[...]}, which spt_tracks_read adds to out.
#define SPT_TRACKS_AT_ONCE "tracks?ids="
void spt_tracks_read(struct yyjson_val *root, struct spt_track_list *out, struct allocator *a);
// A radio's tracks, from its seed's URI: the session's radio, its tracks asked for at once, or each alone where that is
// refused, those that fail left out, and a track seed first.
STATUS enum status spt_web_radio_tracks(struct spt_web *w, str seed_uri, struct spt_track_list *out, struct error *err);
// Puts seed first, without the same track or another release of it (its name and artists).
void spt_move_seed_track_to_front(struct spt_track_list *tracks, struct spt_track *seed);

// --- The player ------------------------------------------------------------------------------------
//
// device_id is the device to act on, or nullptr for Spotify's active one.

// Starts a playback: a context (not a tracks list, which Spotify can't play as one) or URIs, at its
// offset. spt_web_start_body: what Spotify is told of it, as JSON.
STATUS enum status spt_web_start_body(const struct spt_playback_start *p, struct buf *body, struct error *err);
STATUS enum status spt_web_start_playback(struct spt_web *w, const struct spt_playback_start *p, const str *device_id,
                                          struct error *err);
STATUS enum status spt_web_resume(struct spt_web *w, const str *device_id, struct error *err);
STATUS enum status spt_web_pause(struct spt_web *w, const str *device_id, struct error *err);
STATUS enum status spt_web_next(struct spt_web *w, const str *device_id, struct error *err);
STATUS enum status spt_web_previous(struct spt_web *w, const str *device_id, struct error *err);
STATUS enum status spt_web_seek(struct spt_web *w, int64_t position_ms, const str *device_id, struct error *err);
STATUS enum status spt_web_repeat(struct spt_web *w, enum spt_repeat_state state, const str *device_id,
                                  struct error *err);
STATUS enum status spt_web_shuffle(struct spt_web *w, bool state, const str *device_id, struct error *err);
STATUS enum status spt_web_volume(struct spt_web *w, uint8_t percent, const str *device_id, struct error *err);
STATUS enum status spt_web_add_to_queue(struct spt_web *w, str uri, const str *device_id, struct error *err);

// --- Playlists and the library ---------------------------------------------------------------------

// Adds an item to a playlist once: every copy of it removed, then it added.
// *there: the playlist has it already, and is left as it is.
STATUS enum status spt_web_playlist_add(struct spt_web *w, str playlist_id, str uri, bool *there, struct error *err);
// Removes every copy of an item from a playlist.
STATUS enum status spt_web_playlist_remove(struct spt_web *w, str playlist_id, str uri, struct error *err);
// Moves range_length items (none: one) at range_start to insert_index.
STATUS enum status spt_web_playlist_reorder(struct spt_web *w, str playlist_id, size_t insert_index, size_t range_start,
                                            const size_t *range_length, const str *snapshot_id, struct error *err);
STATUS enum status spt_web_create_playlist(struct spt_web *w, str name, bool public_, bool collaborative, str desc,
                                           struct spt_playlist *out, struct error *err);
// The library API, by an item's URI (a track, album, artist, playlist or show).
STATUS enum status spt_web_library_contains(struct spt_web *w, str uri, bool *contains, struct error *err);
STATUS enum status spt_web_library_add(struct spt_web *w, str uri, struct error *err);
STATUS enum status spt_web_library_remove(struct spt_web *w, str uri, struct error *err);

#endif

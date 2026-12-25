// A PC's client (client/mod.rs, client/handlers.rs, client/pc_side.rs): the requests the app makes,
// each handled on a worker through the session's relay, and their answers put into the state. A PC
// signs in to nothing (kb spt-one-spotify-sign-in): its playback and queue come from the session, so
// it never asks Spotify for them.
#ifndef SPT_CLIENT_H
#define SPT_CLIENT_H

#include "app_state.h"
#include "retry.h"

#include <stdatomic.h>
#include "base.h"
#include "decl.h"
#include "model.h"
#include "platform/thread.h"
#include "relay.h"
#include "screen_wire.h"
#include "web_api.h"

// --- Requests ----------------------------------------------------------------------------------------

// A request that changes the playback (PlayerRequest).
#define SPT_PLAYER_REQUEST_KINDS(X)                                                                                    \
    X(spt_player_next, "NextTrack")                                                                                    \
    X(spt_player_previous, "PreviousTrack")                                                                            \
    X(spt_player_resume, "Resume")                                                                                     \
    X(spt_player_pause, "Pause")                                                                                       \
    X(spt_player_resume_pause, "ResumePause")                                                                          \
    X(spt_player_seek, "SeekTrack")                                                                                    \
    X(spt_player_repeat, "Repeat")                                                                                     \
    X(spt_player_shuffle, "Shuffle")                                                                                   \
    X(spt_player_volume, "Volume")                                                                                     \
    X(spt_player_toggle_mute, "ToggleMute")                                                                            \
    X(spt_player_start_playback, "StartPlayback")
DECL_CHOICE(spt_player_request_kind, SPT_PLAYER_REQUEST_KINDS);

// seek_ms for a seek, volume for a volume, start and its shuffle (none: as it is) for a start.
#define SPT_PLAYER_REQUEST_FIELDS(X)                                                                                   \
    X(choice(spt_player_request_kind), kind, "kind")                                                                   \
    X(i64, seek_ms, "seek_ms", .flags = DECL_DEFAULT)                                                                  \
    X(u8, volume, "volume", .flags = DECL_DEFAULT)                                                                     \
    X(opt(record(spt_playback_start)), start, "start")                                                                 \
    X(opt(bool), shuffle, "shuffle")
DECL_RECORD(spt_player_request, SPT_PLAYER_REQUEST_FIELDS);

// A request to the client (ClientRequest).
#define SPT_CLIENT_REQUEST_KINDS(X)                                                                                    \
    X(spt_request_get_current_user, "GetCurrentUser")                                                                  \
    X(spt_request_get_browse_categories, "GetBrowseCategories")                                                        \
    X(spt_request_get_browse_category_playlists, "GetBrowseCategoryPlaylists")                                         \
    X(spt_request_refresh_library, "RefreshLibrary")                                                                   \
    X(spt_request_approve, "Approve")                                                                                  \
    X(spt_request_get_user_playlists, "GetUserPlaylists")                                                              \
    X(spt_request_get_user_saved_albums, "GetUserSavedAlbums")                                                         \
    X(spt_request_get_user_saved_shows, "GetUserSavedShows")                                                           \
    X(spt_request_get_user_followed_artists, "GetUserFollowedArtists")                                                 \
    X(spt_request_get_context, "GetContext")                                                                           \
    X(spt_request_start_random_track_radio, "StartRandomTrackRadio")                                                   \
    X(spt_request_get_current_playback, "GetCurrentPlayback")                                                          \
    X(spt_request_follow_session_playback, "FollowSessionPlayback")                                                    \
    X(spt_request_mute_pc, "MutePc")                                                                                   \
    X(spt_request_search, "Search")                                                                                    \
    X(spt_request_add_playable_to_queue, "AddPlayableToQueue")                                                         \
    X(spt_request_add_album_to_queue, "AddAlbumToQueue")                                                               \
    X(spt_request_add_playable_to_playlist, "AddPlayableToPlaylist")                                                   \
    X(spt_request_delete_track_from_playlist, "DeleteTrackFromPlaylist")                                               \
    X(spt_request_reorder_playlist_items, "ReorderPlaylistItems")                                                      \
    X(spt_request_add_to_library, "AddToLibrary")                                                                      \
    X(spt_request_delete_from_library, "DeleteFromLibrary")                                                            \
    X(spt_request_player, "Player")                                                                                    \
    X(spt_request_steer, "Steer")                                                                                      \
    X(spt_request_get_current_user_queue, "GetCurrentUserQueue")                                                       \
    X(spt_request_get_lyrics, "GetLyrics")                                                                             \
    X(spt_request_create_playlist, "CreatePlaylist")                                                                   \
    X(spt_request_show_saved_radio, "ShowSavedRadio")                                                                  \
    X(spt_request_take_session, "TakeSession")                                                                         \
    X(spt_request_keep_continue_mode, "KeepContinueMode")
DECL_CHOICE(spt_client_request_kind, SPT_CLIENT_REQUEST_KINDS);

// The kind and its fields:
// - category: GetBrowseCategoryPlaylists.
// - context: GetContext.
// - id: the playlist (StartRandomTrackRadio, AddPlayableToPlaylist, DeleteTrackFromPlaylist,
//   ReorderPlaylistItems), the album (AddAlbumToQueue) or the track (GetLyrics).
// - uri: the playable (AddPlayableToQueue, AddPlayableToPlaylist), the track
//   (DeleteTrackFromPlaylist, its id) or the PC (MutePc).
// - text: the query (Search), the playlist's name (CreatePlaylist), its description in desc, or what the session is told
//   (Steer: spt_steer's words), which the last window didn't get to.
// - flag: muted (MutePc) or public (CreatePlaylist); collab (CreatePlaylist).
// - insert_index, range_start, range_length, snapshot_id: ReorderPlaylistItems, by the tracks' places in the playlist
//   (spt_track's) on that page of it (spt_playlist's), which has moved them already.
// - item: AddToLibrary's item, as a context of its kind (a track in tracks, a playlist, album,
//   artist or show in its field); item_id: DeleteFromLibrary's.
// - player: Player's request; playback: FollowSessionPlayback's, and progress_ahead_ms how far a
//   playing one's progress has moved on since the session read it (follow_playback).
#define SPT_CLIENT_REQUEST_FIELDS(X)                                                                                   \
    X(choice(spt_client_request_kind), kind, "kind")                                                                   \
    X(opt(record(spt_category)), category, "category")                                                                 \
    X(opt(record(spt_context_id)), context, "context")                                                                 \
    X(string, id, "id", .flags = DECL_DEFAULT)                                                                         \
    X(string, uri, "uri", .flags = DECL_DEFAULT)                                                                       \
    X(string, text, "text", .flags = DECL_DEFAULT)                                                                     \
    X(string, desc, "desc", .flags = DECL_DEFAULT)                                                                     \
    X(bool, flag, "flag", .flags = DECL_DEFAULT)                                                                       \
    X(bool, collab, "collab", .flags = DECL_DEFAULT)                                                                   \
    X(usize, insert_index, "insert_index", .flags = DECL_DEFAULT)                                                      \
    X(u64, page, "page", .flags = DECL_DEFAULT)                                                                        \
    X(usize, range_start, "range_start", .flags = DECL_DEFAULT)                                                        \
    X(opt(usize), range_length, "range_length")                                                                        \
    X(opt(string), snapshot_id, "snapshot_id")                                                                         \
    X(opt(record(spt_context)), item, "item")                                                                          \
    X(opt(record(spt_item_id)), item_id, "item_id")                                                                    \
    X(opt(record(spt_player_request)), player, "player")                                                               \
    X(opt(record(spt_session_playback)), playback, "playback")                                                         \
    X(i64, progress_ahead_ms, "progress_ahead_ms", .flags = DECL_DEFAULT)                                              \
    X(u64, number, "number", .flags = DECL_SKIP) // its id in the state's requests, once it is taken up
DECL_RECORD(spt_client_request, SPT_CLIENT_REQUEST_FIELDS);

// What the request does, as the screen names it ("skip to the next song"), for one a person asked
// for; empty for the app's own background reads.
str spt_client_request_action(const struct spt_client_request *r);

// --- The client --------------------------------------------------------------------------------------

struct spt_last_follow; // asks.h's

// The last session as every PC has it (last_session.h), as this one uses it: read, and told what was changed here. Each may
// wait for the backend's answer, so a worker calls it. All nullptr: none (a test).
struct spt_client_keep {
    void *ctx;
    // The record into *out (*found: there is one).
    enum status (*read)(void *ctx, struct spt_saved_session *out, bool *found, struct allocator *a,
                        struct error *err);
    enum status (*radio)(void *ctx, const struct spt_saved_radio *radio, struct error *err);
    enum status (*mode)(void *ctx, enum spt_continue_mode mode, struct error *err);
};

// What goes through in the order it was asked for: what the player is told (play, pause, next, louder), songs and albums
// for the queue, and moves and deletes in the playlists, each kind with one worker of its own.
enum : size_t { spt_lane_player, spt_lane_queue, spt_lane_playlists, spt_lane_count };
struct spt_client_lane {
    struct spt_client *client;
    struct platform_queue *queue; // struct spt_client_request *
    struct platform_thread *worker;
};

struct spt_client {
    struct allocator *a;
    struct spt_client_keep keep; // ix's own session's: none while the session is the cluster's
    struct platform_mutex keep_lock; // guards keep_follow
    struct spt_last_follow *keep_follow; // the record's (spt_client_keep_watch), a worker's to set; nullptr: none
    struct spt_state *state;
    struct spt_relay relay;
    struct spt_web web;
    // The workers taking requests from the queue (Rust spawns a task a request).
    struct platform_queue *queue; // struct spt_client_request *
    struct platform_thread **workers;
    size_t worker_count;
    struct spt_client_lane lanes[spt_lane_count];
    atomic_uint_least64_t pages; // the playlists' pages read so far
    // The requests sent that change something (a play, an add, a delete) and aren't done: an end waits for them.
    atomic_uint changing;
    struct retry_ready *changed; // told as one is done
    atomic_bool stopping; // the end has begun: one that fails from then on stays in the state's changes
    // The page-change watcher's memory (PlayerEventHandlerState).
    uint64_t last_get_context_ms;
    bool library_loaded;
    // The liked tracks while they are read, page after page: a like or an unlike of here meanwhile changes these too,
    // so the next page begins where they end. Under the state's lock.
    struct spt_track_list *liked;
};

// A PC's client for the state, its relay at cast_server's host.
void spt_client_init(struct spt_client *c, struct spt_state *state, struct allocator *a);
// A client on a relay at base (tests).
void spt_client_init_at(struct spt_client *c, struct spt_state *state, str base, struct allocator *a);
// A client of ix's own session (spt_cast_session_ix), or a test's.
void spt_client_init_own(struct spt_client *c, struct spt_state *state, struct spt_cast_session session,
                         struct allocator *a);
// Tells the client of each change to the last session from now on (spt_request_take_session), until it is dropped: the
// next radio the session goes on to, or what another PC set. Whoever asks takes the session as it is now itself.
STATUS enum status spt_client_keep_watch(struct spt_client *c, struct error *err);
// Stops the workers (spt_client_stop) and lets go of the client.
void spt_client_drop(struct spt_client *c);

// Handles a request now, on the calling thread (AppClient::handle_request).
STATUS enum status spt_client_handle(struct spt_client *c, const struct spt_client_request *r, struct error *err);

// Handles a player request against the buffered playback (handle_player_request): *playback is
// changed in place, and *has false afterwards when the request started a playback (Spotify's
// playback is then what counts). Fails "no playback found" when it needs one and has none.
STATUS enum status spt_client_handle_player(struct spt_client *c, const struct spt_player_request *r, bool *has,
                                            struct spt_playback_metadata *playback, struct error *err);

// The request loop (start_client_handler): workers handle each request sent, tracking it in the
// state's requests, and a failed one a person asked for shows "Couldn't <action>: <why>" for 15 s.
STATUS enum status spt_client_start(struct spt_client *c, size_t workers, struct error *err);
// Sends a request to the workers, taking what *r owns.
void spt_client_send(struct spt_client *c, struct spt_client_request *r);
// Ends the loop. What he asked for last (a pause, a song added) gets CLIENT_LAST_CHANGES_MS to go through; what is
// then still waiting for the session, a page's load or a try to reach it, is given up, so an end never waits on it.
void spt_client_stop(struct spt_client *c);

// The page-change watcher's step (handle_page_change_event), run before the screen is drawn: a context page's id
// follows what it shows, a radio page's tracks are put back from the saved session, the library loads
// the first time it's seen once settled (and the visualization is off), and the lyrics page follows
// the song playing. Whatever the page shows and isn't here (never asked for, as after a restart; past its hour, and
// shown until the new one comes; or failed, half a minute ago) is asked for. When to run it again, if nothing changes
// before (UINT64_MAX: not at all).
uint64_t spt_client_page_events(struct spt_client *c, bool settled, bool visualization_shown, uint64_t now_ms);

// --- Radios --------------------------------------------------------------------------------------------

// Opens a radio's page filled with tracks (taking what the array's items own), recording it in the
// session as the radio about to play.
void spt_show_radio_page(struct spt_state *s, str seed_uri, str seed_name, struct spt_track *tracks, size_t count,
                         bool has_source, str source_playlist);
// Takes in the previous run's radio, when its session was one, and opens its page while nothing has
// been opened here or come from the session. Reads the session file, on the NAS for a PC whose
// settings say so, with the lock not held: a worker's, never the screen's thread.
void spt_show_saved_radio_page(struct spt_state *s);
// Takes in the last session as the house's record has it: what it plays, its continue mode and its radio, whose
// tracks its page shows. A window on the page of the radio before moves on to the new one's. opening, as the app
// starts: its page is opened, while nothing has been opened here or come from the session. A worker's, never the
// screen's thread.
STATUS enum status spt_client_take_session(struct spt_client *c, bool opening, struct error *err);

#endif

// The last playback, saved so a restart picks up where it left off (state/session.rs):
// last_session.json in the cache folder, or the session_file the settings name. Several instances may
// share the file; each takes in what another wrote.
#ifndef SPT_SESSION_H
#define SPT_SESSION_H

#include "base.h"
#include "decl.h"
#include "model.h"

// What plays when the playback runs out.
#define SPT_CONTINUE_MODES(X)                                                                                          \
    X(spt_continue_playlist_radio, "PlaylistRadio")                                                                    \
    X(spt_continue_song_radio, "SongRadio")                                                                            \
    X(spt_continue_stop, "Stop")
DECL_CHOICE(spt_continue_mode, SPT_CONTINUE_MODES);

// Playlist radio, then song radio, then stop, then playlist radio.
enum spt_continue_mode spt_continue_next(enum spt_continue_mode mode);
// "playlist radio", "song radio" or "stop".
str spt_continue_label(enum spt_continue_mode mode);

// The radio page shown for the playback, and the playlist it was made from.
#define SPT_SAVED_RADIO_FIELDS(X)                                                                                      \
    X(string, uri, "uri")                                                                                              \
    X(string, kind, "kind")                                                                                            \
    X(list(record(spt_track)), tracks, "tracks")                                                                       \
    X(opt(string), source_playlist, "source_playlist")
DECL_RECORD(spt_saved_radio, SPT_SAVED_RADIO_FIELDS);

// The playback started from a context (context_uri) or from tracks (uris), its radio page, the item
// playing when last saved and where in it.
#define SPT_SAVED_SESSION_FIELDS(X)                                                                                    \
    X(opt(string), context_uri, "context_uri")                                                                         \
    X(list(string), uris, "uris")                                                                                      \
    X(opt(record(spt_saved_radio)), radio, "radio")                                                                    \
    X(opt(string), current_uri, "current_uri")                                                                         \
    X(i64, progress_ms, "progress_ms")                                                                                 \
    X(choice(spt_continue_mode), continue_mode, "continue_mode", .flags = DECL_DEFAULT)
DECL_RECORD(spt_saved_session, SPT_SAVED_SESSION_FIELDS);

bool spt_saved_session_is_empty(const struct spt_saved_session *s);
// Whether a playback of the context (or none) and track is this session's: its context, or one of
// its tracks.
bool spt_saved_session_holds(const struct spt_saved_session *s, bool has_context, str context_uri, str track_uri);

// The session being recorded, and the file it goes to.
struct spt_session_state {
    struct allocator *a;
    struct buf path; // empty: none, as ix's own session is in the house's record (last_session.h)
    struct spt_saved_session session;
    // When it was last written, on the monotonic clock, and whether it has been.
    bool saved;
    uint64_t last_saved_ms;
    // The file's modified time when this instance last wrote or read it.
    bool seen;
    int64_t seen_secs;
    uint32_t seen_ns;
};

// The session file's path: session_file when it is set, else last_session.json in the cache folder.
void spt_session_path(struct buf *out, str session_file, str cache_folder);
void spt_session_state_init(struct spt_session_state *s, str path, struct allocator *a);
void spt_session_state_drop(struct spt_session_state *s);

// The session saved by the previous run, or false when there is none, it is empty, or it can't be
// read (a problem then says so).
bool spt_session_load(str path, struct spt_saved_session *out, struct allocator *a);

// A new playback started. A radio page recorded just before stays when the playback is its tracks.
void spt_session_record_start(struct spt_session_state *s, const struct spt_playback_start *playback);
// The radio page about to play, taking what tracks owns.
void spt_session_record_radio(struct spt_session_state *s, str uri, str kind, struct spt_track *tracks, size_t count,
                              bool has_source, str source_playlist);
void spt_session_cycle_continue_mode(struct spt_session_state *s);
// Takes in the file when another instance wrote it since this one last did.
void spt_session_sync(struct spt_session_state *s);
// Whether the radio's tracks are the URIs of a playback of tracks, in order.
bool spt_saved_radio_is(const struct spt_saved_radio *radio, const struct buf *uris, size_t count);
// A radio page's name, from its seed: "radio:<uri>" and "<name> Radio" (radio_id).
void spt_radio_id(struct buf *uri, struct buf *kind, str seed_uri, str seed_name, struct allocator *a);

#endif

// The last session (state/session.rs, SES-1020's P12b) as a record in spotify-player's database
// (gen/history/records.proto, spotify-player.last-session, keyed "last") in place of last_session.json on the NAS: what
// the session plays and where it is in it. It is shared data, not ix/save's, so the PC the backend gives the session to
// reads what the one before it wrote, and resumes there: the same track, position and state.
//
// Who writes it: whoever starts a playback (asks.h's record_start, P13's PCs through the session) and the PC the session
// runs on as its player plays (record_place). The edits are plain functions on the record, made where the database is
// (src/backend.c), so of two at once neither is lost.
#ifndef SPT_LAST_SESSION_H
#define SPT_LAST_SESSION_H

#include "base.h"
#include "history.h"
#include "librespot.h"
#include "session.h"

#include "history/types.h"

// The one session there is.
#define SPT_LAST_SESSION_KEY "last"

// --- The edits, on a record read (found: there was one); true when they changed it, to be put

// SessionState::record_start: a new playback, from a context (is_tracks false) or from tracks. The continue mode is
// kept, and the radio page too when the tracks are its tracks, in order; nothing plays in it yet. The strings are
// borrowed: the record is put before they go.
struct spt_last_start {
    bool is_tracks;
    str context_uri;
    const str *uris;
    size_t uri_count;
    // The radio page the tracks are, when the one who starts it made it; nullptr: the one kept, if it is its tracks.
    struct spt_rec_saved_radio *radio;
};
bool spt_last_session_edit_start(struct spt_rec_last_session *s, const struct spt_last_start *start);

// SessionState::record_progress: the item playing on the session's player, the place in it and whether it plays,
// recorded when the playback is the session's (one of its tracks, or any item of its context). Nothing to record
// when there is no session (not found) or nothing changed. current_uri is borrowed.
struct spt_last_place {
    str current_uri;
    int64_t progress_ms;
    enum spt_rec_session_state state;
};
bool spt_last_session_edit_place(struct spt_rec_last_session *s, bool found, const struct spt_last_place *place);

// Whether a song is where it was left. One loaded to stay paused stands at its packet's start, a blink before: that is no
// new place, or with each release of ix it would be a little nearer to the song's start.
bool spt_last_place_stands(enum spt_rec_session_state state, int64_t progress_ms, const struct spt_last_place *place);

// Whether a place pc tells isn't the session's any more: the job is holder's. A PC that slept as it played wakes with its
// session still there, and tells where it stopped before it hears that another plays on. holder is "" while no PC has it,
// and its own while the one that hands it over stops.
bool spt_last_place_gone(str pc, str holder);

// Whether a player event says where the session is (*place, current_uri borrowed from the event): playing, paused,
// played out (ended) or seeked (state: the one given, as a seek doesn't change it).
bool spt_last_place_of(const struct librespot_player_event *e, enum spt_rec_session_state now, struct buf *uri,
                       struct spt_last_place *place);

// Where a song last recorded at last is since_ms later: further on in it while it plays, else where it was.
struct spt_last_place spt_last_place_later(const struct spt_last_place *last, uint64_t since_ms);
// Where a song that was cut short then stands, as when another device takes over: paused, or the next session, hours
// later, would play it by itself.
struct spt_last_place spt_last_place_cut(const struct spt_last_place *last, uint64_t since_ms);

// --- What the history and the play report say of a play (history.rs's describe, play_report's context)

// SavedSession::holds: whether the item is the session's (one of its tracks, or any item of its context).
bool spt_last_session_holds(const struct spt_rec_last_session *s, str current_uri);

// The session's continue mode as history.rs labels it: "playlist radio", "song radio" or "stop".
str spt_last_continue_label(str continue_mode);
// The record's context (when it holds a context: what the playback plays from), its continue mode, and its radio
// page with the track's place in it, into describe; its strings the record's.
void spt_last_session_describe(const struct spt_rec_last_session *s, str track_uri,
                               struct spt_history_describe *describe);

// --- The resume

// What the new holder asks Spirc to load (its strings the record's): the context or the tracks, at the item and
// place recorded, playing unless it was paused; *then_next when its song had played out, so the next one plays.
// False: nothing to resume (no context and no tracks).
bool spt_last_session_resume(const struct spt_rec_last_session *s, struct librespot_load_request *out,
                             bool *then_next);
// What the player had beside the record, into that load (its strings on's), when it is of the same playback: the queue,
// shuffle and repeat. The player's song goes before a record whose own had played out: it is told as the song changes,
// the record once the new one plays. A record of yet another song is newer than what was kept, as where a PC went
// without a word: the queue goes on from there. The state of the song that load begins with.
enum spt_rec_session_state spt_last_session_plays_on(const struct spt_rec_last_session *s,
                                                     const struct spt_rec_kept_playback *on,
                                                     struct librespot_load_request *load, bool *then_next);

// --- The radio page and the continue mode, as a PC sets them and shows them (state/session.rs's record_radio and
// cycle_continue_mode)

// A radio page made for tracks a PC started: kept when the playback is its tracks, in order.
bool spt_last_session_edit_radio(struct spt_rec_last_session *s, bool found, struct spt_rec_saved_radio *radio);
bool spt_last_session_edit_mode(struct spt_rec_last_session *s, enum spt_continue_mode mode);
enum spt_continue_mode spt_last_continue_mode(str continue_mode);
// radio as the record keeps it, its lists in arena and its strings radio's own.
struct spt_rec_saved_radio *spt_last_radio_of(const struct spt_saved_radio *radio, struct allocator *arena);
// The record's playback, radio page and continue mode, as a PC keeps them (session.h).
void spt_last_session_saved(const struct spt_rec_last_session *s, struct spt_saved_session *out, struct allocator *a);
// The playlist the playback came from, which the next radio's seed is picked from: its radio's, or the one it plays;
// empty: none (source_playlist).
str spt_last_session_source(const struct spt_rec_last_session *s);

#endif

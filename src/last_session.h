// The last session (state/session.rs, SES-1020's P12b) as a record on the house's log (gen/history/records.proto,
// spotify-player.last-session, keyed "last") in place of last_session.json on the NAS: what the session plays and
// where it is in it. It is shared data, not ix/save's, so the PC that takes the session's lease reads what the one
// before it wrote, and resumes there: the same track, position and state.
//
// Who writes it: whoever starts a playback (record_start, P13's PCs through the session) and the PC holding the
// lease as its player plays (record_place). The edits are plain functions on the record, so the house's simulation
// applies them on a member's node as the real host does through spt_rec_last_session_update.
#ifndef SPT_LAST_SESSION_H
#define SPT_LAST_SESSION_H

#include "base.h"
#include "history.h"
#include "house.h"
#include "librespot.h"
#include "session.h"

#include "history/records.h"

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

// Whether a player event says where the session is (*place, current_uri borrowed from the event): playing, paused,
// played out (ended) or seeked (state: the one given, as a seek doesn't change it).
bool spt_last_place_of(const struct librespot_player_event *e, enum spt_rec_session_state now, struct buf *uri,
                       struct spt_last_place *place);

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

// --- Over the house's real host, waiting (not from the house's own thread)

STATUS enum status spt_last_session_record_start(struct house_host *h, struct allocator *a,
                                                 const struct spt_last_start *start, struct error *err);
STATUS enum status spt_last_session_record_place(struct house_host *h, struct allocator *a,
                                                 const struct spt_last_place *place, struct error *err);
STATUS enum status spt_last_session_record_radio(struct house_host *h, struct allocator *a,
                                                 const struct spt_saved_radio *radio, struct error *err);
STATUS enum status spt_last_session_record_mode(struct house_host *h, struct allocator *a, enum spt_continue_mode mode,
                                                struct error *err);

#endif

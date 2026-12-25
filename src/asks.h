// spotify-player's database (the play history, the last session, the shared screen, the kept playlists' marks), asked (gen/history/calls.proto) over spotify-player's line
// (spotify_player.h's spt_line_set): from any PC, on any thread but the house's own. Each waits for its answer; stop,
// which may be nullptr, ends that at once, as a failure.
#ifndef SPT_ASKS_H
#define SPT_ASKS_H

#include "base.h"
#include "last_session.h"

#include <retry.h>
#include <wad_born.h>

#include "history/types.h"

// The last session, from a, for lang_clear; *found false, and *out empty, when there is none.
STATUS enum status spt_last_session_read(struct allocator *a, struct spt_rec_last_session *out, bool *found,
                                         struct retry_stop *stop, struct error *err);
STATUS enum status spt_last_session_record_start(const struct spt_last_start *start, struct retry_stop *stop,
                                                 struct error *err);
STATUS enum status spt_last_session_record_place(const struct spt_last_place *place, struct retry_stop *stop,
                                                 struct error *err);
STATUS enum status spt_last_session_record_radio(const struct spt_saved_radio *radio, struct retry_stop *stop,
                                                 struct error *err);
STATUS enum status spt_last_session_record_mode(enum spt_continue_mode mode, struct retry_stop *stop, struct error *err);

// The last session as it changes, whichever PC changes it: told as there is a newer one to take, on a thread of its own,
// which takes nothing itself. Until spt_last_session_follow_end, after which told isn't called; not on that thread.
struct spt_last_follow;
STATUS enum status spt_last_session_follow(void (*told)(void *ctx), void *ctx, struct spt_last_follow **out,
                                           struct error *err);
// The newest it was told of, as spt_last_session_read gives it: asked for when that was taken already, or f is nullptr.
STATUS enum status spt_last_session_take(struct spt_last_follow *f, struct allocator *a, struct spt_rec_last_session *out,
                                         bool *found, struct retry_stop *stop, struct error *err);
void spt_last_session_follow_end(struct spt_last_follow *f); // nullptr does nothing

// The shared screen as it was last kept, and the PC in control of it, each appended: nothing when none was.
STATUS enum status spt_screen_read(struct buf *screen_json, struct buf *controller, struct retry_stop *stop,
                                   struct error *err);
STATUS enum status spt_screen_record(str screen_json, str controller, struct retry_stop *stop, struct error *err);

// What the session takes along beside what it plays (gen/history/records.proto's Carried), from a, for lang_clear;
// *found false, and *out empty, when none was kept yet.
STATUS enum status spt_carried_read(struct allocator *a, struct spt_rec_carried *out, bool *found, struct retry_stop *stop,
                                    struct error *err);
STATUS enum status spt_carried_record(const struct spt_rec_carried *carried, struct retry_stop *stop, struct error *err);

// How far a kept playlist is kept, from a, for lang_clear; empty when it never was.
STATUS enum status spt_playlist_read(struct allocator *a, str id, struct spt_rec_kept_playlist *out,
                                     struct retry_stop *stop, struct error *err);
STATUS enum status spt_playlist_record(str id, const struct spt_rec_kept_playlist *kept, struct retry_stop *stop,
                                       struct error *err);

// The PC the backend has given the session to, appended: nothing when none has it. For a PC that has no copy of the
// backend's (src/cast.c).
STATUS enum status spt_where_plays_ask(struct buf *pc, struct retry_stop *stop, struct error *err);
// The play as it is now, a new one when key is empty: key is then the one it was given.
STATUS enum status spt_play_keep(struct buf *key, const struct spt_rec_play *play, struct retry_stop *stop,
                                 struct error *err);
// Every play, the newest first, added to out: its strings are from a, an arena.
struct spt_plays {
    struct spt_rec_play_row *items;
    size_t len, cap;
};
STATUS enum status spt_plays_read(struct allocator *a, struct spt_plays *out, struct retry_stop *stop, struct error *err);
// Deletes the play at key for good, or every play of its song; *plays says how many went.
STATUS enum status spt_play_forget(str key, bool song, size_t *plays, struct retry_stop *stop, struct error *err);
// Rows from before, as many calls as they need; *put says how many there were none of.
STATUS enum status spt_bring_ask(const struct spt_rec_play_at *plays, size_t count,
                                 const struct spt_rec_last_session *last, size_t *put, struct error *err);

// What a release brought from outside, a piece of it (calls.proto's BringOutside). out is alloc_heap's, for lang_clear.
struct spt_rec_bring_outside_ask;
struct spt_rec_brought_outside;
STATUS enum status spt_outside_ask(const struct spt_rec_bring_outside_ask *ask, struct spt_rec_brought_outside *out,
                                   struct error *err);
// born.c: spt_session_born without the sign-ins, which need this PC's secrets.
STATUS enum status spt_born_records(str born, struct wad_born_came *came, struct error *err);

#endif

// The play history's and the last session's database, asked (gen/history/calls.proto) over spotify-player's line
// (spotify_player.h's spt_line_set): from any PC, on any thread but the house's own. Each waits for its answer; stop,
// which may be nullptr, ends that at once, as a failure.
#ifndef SPT_ASKS_H
#define SPT_ASKS_H

#include "base.h"
#include "last_session.h"

#include <retry.h>

#include "history/types.h"

// The last session, from a, for lang_clear; *found false, and *out empty, when there is none.
STATUS enum status spt_last_session_read(struct allocator *a, struct spt_rec_last_session *out, bool *found,
                                         struct retry_stop *stop, struct error *err);
STATUS enum status spt_last_session_record_start(const struct spt_last_start *start, struct retry_stop *stop,
                                                 struct error *err);
STATUS enum status spt_last_session_record_place(const struct spt_last_place *place, struct retry_stop *stop,
                                                 struct error *err);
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

#endif

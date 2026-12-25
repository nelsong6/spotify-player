// When the music session may be stopped for another PC or another release (SES-1020; Nelson's, of spt's session: a new
// release never interrupts what plays, and takes over at the next song change or at a pause). While a song plays, the
// backend's job says "not yet" to being given to another PC (ix/house's may_end), and the session's World says that a
// restart would take a song (language's lang_world_busy: status.json's busy), so a release and ix's own move wait.
//
// Both only wait while they look, and one song follows another at once: so for SPT_NOT_YET_BETWEEN_MS from a song's
// start nothing is said, which is when a release takes over. Not in its first SPT_NOT_YET_HEARD_MS, as what the PCs
// hear is so far behind (SPT_CAST_BUFFER_MS, less the tenth of a second a stop takes): the end of the song before
// would be cut off. And a song's end alone isn't such a moment for as long, unless none follows: the PC or release
// that takes over is to begin with the next one, not to load the one that is over. A song longer than
// HOUSE_JOB_NOT_YET_MS may be stopped after that, and plays on where it was: a release gives up waiting after ten
// minutes. The first half second holds for a release alone: a move to another PC may still cut what is unheard of
// the song before.
//
// Every time is on platform_timer_ms(), or a test's own clock.
#ifndef SPT_NOT_YET_H
#define SPT_NOT_YET_H

#include "base.h"
#include "language.h"
#include "librespot.h"
#include "platform/thread.h"

// genesis looks at status.json twice a second.
#define SPT_NOT_YET_BETWEEN_MS 3000U
#define SPT_NOT_YET_HEARD_MS 500U

// What one player plays.
struct spt_not_yet_song {
    bool plays;
    uint64_t id;         // of the song it plays, or played last
    uint64_t since_ms;   // since when it plays without a pause
    uint64_t changed_ms; // when it last paused, or a song ended or began; 0: never
    uint64_t over_ms;    // when the one it plays played out, while the next may follow; 0: it hasn't
};

struct spt_not_yet {
    struct platform_mutex lock;
    struct spt_not_yet_song radio, along; // the session's own player, and the one playing along with a followed device
    struct lang_world *world;             // who is told that a song plays; nullptr: nobody
    bool said;                            // that one does
};

void spt_not_yet_init(struct spt_not_yet *n, struct lang_world *world);
// An event of the session's own player.
void spt_not_yet_event(struct spt_not_yet *n, const struct librespot_player_event *e, uint64_t now_ms);
// The player playing along: a song loaded (another, whatever it was), playing or paused; played or paused in it.
void spt_not_yet_along_loads(struct spt_not_yet *n, bool plays, uint64_t now_ms);
void spt_not_yet_along(struct spt_not_yet *n, bool plays, uint64_t now_ms);
// The session stopped: nothing plays.
void spt_not_yet_over(struct spt_not_yet *n, uint64_t now_ms);
// The job's answer, asked since asked_ms: nothing plays, or it paused or changed the song since.
bool spt_not_yet_may_end(struct spt_not_yet *n, uint64_t asked_ms);
// Tells the World as of now, from one thread at a time: when to look again (retry_no_limit: once something changed).
uint64_t spt_not_yet_tell(struct spt_not_yet *n, uint64_t now_ms);

#endif

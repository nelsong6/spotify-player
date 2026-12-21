// The kept playlists (keeper.rs, SES-1020's P14): the session keeps them in step with what has been played from them,
// so playing one from its top always picks up where it was left. Each pass removes the songs Spotify's listening
// history shows were played from a kept playlist, and, for the one the radio is on, the songs before the radio's; a
// radio playlist is then refilled with radios seeded by random songs of its source playlist. The radio's song itself is
// never removed: where the radio is comes from the last session, not from Spotify. A pass asks Spotify for nothing
// unless a kept playlist has moved on: the radio's, or the one Spotify is seen playing elsewhere (a phone).
//
// How far each is kept is a record on the house (spotify-player.kept-playlist, once keeper.json), so the PC that takes
// the session's lease goes on from there.
#ifndef SPT_KEEPER_H
#define SPT_KEEPER_H

#include "base.h"
#include "last_session.h"
#include "web_api.h"

// How long after a pass the next one looks.
#define SPT_KEEPER_EVERY_MS ((uint64_t)10 * 60 * 1000)

struct spt_kept_playlist {
    str id;         // the playlist
    str radio_from; // for a radio: the playlist whose random songs seed the radios that refill it; else empty
    size_t buffer;  // for a radio: how many songs to keep ahead
};
// Nelson's (the Rust release's spt-app.toml): spt radio, refilled from ambient electronic, and Bike.
extern const struct spt_kept_playlist spt_kept_playlists[2];

// Who it asks: the session's run, or a test.
struct spt_keeper_from {
    struct allocator *a;
    struct house_host *host; // whose last session says where the radio is, and whose records say how far each is kept
    void *ctx;
    // The Web API, waiting out its rate limit.
    enum status (*web)(void *ctx, str method, str endpoint, bool has_body, str body, struct buf *out,
                       struct error *err);
    // The ids of the radio a song seeds, a JSON array.
    enum status (*radio)(void *ctx, str seed_uri, struct buf *out, struct error *err);
    // What Spotify plays elsewhere when the session follows it, appended: what it plays from, and the song. False: it
    // doesn't follow, or Spotify doesn't say from what.
    bool (*followed)(void *ctx, struct buf *context_uri, struct buf *song_uri);
    bool (*over)(void *ctx); // the session stops here
};

// played_songs, items' own marks: of a kept playlist's items, in order, those plays show played after after_ms (none:
// all of them), and those before current, which backs up the history that has the last 50 plays alone. current (empty:
// the radio isn't on it) stays, played in part or not: it's where the radio is.
struct spt_keeper_play {
    int64_t at_ms;
    str uri;
};
void spt_keeper_played(const str *items, size_t count, const struct spt_keeper_play *plays, size_t play_count,
                       const int64_t *after_ms, str current, bool *played);

// One pass over the kept playlists. Fails naming each that couldn't be kept; the others are.
STATUS enum status spt_keeper_pass(const struct spt_keeper_from *f, const struct spt_kept_playlist *kept, size_t count,
                                   struct error *err);

#endif

// The next radio when the playback runs out, as the continue mode says (client/session_side.rs's continue_after_end,
// with client/mod.rs's start_random_track_radio, start_track_radio and radio_tracks as the session runs them;
// SES-1020's P14). The PC the session is on does it, whichever PCs have a window open: it records the radio
// it starts in the last session, where every PC's window reads it.
#ifndef SPT_RADIO_NEXT_H
#define SPT_RADIO_NEXT_H

#include "base.h"
#include "last_session.h"
#include "web_api.h"

// How long after a song's end the player has to have gone on by itself.
#define SPT_NEXT_AFTER_MS ((uint64_t)3000)

enum spt_next_now : uint8_t {
    spt_next_silent,  // nothing plays or loads
    spt_next_playing, // something does: it went on, or somebody started something
    spt_next_over,    // the session stops here
};

// Who it asks: the session's run, or a test.
struct spt_next_from {
    struct allocator *a;
    struct retry_stop *stop; // ends its waits for the last session's record; nullptr: none
    void *ctx;
    enum spt_next_now (*now)(void *ctx);
    // The Web API, waiting out its rate limit; songs' details as librespot_tracks_web_json gives them; the ids of the radio
    // a song or playlist seeds, a JSON array.
    spt_web_get_fn *web;
    enum status (*songs)(void *ctx, const struct librespot_spotify_uri *songs, size_t count, struct buf *out,
                         struct error *err);
    enum status (*radio)(void *ctx, str seed_uri, struct buf *out, struct error *err);
    enum status (*load)(void *ctx, const struct librespot_load_request *load, struct error *err);
};

// ended_uri's song was the last one, and SPT_NEXT_AFTER_MS have passed since: the next radio, seeded by a random song
// of the playlist it all came from or by the song that ended, recorded and loaded, playing. Nothing when the continue
// mode is Stop, or when it isn't silent any more. Fails with why the radio stopped.
STATUS enum status spt_next_radio(const struct spt_next_from *f, str ended_uri, struct error *err);

#endif

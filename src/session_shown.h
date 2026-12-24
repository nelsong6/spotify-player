// What the PCs are shown of the session's playback (screen/session.rs's snapshot): the song on the session's own
// player, what Spotify plays while the session follows it, or where the session left off. The PCs read it as
// rspotify's CurrentPlaybackContext, so nothing here is asked of Spotify but a song's details, once for each song
// shown, and the queue.
#ifndef SPT_SESSION_SHOWN_H
#define SPT_SESSION_SHOWN_H

#include "base.h"
#include "librespot.h"

// What the session's own player says of itself, as its events tell it.
struct spt_shown {
    struct buf track_uri; // empty: nothing is loaded
    bool is_playing;
    int64_t position_ms, at_ms; // the position as of at_ms (ms since 1970)
    bool shuffle, repeat_context, repeat_track;
};
void spt_shown_init(struct spt_shown *s, struct allocator *a);
void spt_shown_drop(struct spt_shown *s);
// A player event taken in at now (ms since 1970); whether what the PCs are shown changes.
bool spt_shown_told(struct spt_shown *s, const struct librespot_player_event *e, int64_t now);

// A playback the PCs can show. The strings are borrowed.
struct spt_shown_playback {
    str item_json;   // the song, as the Web API's track (or episode)
    str context_uri; // empty: none
    str device_id;   // empty: none
    str device_name;
    int64_t progress_ms;
    bool has_volume;
    uint32_t volume_percent;
    bool is_playing;
    bool shuffle, repeat_context, repeat_track;
};
// It as rspotify's CurrentPlaybackContext, at now, appended to out.
void spt_shown_playback_write(const struct spt_shown_playback *p, int64_t now, struct buf *out);

// The volume (0 to LIBRESPOT_MAX_VOLUME) in percent, as Spotify gives a device's.
uint32_t spt_shown_volume_percent(uint16_t volume);

// The Web API's endpoint for a URI's details ("tracks/<id>", "episodes/<id>"); false for any other URI.
bool spt_shown_endpoint(str uri, struct buf *out);

// Spotify's JSON on one line, appended to out, without the lists of markets each track carries (nothing here reads
// them, and a queue's are most of its bytes). Fails on what isn't JSON.
STATUS enum status spt_shown_compact(str json, struct buf *out, struct allocator *a, struct error *err);

#endif

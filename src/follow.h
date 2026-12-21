// Drive and follow (spotify-player 0.25.8's follow.rs, SES-1020's P12b). The session drives Spotify: the radio, its
// place. When a PC asks (`F`), or when something else plays on the session's own speaker (a Jam), the session
// follows: the PCs show what Spotify plays, and the radio stays where it was. Spotify pushes its Connect cluster to
// the session's dealer, so following costs no requests. While following another device, a second player plays along
// with it, so the PCs can play it aloud.
//
// The decisions are plain functions on struct spt_follow and struct spt_along; the session app (session_app.c) feeds
// them the cluster's updates (librespot_cluster_read) and does what they say.
#ifndef SPT_FOLLOW_H
#define SPT_FOLLOW_H

#include "base.h"
#include "librespot.h"

#include "last_session.h"

// A device's position as Spotify passes it on: the position as of a moment, and the song's length.
struct spt_follow_report {
    int64_t position_ms, at, duration_ms;
};

// What Spotify plays on the device driving it (Remote): its strings in its own bufs.
struct spt_remote {
    struct buf device, context_uri, track_uri;
    int64_t position_ms, at_ms; // the position as of at_ms, in ms since 1970
    bool is_playing;
    bool has_volume;
    uint32_t volume; // in percent
    // The device's last report, as Spotify passed it on.
    int64_t reported_position_ms, reported_at;
};

// What Spotify says plays on its active device (Seen).
enum spt_seen : uint8_t {
    spt_seen_radio,                   // the radio, on our speaker: the session drives
    spt_seen_other_on_our_speaker,    // something else playing on our speaker, such as a Jam
    spt_seen_leftover_on_our_speaker, // Spotify's own leftover on our speaker, paused
    spt_seen_elsewhere,               // another device, playing or paused
};

// Whether the session follows, from whether it did and what Spotify now says plays. Another device starts nothing:
// the radio moves only by a deliberate act (`F`).
bool spt_follows(bool following, enum spt_seen seen);

// Where the followed device is in its song at now: a report is taken as of its own moment when that is at most 5 s
// before now, else as of now (a phone's moment may be minutes stale); an update with no new report leaves the count
// running from last (nullptr: none). Never past the song's end.
int64_t spt_follow_position(const struct spt_remote *last, str track_uri, const struct spt_follow_report *reported,
                            bool is_playing, int64_t now);

struct spt_follow {
    struct allocator *a;
    bool following;  // the session follows Spotify rather than driving it
    bool has_remote; // what Spotify last said it plays
    struct spt_remote remote;
};

void spt_follow_init(struct spt_follow *f, struct allocator *a);
void spt_follow_drop(struct spt_follow *f);
// follow::start: follow on purpose, until the session drives again.
void spt_follow_start(struct spt_follow *f);
// follow.rs's handle: a cluster that says what plays (plays: librespot_cluster_read's), seen against the session's
// device name and its last session (nullptr: none). True when the session follows Spotify playing inside the radio,
// so the radio's place moves on with it: *place (its uri the remote's) is what to record.
bool spt_follow_handle(struct spt_follow *f, const struct librespot_cluster_view *v, str own_name,
                       const struct spt_rec_last_session *saved, int64_t now, struct spt_last_place *place);

// --- Playing along (play_along)

// What the player playing along was last set to.
struct spt_along {
    bool active;
    struct buf track_uri;
    int64_t position_ms, at_ms;
    bool is_playing;
};

// What to do to the player playing along now.
struct spt_along_do {
    bool stop;
    bool load; // track_uri from position_ms, playing or not
    str track_uri;
    bool seek; // to position_ms (drifted more than 3 s)
    uint32_t position_ms;
    bool play, pause;
};

void spt_along_init(struct spt_along *a, struct allocator *alloc);
void spt_along_drop(struct spt_along *a);
// One step of play_along at now, as the followed device stands (f): stopped when the session doesn't follow another
// device, loaded at its song and place when it changed songs, else seeked when it drifted and played or paused as it
// does. out's track_uri is a's.
void spt_along_step(struct spt_along *a, const struct spt_follow *f, str own_name, int64_t now,
                    struct spt_along_do *out);
// radio_started: the radio's own player started, which stops playing along at once.
void spt_along_stopped(struct spt_along *a);

#endif

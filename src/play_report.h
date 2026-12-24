// The session's plays reported to Spotify (play_report.rs), so they show in the account's listening history, which
// the kept playlists read: librespot doesn't send these itself; the events and their fields are the ones
// librespot-java sends to hm://event-service/v1/events.
#ifndef SPT_PLAY_REPORT_H
#define SPT_PLAY_REPORT_H

#include "base.h"
#include "librespot.h"

// A skipped song counts as played after this long, as in Spotify's apps.
enum : uint64_t { spt_play_report_min_played_ms = 30000 };

// Where an event goes: one line of tab-separated fields, sent as the session's Mercury POST (spt_play_report_post).
struct spt_play_report_send {
    void *ctx;
    STATUS enum status (*send)(void *ctx, str event, struct error *err);
};

// The song playing and how long it has played, and the events' sequence.
struct spt_play_report {
    struct allocator *a;
    struct spt_play_report_send send;
    struct buf device_id;
    uint64_t (*now_ms)(void); // what played is counted on: platform_timer_ms, or a test's
    int64_t (*unix_ms)(void); // the wall clock: platform_unix_ms, or a test's
    bool listening;
    struct librespot_spotify_uri track;
    int64_t started_at_ms;
    uint32_t duration_ms;
    uint64_t played_ms;
    bool playing;
    uint64_t playing_since;
    uint32_t sequence;
};

void spt_play_report_init(struct spt_play_report *r, struct allocator *a, str device_id,
                          struct spt_play_report_send send);
void spt_play_report_drop(struct spt_play_report *r);
// PlayReporter::handle: a player event, context_uri what the playback plays from. A song is reported as it ends
// (trackdone), as the next one plays (fwdbtn) or as the player stops (endplay), the last two only once it has
// played spt_play_report_min_played_ms; an episode never is. A report that fails is said in the log.
void spt_play_report_handle(struct spt_play_report *r, const struct librespot_player_event *e, str context_uri);

// send_event: the event as a Mercury request with POST (the event service takes no other), its header's
// Accept-Language and X-ClientTimeStamp, over the session; its answer waited for limit_ms at most.
struct spt_play_report_post {
    struct librespot_session *session;
    uint64_t limit_ms;
    struct allocator *a;
};
STATUS enum status spt_play_report_post(void *ctx, str event, struct error *err);

#endif

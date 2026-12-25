// The OS's media controls (media_control.rs): the media keys and the OS's now-playing panel,
// through platform's (SMTC on Windows, MPRIS on Linux), when the settings' enable_media_control says so.
//
// Not as the Rust: what plays is given to the OS from the app's watch step, at most once a second and
// only while it plays or changed, rather than from a thread that slept a second; Windows' window and
// its messages are platform's.
#ifndef SPT_MEDIA_H
#define SPT_MEDIA_H

#include "base.h"
#include "client.h"
#include "platform/media.h"
#include "player.h"

struct spt_media {
    struct allocator *a;
    struct spt_client *client;
    struct platform_media *controls;
    struct buf info;     // the "name/album" last given (prev_info)
    uint64_t given_ms;   // the monotonic clock when the playing state was last given
    bool given;
};

// The request an event asks for, as start_event_watcher's attach sent it; false for one it ignores
// (stop, seek, raise and quit, and a URI it can't play).
bool spt_media_request(const struct platform_media_event *e, struct spt_client_request *out, struct allocator *a);

// What the panel shows of the playback's item, false for one it shows nothing of
// (update_control_metadata): out's strs are the item's, artist's and cover's. info is "name/album"
// (or "name/show"), what says the item changed.
bool spt_media_metadata(const struct spt_playback *p, struct buf *info, struct buf *artist, struct buf *cover,
                        struct platform_media_metadata *out);

// Opens the OS's controls, which send their requests to the client; bus_address is empty but in a
// test (platform_media_config's). False with err when the OS has none to give.
STATUS enum status spt_media_open(struct spt_media *m, struct spt_client *client, str bus_address,
                                  struct allocator *a, struct error *err);
// Gives the OS what plays, under the state's lock; at most once a second. When to again, if nothing changes before
// (UINT64_MAX: not at all).
uint64_t spt_media_update(struct spt_media *m, const struct spt_player_state *p, uint64_t now_ms);
void spt_media_close(struct spt_media *m);

#endif

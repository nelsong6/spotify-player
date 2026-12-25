// The app's state, which the UI, the client's requests and the session's pushes share (state/mod.rs's
// State): the UI, the player, the data, the saved session and the requests being handled. One lock
// guards all of it, taken for each read or change and never held over a request to the relay.
#ifndef SPT_APP_STATE_H
#define SPT_APP_STATE_H

#include "base.h"
#include "config.h"
#include "library.h"
#include "changes.h"
#include "loads.h"
#include "platform/thread.h"
#include "player.h"
#include "requests.h"
#include "session.h"
#include "ui_state.h"

// What the rest of the world hears from the state: each a callback with its ctx, or nullptr.
struct spt_state_hooks {
    // The playback was set, and whether it plays (a waiting release hears of a stop or pause).
    void (*playback_set)(void *ctx, bool playing);
    // The session follows something playing elsewhere (cast::set_following).
    void (*following)(void *ctx, bool following);
    void *ctx;
};

struct spt_state {
    struct allocator *a;
    const struct spt_configs *configs;
    struct platform_mutex lock;
    struct spt_ui_state ui;
    struct spt_player_state player;
    struct spt_app_data data;
    struct spt_session_state session;
    struct spt_request_tracker requests;
    struct spt_loads loads; // what the pages wait for, under a lock of its own
    struct spt_changes changes; // what he asked for that isn't done, under a lock of its own
    struct spt_state_hooks hooks;
    bool screen_came; // the session's screen has been shown here
};

// A PC's state: the UI, an empty player, the library from the cache folder, and the session file
// configs name. configs outlives it.
void spt_state_init(struct spt_state *s, const struct spt_configs *configs, struct allocator *a);
void spt_state_drop(struct spt_state *s);

void spt_state_lock(struct spt_state *s);
// The window is drawn again (drawn.h), unless the state was only read: spt_state_unlock_read.
void spt_state_unlock(struct spt_state *s);
void spt_state_unlock_read(struct spt_state *s);

// Called, under the lock, wherever the playback is set (State::playback_set).
void spt_state_playback_set(struct spt_state *s);

#endif

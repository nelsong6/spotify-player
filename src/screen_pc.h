// A PC's side of the shared screen (screen/pc.rs): it follows the session's screen while another PC
// is in control, and sends its own while in control. With the session out of reach, the PC is its
// own screen. The session's playback and the PCs playing its audio come with it.
#ifndef SPT_SCREEN_PC_H
#define SPT_SCREEN_PC_H

#include "app_state.h"
#include "base.h"
#include "cast.h"
#include "client.h"
#include "decl.h"
#include "platform/thread.h"
#include "retry.h"
#include "problem.h"
#include "screen_wire.h"

// The PCs playing the session's audio.
#define SPT_PC_LIST_FIELDS(X) X(list(record(spt_pc)), items, "items")
DECL_RECORD(spt_pc_list, SPT_PC_LIST_FIELDS);

// What the link asks of the rest of the world: each a callback with its ctx, or nullptr.
struct spt_screen_hooks {
    // Mute or unmute this PC's own audio (cast::set_muted).
    void (*mute_here)(void *ctx, bool muted);
    void *ctx;
};

struct spt_screen_link {
    struct allocator *a;
    struct spt_state *state;
    struct spt_client *client;
    struct spt_screen_hooks hooks;
    struct spt_cast_session session; // the PCs' link, and where the session runs
    struct retry_stop *asks;         // where the follower asks for the session's PC
    struct buf pc;     // this PC as the link names it, so a window restarted by an update keeps control
    // Guards everything below.
    struct platform_mutex lock;
    struct buf holder; // the PC last asked for the screen, the follower's to change
    bool connected;
    bool in_control;
    bool take_due; // this PC took control, and the session hasn't been told yet
    // Whether this PC knows what it shows: the session's screen arrived, or the session is out of
    // reach and the PC is its own screen.
    bool settled;
    bool calling; // the follower is in call, the screen's
    struct authclient_link_call call;
    // Whether the session's screen has come since this window opened, and whether he went to another page before.
    bool heard, went;
    struct spt_pc_list pcs;
    struct spt_problems problems; // what's wrong on the session, as it last said while connected
    bool stopping;
    struct retry_ready *stopped; // told when stopping is set (ix/retry's)
    // The threads, and the wake that sends the screen after a key press.
    struct platform_queue *wake; // bool
    struct platform_thread *follower;
    struct platform_thread *sender;
};

// A link to the session as this ix reaches it (spt_cast_session_ix), as this PC.
void spt_screen_init(struct spt_screen_link *l, struct spt_state *state, struct spt_client *client,
                     struct allocator *a);
// A link to session, as pc (tests).
void spt_screen_init_at(struct spt_screen_link *l, struct spt_state *state, struct spt_client *client,
                        struct spt_cast_session session, str pc, struct allocator *a);
// Asks for the screen in the background, again every 2 s once it ends, and sends the screen while in control.
STATUS enum status spt_screen_start(struct spt_screen_link *l, struct error *err);
// Stops the threads and lets go of the link.
void spt_screen_drop(struct spt_screen_link *l);

bool spt_screen_is_settled(struct spt_screen_link *l);
// Whether another PC is in control, so this one only shows the screen.
bool spt_screen_is_locked(struct spt_screen_link *l);
// What's wrong on the session, as it last said while connected, copied into out.
void spt_screen_session_problems(struct spt_screen_link *l, struct spt_problems *out, struct allocator *a);
// The PCs playing the session's audio, copied into out.
void spt_screen_pcs(struct spt_screen_link *l, struct spt_pc_list *out, struct allocator *a);

// Have the session follow Spotify instead of driving it.
void spt_screen_follow_spotify(struct spt_screen_link *l);
// Make this PC the one in control.
void spt_screen_take_control(struct spt_screen_link *l);
// He went to another page here.
void spt_screen_went(struct spt_screen_link *l);
// Send the screen now, after a key press may have changed it.
void spt_screen_changed(struct spt_screen_link *l);
// Mute or unmute a PC: this one directly, another through the session's relay.
void spt_screen_set_muted(struct spt_screen_link *l, const struct spt_pc *pc, bool muted);

// Which PCs play the session here, set for every PC at once, in the order the PC list shows them.
enum spt_screen_group : uint8_t {
    spt_group_everywhere,
    spt_group_nowhere,
    spt_group_only_here,
    spt_group_all_but_here,
};
#define SPT_SCREEN_GROUP_COUNT 4
// "play here on every PC", ...
str spt_screen_group_label(enum spt_screen_group g);
// Turns play here on or off for every PC playing the session, as g says.
void spt_screen_set_group(struct spt_screen_link *l, enum spt_screen_group g);

// The session's playback as a FollowSessionPlayback request (follow_playback), at now_unix_ms: a
// playing one's progress moved on by the time since the session read it. False when the JSON isn't
// a SessionPlayback.
bool spt_screen_follow_request(str playback_json, int64_t now_unix_ms, struct spt_client_request *out,
                               struct allocator *a);

#endif

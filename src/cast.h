// The home cast, on a PC (cast/mod.rs): spt attaches to the session on the home cluster, receives
// its audio from the Snapcast server there, and plays it in step with every other PC that has spt
// open. The visualization is fed from what plays here, also when this PC is muted.
#ifndef SPT_CAST_H
#define SPT_CAST_H

#include "cast_output.h"
#include "config.h"
#include "platform/ipc.h"
#include "session_where.h"

#include <retry.h>

// Snapcast's port for audio clients, unless cast_server names another.
#define SPT_CAST_STREAM_PORT ((uint16_t)1704)

// What the cast calls back with, from its own threads.
struct spt_cast_hooks {
    // What the default output played, for the visualization; nullptr for no visualization.
    void (*vis_push)(void *ctx, uint32_t rate, const float *samples, size_t len);
    // Nothing has played for a moment: the visualization settles.
    void (*vis_stop)(void *ctx);
    void *ctx;
};

// How one of this PC's audio outputs plays the session.
enum spt_cast_output_choice : uint8_t {
    // Windows' default output, which always plays it
    spt_cast_output_default,
    // Chosen to play it too
    spt_cast_output_on,
    spt_cast_output_off,
};

// The cast, from spt_cast_init until spt_cast_drop. It stays where it was made: its threads hold it.
struct spt_cast {
    struct allocator *a;
    // ix's own session (spt_cast_init_own): the stream is a call over the PCs' link, and neither server nor writer is used.
    bool own;
    struct spt_cast_session session;
    struct authclient_link_call *call; // the stream's, while it is made, and the PC it went to: writer_lock's
    struct buf holder;
    struct retry_stop *asks; // where it asks for the session's PC
    struct buf server;
    struct buf state_folder;
    struct buf host;
    struct buf version;
    struct spt_cast_devices devices;
    struct spt_cast_hooks hooks;
    struct spt_cast_mute mute;
    struct spt_cast_clock clock;
    struct spt_cast_feed feed;
    struct platform_queue *changes; // of struct spt_cast_event, for the outputs thread
    struct platform_queue *played;  // of struct spt_cast_played, for the visualization; nullptr for none
    // The connection's writing side, when connected; every write holds the lock.
    struct platform_mutex writer_lock;
    bool has_writer;
    struct platform_stream writer;
    struct platform_mutex chosen_lock;
    struct platform_buf_list chosen;
    struct platform_mutex default_lock;
    struct buf default_output;
    bool has_default_output;
    struct spt_cast_outputs outputs;
    // Ending: the threads' waits end at once (stopped is told of both, ix/retry's).
    struct platform_mutex stop_lock;
    struct retry_ready *stopped;
    bool stopping;
    bool connection_ended; // this connection's, for its time sync
    atomic_uint_least16_t next_id;
    struct platform_thread *output_thread;
    struct platform_thread *connection_thread;
    struct platform_thread *vis_thread;
};

// The cast to configs' cast_server, keeping its choices in spt_cli_state_folder. version goes to the
// cast server in the hello.
void spt_cast_init(struct spt_cast *c, const struct spt_configs *configs, str version, struct spt_cast_hooks hooks,
                   struct allocator *a);
// The same, with every outside part named: the server, the choices' folder, this PC's name and its
// audio outputs (a test's).
void spt_cast_init_at(struct spt_cast *c, str server, str state_folder, str host, str version,
                      struct spt_cast_devices devices, struct spt_cast_hooks hooks, struct allocator *a);
// The same from ix's own session.
void spt_cast_init_own(struct spt_cast *c, struct spt_cast_session session, str state_folder, str host, str version,
                       struct spt_cast_devices devices, struct spt_cast_hooks hooks, struct allocator *a);
// Attaches to the session: connects to the cast server and plays its audio, in the background.
STATUS enum status spt_cast_start(struct spt_cast *c, struct error *err);
// Ends the threads and lets everything go.
void spt_cast_drop(struct spt_cast *c);

// Whether this PC plays the session's audio aloud (rather than only showing it).
bool spt_cast_is_listening(struct spt_cast *c);
// Switches between playing the session aloud here and only showing it. The session pauses when no
// PC is left playing it aloud. While the session follows something playing elsewhere, this
// switches playing that here.
void spt_cast_toggle_listening(struct spt_cast *c);
// The names of this PC's audio outputs, appended to out.
void spt_cast_output_names(struct spt_cast *c, struct platform_buf_list *out);
enum spt_cast_output_choice spt_cast_output_choice(struct spt_cast *c, str name);
// Switches an output other than the default between playing the session and not; this PC
// remembers the choice.
void spt_cast_toggle_output(struct spt_cast *c, str name);
// Quitting: turns play here off on the way out, so the session knows this PC left rather than
// dropped its connection. This PC's own choice is kept for its next start.
void spt_cast_leave(struct spt_cast *c);
// Mutes or unmutes this PC.
void spt_cast_set_muted(struct spt_cast *c, bool muted);
// Whether the session follows something playing elsewhere; that plays silently here until asked
// for, each time following starts.
void spt_cast_set_following(struct spt_cast *c, bool following);

// The hooks the screen and the state call, with the cast as ctx.
void spt_cast_mute_hook(void *ctx, bool muted);
void spt_cast_following_hook(void *ctx, bool following);

#endif

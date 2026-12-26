// The sound card side of the home cast (cast/output.rs). It plays on the system's default output
// and on any other outputs chosen on this PC, each in step with the stream. It reopens on the
// default device when its own goes away (unplugged, dropped off USB), moves to the new default when
// the system's default output changes, and picks up a chosen output when it appears (a TV switched
// on). The sound card says how long until what it is given reaches the speaker, which is what keeps
// the PCs, and a PC's outputs, in step.
//
// The outputs are open only while the session sends audio. An open output plays silence when there
// is none, and Windows counts an open stream on some sound cards (Realtek's) as audio playing,
// which keeps the PC from sleeping; so after SPT_CAST_IDLE_MS without audio they close, and the
// next audio opens them again.
#ifndef SPT_CAST_OUTPUT_H
#define SPT_CAST_OUTPUT_H

#include "base.h"
#include "cast_sync.h"
#include "cast_wire.h"
#include "platform/text.h"
#include "platform/thread.h"

#include <stdatomic.h>

// The stream is always stereo; the session's player makes nothing else.
#define SPT_CAST_CHANNELS ((size_t)2)
// How long the outputs stay open with no audio arriving (the session paused): longer than the gap
// between songs, so they close only when the music stops.
#define SPT_CAST_IDLE_MS ((uint64_t)10000)
// How long to wait between attempts to open an output that failed to open.
#define SPT_CAST_REOPEN_MS ((uint64_t)2000)

// --- Devices --------------------------------------------------------------------------------------------
//
// The outputs as the OS has them (cast_os.c), or a test's.

// What an open output asks of its owner, from its own audio thread: fill frames * channels
// interleaved samples, which reach the speaker dac microseconds from now; and that the device went
// away.
struct spt_cast_render {
    void (*fill)(void *ctx, float *out, size_t frames, size_t channels, int64_t dac);
    void (*lost)(void *ctx);
    void *ctx;
};

// What the devices tell the outputs: the default output changed, or a device came, went, or was
// switched on or off.
struct spt_cast_device_notice {
    void (*changed)(void *ctx, bool default_changed);
    void *ctx;
};

struct spt_cast_devices {
    // The default output's name, appended to out; false when there is none.
    bool (*default_name)(void *ctx, struct buf *out);
    // The outputs' names, in the OS's order, appended to out.
    STATUS enum status (*names)(void *ctx, struct platform_buf_list *out, struct error *err);
    // Opens the output of that name (the default output when is_default), not yet playing: its rate
    // and channels, and a handle for start and close. err says why it won't.
    STATUS enum status (*open)(void *ctx, str name, bool is_default, void **output, uint32_t *rate,
                               size_t *channels, struct error *err);
    // Starts it playing through render.
    STATUS enum status (*start)(void *ctx, void *output, struct spt_cast_render render, struct error *err);
    // Stops it and lets it go; render is never called again.
    void (*close)(void *ctx, void *output);
    // Tells notice of changes until unwatch; a handle, or nullptr when the OS wouldn't (logged).
    void *(*watch)(void *ctx, struct spt_cast_device_notice notice);
    void (*unwatch)(void *ctx, void *watch);
    void *ctx;
};

// --- The feed -------------------------------------------------------------------------------------------

// What the network thread and one output's audio thread share.
struct spt_cast_shared {
    struct platform_mutex lock;
    struct spt_cast_stream stream;
    bool has_input;
    struct spt_cast_format input;
    uint32_t out_rate;
    bool has_resampler;
    struct spt_cast_resampler resampler;
    int64_t buffer;
    float volume; // what the stream is played at (the feed's)
    // Reused between chunks.
    struct spt_cast_samples decoded;
};

// A chunk not yet due at the speaker, for an output that opens after it arrived.
struct spt_cast_recent {
    int64_t start;
    struct buf pcm;
};

// What the outputs thread hears.
enum spt_cast_event_kind : uint8_t {
    // The device of an open output went away.
    spt_cast_event_lost,
    spt_cast_event_default_changed,
    // A device was added or removed, or switched on or off.
    spt_cast_event_devices_changed,
    // The outputs chosen to play besides the default, by name.
    spt_cast_event_chosen,
    // Audio arrived after the outputs closed for want of it.
    spt_cast_event_audio,
};

// An event owns its name and names; the receiver drops it.
struct spt_cast_event {
    enum spt_cast_event_kind kind;
    struct buf name;
    struct platform_buf_list names;
};

void spt_cast_event_drop(struct spt_cast_event *e);

// The stream as the network thread receives it, passed on to every output playing it.
struct spt_cast_feed {
    struct allocator *a;
    struct platform_mutex lock;
    bool has_input;
    struct spt_cast_format input;
    int64_t buffer;
    float volume; // what the stream is played at; 1 while its session has said none, and turns it down itself
    struct spt_cast_shared **outputs;
    size_t output_count;
    size_t output_cap;
    struct spt_cast_recent *recent; // oldest first
    size_t recent_count;
    size_t recent_cap;
    int64_t end; // the server time what it was given ends at: what comes again of it is passed over
    bool has_last_chunk;
    uint64_t last_chunk_ms; // platform_timer_ms's clock, or a test's
    // Set when the outputs close for want of audio; the next chunk wakes the outputs thread.
    bool closed;
    struct platform_queue *events; // of struct spt_cast_event; the feed holds a reference
};

void spt_cast_feed_init(struct spt_cast_feed *f, struct platform_queue *events, struct allocator *a);
void spt_cast_feed_drop(struct spt_cast_feed *f);
void spt_cast_feed_set_input(struct spt_cast_feed *f, struct spt_cast_format format);
void spt_cast_feed_set_buffer(struct spt_cast_feed *f, int64_t buffer);
// The session's volume, as a factor, for all that is played from now on, until the feed is cleared for another call.
void spt_cast_feed_set_volume(struct spt_cast_feed *f, float volume);
void spt_cast_feed_clear(struct spt_cast_feed *f);
// Queues a chunk of 16-bit PCM recorded at server time start; now_ms is platform_timer_ms's clock.
void spt_cast_feed_push_chunk(struct spt_cast_feed *f, int64_t start, str pcm, int64_t server_now, uint64_t now_ms);
// A chunk came that can't be played yet, as the session's clock isn't known: the outputs open for the next.
void spt_cast_feed_comes(struct spt_cast_feed *f, uint64_t now_ms);
// Whether some of what it was given is still to be played.
bool spt_cast_feed_plays(struct spt_cast_feed *f, int64_t server_now);
// How long until the outputs should close for want of audio; false when they should now, which
// also arms the wake-up on the next chunk.
bool spt_cast_feed_until_idle(struct spt_cast_feed *f, uint64_t now_ms, uint64_t *left_ms);
// A new output's copy of the stream, at its rate; spt_cast_shared_free gives it back.
struct spt_cast_shared *spt_cast_feed_output(struct spt_cast_feed *f, uint32_t out_rate);
void spt_cast_shared_free(struct spt_cast_shared *s, struct allocator *a);
// Starts feeding an output, with the chunks that arrived before it opened and are still to play, so
// it starts in time with the rest. has_server_now is false while the clock isn't synced.
void spt_cast_feed_attach(struct spt_cast_feed *f, struct spt_cast_shared *s, bool has_server_now,
                          int64_t server_now);
void spt_cast_feed_detach(struct spt_cast_feed *f, struct spt_cast_shared *s);

// --- The outputs ----------------------------------------------------------------------------------------

// Samples the default output played, for the visualization.
struct spt_cast_played {
    uint32_t rate;
    float *samples; // owned, from the outputs' allocator
    size_t len;
};

// What the outputs thread runs with. The pointers outlive it.
struct spt_cast_outputs {
    struct allocator *a;
    struct spt_cast_devices devices;
    struct spt_cast_feed *feed;
    struct spt_cast_clock *clock;
    const atomic_bool *muted; // whether this PC's output is silent, as the cast server records it
    // Its own clock, in microseconds (spt_cast_now_us), for the server's time now.
    int64_t (*now_us)(void);
    // Gets what the default output plays, at most 64 waiting; nullptr for none.
    struct platform_queue *played;
    // Changes, from the devices and the cast; closing it ends the thread.
    struct platform_queue *changes;
    // Kept at the default output's name.
    struct platform_mutex *default_lock;
    struct buf *default_output;
    bool *has_default_output;
    struct platform_buf_list chosen; // the thread's own while it runs; its owner drops it after
    uint64_t woke_ms;                // and when it woke last: what it opens says how long that took
};

// Plays the stream on the default output and the chosen ones until changes is closed, with the
// outputs open only while audio arrives. Only the default output feeds the visualization.
void spt_cast_outputs_run(struct spt_cast_outputs *o);

#endif

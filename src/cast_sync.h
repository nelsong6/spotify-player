// The home cast's timing (cast/clock.rs, resample.rs and stream.rs): this PC's offset from the cast
// server's clock, the stream's rate turned into the output's, and the received chunks played at
// their time. Times are microseconds; the callers pass this PC's clock, so the tests can too.
#ifndef SPT_CAST_SYNC_H
#define SPT_CAST_SYNC_H

#include "base.h"
#include "platform/thread.h"

// Interleaved samples, owned.
struct spt_cast_samples {
    struct allocator *a;
    float *items;
    size_t len;
    size_t cap;
};

void spt_cast_samples_init(struct spt_cast_samples *s, struct allocator *a);
void spt_cast_samples_drop(struct spt_cast_samples *s);
void spt_cast_samples_put(struct spt_cast_samples *s, const float *v, size_t n);
// n zeros on the end.
void spt_cast_samples_grow(struct spt_cast_samples *s, size_t n);
// Drops the first n.
void spt_cast_samples_drain(struct spt_cast_samples *s, size_t n);

// --- The clock (clock.rs) ------------------------------------------------------------------------------
//
// The offset measured the way snapclient does: half the difference of the two one-way latencies
// of a time request, taken as the median of the last 200 so that a delayed packet doesn't move it.

#define SPT_CAST_CLOCK_SAMPLES ((size_t)200)

struct spt_cast_clock {
    struct platform_mutex lock;
    int64_t diffs[SPT_CAST_CLOCK_SAMPLES]; // a ring, oldest at first
    size_t first;
    size_t len;
    int64_t median;
    bool has_last;
    int64_t last_us; // when the last sample came, on this PC's clock
};

void spt_cast_clock_init(struct spt_cast_clock *c);
void spt_cast_clock_finish(struct spt_cast_clock *c);
// A time response: c2s is the latency the server measured, s2c the one measured here (this PC's
// receive time minus the server's send time). now_us is this PC's clock.
void spt_cast_clock_add(struct spt_cast_clock *c, int64_t c2s, int64_t s2c, int64_t now_us);
// Whether any time response has come in.
bool spt_cast_clock_is_synced(struct spt_cast_clock *c);
// The server's clock when this PC's reads now_us.
int64_t spt_cast_clock_server_now(struct spt_cast_clock *c, int64_t now_us);
void spt_cast_clock_reset(struct spt_cast_clock *c);

// --- The resampler (resample.rs) -----------------------------------------------------------------------
//
// Windows' shared-mode output only takes the device's own rate (often 48 kHz) while Spotify's audio
// is 44.1 kHz. Each output sample is a 4-point Hermite interpolation of the input.

struct spt_cast_resampler {
    size_t channels;
    // Input frames per output frame.
    double step;
    // Interleaved input not yet used up, starting one frame before the one at pos.
    struct spt_cast_samples pending;
    // Position of the next output frame, in input frames from the start of pending.
    double pos;
};

void spt_cast_resampler_init(struct spt_cast_resampler *r, size_t channels, uint32_t in_rate, uint32_t out_rate,
                             struct allocator *a);
void spt_cast_resampler_drop(struct spt_cast_resampler *r);
// Where the next output frame sits against the next input frame passed in, in input frames;
// negative when it comes from input already passed in.
double spt_cast_resampler_next_offset(const struct spt_cast_resampler *r);
// Resamples n interleaved input samples, appending to out. Output is continuous across calls.
void spt_cast_resampler_process(struct spt_cast_resampler *r, const float *input, size_t n,
                                struct spt_cast_samples *out);

// --- The stream (stream.rs) ----------------------------------------------------------------------------
//
// snapclient's Stream::getPlayerChunk. A chunk recorded at server time t reaches the speaker at
// t + buffer. A sample's "age" is how late it is against that. Large errors are fixed at once by
// skipping audio or playing silence (hard sync). Small ones are fixed by dropping or repeating one
// frame every so often (soft sync), which absorbs the drift between the session's clock and the
// sound card's.

#define SPT_CAST_MEDIANS_MAX ((size_t)500)

// The last size values, for their median.
struct spt_cast_medians {
    size_t size;
    int64_t values[SPT_CAST_MEDIANS_MAX]; // a ring, oldest at first
    size_t first;
    size_t len;
};

struct spt_cast_chunk {
    int64_t start;                  // server time of the chunk's first frame
    struct spt_cast_samples samples; // at the output rate
    size_t read;                    // frames already played
};

struct spt_cast_stream {
    struct allocator *a;
    uint32_t rate;
    size_t channels;
    struct spt_cast_chunk *chunks; // oldest first
    size_t chunk_count;
    size_t chunk_cap;
    // How far behind the server's recording the speakers play.
    int64_t buffer;
    bool hard_sync;
    struct spt_cast_medians long_ages, short_ages, mini_ages;
    int64_t long_median;
    int64_t short_median;
    // Frames played since the medians were last refreshed.
    size_t since_stats;
    // Every this many frames, one frame is dropped (positive) or repeated (negative); 0 for none.
    int64_t correct_after;
    int64_t since_correction;
    struct spt_cast_samples scratch;
    uint32_t hard_syncs;
};

void spt_cast_stream_init(struct spt_cast_stream *s, uint32_t rate, size_t channels, struct allocator *a);
void spt_cast_stream_drop(struct spt_cast_stream *s);
void spt_cast_stream_set_buffer(struct spt_cast_stream *s, int64_t buffer);
// Drops everything queued, for a new stream.
void spt_cast_stream_clear(struct spt_cast_stream *s);
// Queues samples recorded at server time start, taking them (samples is left empty). What is queued from that time on
// goes: the session has cut it off. None: only that.
void spt_cast_stream_push(struct spt_cast_stream *s, int64_t start, struct spt_cast_samples *samples,
                          int64_t server_now);
// Fills out (n interleaved samples) with what should reach the speaker dac microseconds from now,
// when the server's clock reads server_now. Whether any of it is audio rather than silence.
bool spt_cast_stream_fill(struct spt_cast_stream *s, float *out, size_t n, int64_t server_now, int64_t dac);

#endif

// The home cast's timing (cast/clock.rs, resample.rs and stream.rs).
#include "cast_sync.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// Clock samples older than this describe a connection that was lost; they are thrown away.
#define SYNC_STALE_AFTER_US ((int64_t)60000000)
// Soft sync starts when the short median is this late or early.
#define SYNC_CORRECTION_BEGIN ((int64_t)100)
// Chunks this much older than the buffer are no use and are dropped on arrival.
#define SYNC_TOO_OLD ((int64_t)5000000)
// A chunk begins where the one before it ends, but for the resampler's rounding, which is less than this.
#define SYNC_NEXT_TO ((int64_t)1000)

// --- Samples --------------------------------------------------------------------------------------------

void spt_cast_samples_init(struct spt_cast_samples *s, struct allocator *a) { *s = (struct spt_cast_samples){.a = a}; }

void spt_cast_samples_drop(struct spt_cast_samples *s) {
    if (s->items != nullptr) alloc_c_free(s->a, s->items, ALLOC_SITE);
    *s = (struct spt_cast_samples){.a = s->a};
}

static void sync_reserve(struct spt_cast_samples *s, size_t n) {
    if (s->cap - s->len >= n) return;
    size_t cap = s->cap < 64 ? 64 : s->cap;
    while (cap - s->len < n) cap *= 2;
    float *items = (float *)alloc_c_malloc(s->a, cap * sizeof(float), ALLOC_SITE);
    if (s->len > 0) memcpy(items, s->items, s->len * sizeof(float));
    if (s->items != nullptr) alloc_c_free(s->a, s->items, ALLOC_SITE);
    s->items = items;
    s->cap = cap;
}

void spt_cast_samples_put(struct spt_cast_samples *s, const float *v, size_t n) {
    if (n == 0) return;
    sync_reserve(s, n);
    memcpy(&s->items[s->len], v, n * sizeof(float));
    s->len += n;
}

void spt_cast_samples_grow(struct spt_cast_samples *s, size_t n) {
    if (n == 0) return;
    sync_reserve(s, n);
    memset(&s->items[s->len], 0, n * sizeof(float));
    s->len += n;
}

void spt_cast_samples_drain(struct spt_cast_samples *s, size_t n) {
    if (n >= s->len) {
        s->len = 0;
        return;
    }
    memmove(s->items, &s->items[n], (s->len - n) * sizeof(float));
    s->len -= n;
}

// --- Medians --------------------------------------------------------------------------------------------

static int sync_compare(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

// The middle of values (sorted in place), or 0 for none.
static int64_t sync_middle(int64_t *values, size_t n) {
    if (n == 0) return 0;
    qsort(values, n, sizeof(int64_t), sync_compare);
    return values[n / 2];
}

static void medians_init(struct spt_cast_medians *m, size_t size) { *m = (struct spt_cast_medians){.size = size}; }

static void medians_add(struct spt_cast_medians *m, int64_t v) {
    if (m->len == m->size) {
        m->values[m->first] = v;
        m->first = (m->first + 1) % m->size;
        return;
    }
    m->values[(m->first + m->len) % m->size] = v;
    m->len++;
}

static bool medians_full(const struct spt_cast_medians *m) { return m->len == m->size; }

static int64_t medians_median(const struct spt_cast_medians *m) {
    int64_t sorted[SPT_CAST_MEDIANS_MAX];
    for (size_t i = 0; i < m->len; i++) sorted[i] = m->values[(m->first + i) % m->size];
    return sync_middle(sorted, m->len);
}

static void medians_clear(struct spt_cast_medians *m) {
    m->first = 0;
    m->len = 0;
}

// --- The clock ------------------------------------------------------------------------------------------

void spt_cast_clock_init(struct spt_cast_clock *c) {
    *c = (struct spt_cast_clock){0};
    platform_mutex_init(&c->lock);
}

void spt_cast_clock_finish(struct spt_cast_clock *c) { platform_mutex_finish(&c->lock); }

void spt_cast_clock_add(struct spt_cast_clock *c, int64_t c2s, int64_t s2c, int64_t now_us) {
    platform_mutex_lock(&c->lock);
    if (c->has_last && now_us - c->last_us > SYNC_STALE_AFTER_US) {
        c->first = 0;
        c->len = 0;
    }
    c->has_last = true;
    c->last_us = now_us;
    int64_t diff = (c2s - s2c) / 2;
    if (c->len == SPT_CAST_CLOCK_SAMPLES) {
        c->diffs[c->first] = diff;
        c->first = (c->first + 1) % SPT_CAST_CLOCK_SAMPLES;
    } else {
        c->diffs[(c->first + c->len) % SPT_CAST_CLOCK_SAMPLES] = diff;
        c->len++;
    }
    int64_t sorted[SPT_CAST_CLOCK_SAMPLES];
    for (size_t i = 0; i < c->len; i++) sorted[i] = c->diffs[(c->first + i) % SPT_CAST_CLOCK_SAMPLES];
    c->median = sync_middle(sorted, c->len);
    platform_mutex_unlock(&c->lock);
}

bool spt_cast_clock_is_synced(struct spt_cast_clock *c) {
    platform_mutex_lock(&c->lock);
    bool synced = c->len > 0;
    platform_mutex_unlock(&c->lock);
    return synced;
}

int64_t spt_cast_clock_server_now(struct spt_cast_clock *c, int64_t now_us) {
    platform_mutex_lock(&c->lock);
    int64_t median = c->median;
    platform_mutex_unlock(&c->lock);
    return now_us + median;
}

void spt_cast_clock_reset(struct spt_cast_clock *c) {
    platform_mutex_lock(&c->lock);
    c->first = 0;
    c->len = 0;
    c->median = 0;
    c->has_last = false;
    c->last_us = 0;
    platform_mutex_unlock(&c->lock);
}

// --- The resampler --------------------------------------------------------------------------------------

void spt_cast_resampler_init(struct spt_cast_resampler *r, size_t channels, uint32_t in_rate, uint32_t out_rate,
                             struct allocator *a) {
    *r = (struct spt_cast_resampler){.channels = channels, .step = (double)in_rate / (double)out_rate, .pos = 1.0};
    spt_cast_samples_init(&r->pending, a);
    // one silent frame of history, so the first input frame has a frame before it
    spt_cast_samples_grow(&r->pending, channels);
}

void spt_cast_resampler_drop(struct spt_cast_resampler *r) { spt_cast_samples_drop(&r->pending); }

double spt_cast_resampler_next_offset(const struct spt_cast_resampler *r) {
    size_t frames = r->pending.len / r->channels;
    return r->pos - (double)frames;
}

static float sync_hermite(float xm1, float x0, float x1, float x2, float t) {
    float c1 = 0.5F * (x1 - xm1);
    float c2 = xm1 - (2.5F * x0) + (2.0F * x1) - (0.5F * x2);
    float c3 = (0.5F * (x2 - xm1)) + (1.5F * (x0 - x1));
    return ((((c3 * t) + c2) * t + c1) * t) + x0;
}

void spt_cast_resampler_process(struct spt_cast_resampler *r, const float *input, size_t n,
                                struct spt_cast_samples *out) {
    size_t ch = r->channels;
    spt_cast_samples_put(&r->pending, input, n);
    size_t frames = r->pending.len / ch;
    const float *p = r->pending.items;
    while ((size_t)r->pos + 2 < frames) {
        size_t i = (size_t)r->pos;
        float t = (float)(r->pos - (double)i);
        for (size_t c = 0; c < ch; c++) {
            float v = sync_hermite(p[((i - 1) * ch) + c], p[(i * ch) + c], p[((i + 1) * ch) + c],
                                   p[((i + 2) * ch) + c], t);
            spt_cast_samples_put(out, &v, 1);
        }
        r->pos += r->step;
    }
    size_t at = (size_t)r->pos;
    size_t used = at > 0 ? at - 1 : 0;
    if (used > frames) used = frames;
    spt_cast_samples_drain(&r->pending, used * ch);
    r->pos -= (double)used;
}

// --- The stream -----------------------------------------------------------------------------------------

static void stream_reset_medians(struct spt_cast_stream *s) {
    medians_clear(&s->long_ages);
    medians_clear(&s->short_ages);
    medians_clear(&s->mini_ages);
    s->long_median = 0;
    s->short_median = 0;
    s->correct_after = 0;
    s->since_correction = 0;
}

void spt_cast_stream_init(struct spt_cast_stream *s, uint32_t rate, size_t channels, struct allocator *a) {
    *s = (struct spt_cast_stream){.a = a, .rate = rate, .channels = channels, .buffer = 1000000, .hard_sync = true};
    medians_init(&s->long_ages, 500);
    medians_init(&s->short_ages, 100);
    medians_init(&s->mini_ages, 20);
    spt_cast_samples_init(&s->scratch, a);
}

static void stream_pop_front(struct spt_cast_stream *s) {
    spt_cast_samples_drop(&s->chunks[0].samples);
    s->chunk_count--;
    if (s->chunk_count > 0) memmove(s->chunks, &s->chunks[1], s->chunk_count * sizeof(struct spt_cast_chunk));
}

void spt_cast_stream_clear(struct spt_cast_stream *s) {
    while (s->chunk_count > 0) stream_pop_front(s);
    s->hard_sync = true;
    stream_reset_medians(s);
}

void spt_cast_stream_drop(struct spt_cast_stream *s) {
    spt_cast_stream_clear(s);
    if (s->chunks != nullptr) alloc_c_free(s->a, s->chunks, ALLOC_SITE);
    spt_cast_samples_drop(&s->scratch);
    s->chunks = nullptr;
    s->chunk_cap = 0;
}

void spt_cast_stream_set_buffer(struct spt_cast_stream *s, int64_t buffer) { s->buffer = buffer > 0 ? buffer : 0; }

static int64_t stream_frames_to_micros(const struct spt_cast_stream *s, size_t frames) {
    return ((int64_t)frames * 1000000) / (int64_t)s->rate;
}

static size_t stream_micros_to_frames(const struct spt_cast_stream *s, int64_t us) {
    return (size_t)(((us > 0 ? us : 0) * (int64_t)s->rate) / 1000000);
}

// The queue made to end at start, where the next chunk begins: what it has after that the session has cut off, and a
// hole before it is silence.
static void stream_end_at(struct spt_cast_stream *s, int64_t start) {
    while (s->chunk_count > 0) {
        struct spt_cast_chunk *last = &s->chunks[s->chunk_count - 1];
        const int64_t end = last->start + stream_frames_to_micros(s, last->samples.len / s->channels);
        if (start - end > SYNC_NEXT_TO && start - end < s->buffer) {
            spt_cast_samples_grow(&last->samples, stream_micros_to_frames(s, start - end) * s->channels);
        }
        if (end - start <= SYNC_NEXT_TO) return;
        const size_t kept = stream_micros_to_frames(s, start - last->start);
        if (kept > last->read) {
            last->samples.len = kept * s->channels;
            return;
        }
        spt_cast_samples_drop(&last->samples);
        s->chunk_count--;
    }
}

void spt_cast_stream_push(struct spt_cast_stream *s, int64_t start, struct spt_cast_samples *samples,
                          int64_t server_now) {
    if (server_now - start > SYNC_TOO_OLD + s->buffer) {
        spt_cast_samples_drop(samples);
        return;
    }
    stream_end_at(s, start);
    if (samples->len == 0) return;
    if (s->chunk_count == s->chunk_cap) {
        size_t cap = s->chunk_cap < 16 ? 16 : s->chunk_cap * 2;
        struct spt_cast_chunk *chunks =
            (struct spt_cast_chunk *)alloc_c_malloc(s->a, cap * sizeof(struct spt_cast_chunk), ALLOC_SITE);
        if (s->chunk_count > 0) memcpy(chunks, s->chunks, s->chunk_count * sizeof(struct spt_cast_chunk));
        if (s->chunks != nullptr) alloc_c_free(s->a, s->chunks, ALLOC_SITE);
        s->chunks = chunks;
        s->chunk_cap = cap;
    }
    s->chunks[s->chunk_count] = (struct spt_cast_chunk){.start = start, .samples = *samples};
    s->chunk_count++;
    spt_cast_samples_init(samples, samples->a);
    while (s->chunk_count > 0 && server_now - s->chunks[0].start > SYNC_TOO_OLD + s->buffer) stream_pop_front(s);
}

// Server time of the next frame to play, when there is one.
static bool stream_head_time(const struct spt_cast_stream *s, int64_t *out) {
    if (s->chunk_count == 0) return false;
    *out = s->chunks[0].start + stream_frames_to_micros(s, s->chunks[0].read);
    return true;
}

static size_t stream_available_frames(const struct spt_cast_stream *s) {
    size_t n = 0;
    for (size_t i = 0; i < s->chunk_count; i++) n += (s->chunks[i].samples.len / s->channels) - s->chunks[i].read;
    return n;
}

// Copies the next frames into out; false when the queue runs out first (the rest is silence).
static bool stream_read_frames(struct spt_cast_stream *s, float *out, size_t frames) {
    size_t ch = s->channels;
    size_t done = 0;
    while (done < frames) {
        if (s->chunk_count == 0) {
            memset(&out[done * ch], 0, (frames - done) * ch * sizeof(float));
            return false;
        }
        struct spt_cast_chunk *chunk = &s->chunks[0];
        size_t left = (chunk->samples.len / ch) - chunk->read;
        size_t n = left < frames - done ? left : frames - done;
        if (n > 0) memcpy(&out[done * ch], &chunk->samples.items[chunk->read * ch], n * ch * sizeof(float));
        chunk->read += n;
        done += n;
        if (chunk->read * ch == chunk->samples.len) stream_pop_front(s);
    }
    return true;
}

static void stream_skip_frames(struct spt_cast_stream *s, size_t frames) {
    while (frames > 0 && s->chunk_count > 0) {
        struct spt_cast_chunk *chunk = &s->chunks[0];
        size_t left = (chunk->samples.len / s->channels) - chunk->read;
        size_t n = left < frames ? left : frames;
        chunk->read += n;
        frames -= n;
        if (n == left) stream_pop_front(s);
    }
}

static void stream_start_hard_sync(struct spt_cast_stream *s) {
    s->hard_sync = true;
    s->hard_syncs++;
}

static int64_t stream_abs(int64_t v) { return v < 0 ? -v : v; }

// Like snapclient: up to 0.05% faster or slower, more the further off.
static double stream_rate_off(int64_t median) {
    double off = (double)median / 100.0 * 0.00005;
    return off < 0.0005 ? off : 0.0005;
}

bool spt_cast_stream_fill(struct spt_cast_stream *s, float *out, size_t n, int64_t server_now, int64_t dac) {
    size_t ch = s->channels;
    size_t frames = n / ch;
    if (dac > s->buffer || frames == 0) {
        if (n > 0) memset(out, 0, n * sizeof(float));
        return false;
    }
    int64_t head = 0;
    if (!stream_head_time(s, &head)) {
        // a gap (the session paused or the network stalled): line up again on what comes next
        memset(out, 0, n * sizeof(float));
        if (!s->hard_sync) stream_start_hard_sync(s);
        return false;
    }
    int64_t buffer = s->buffer;

    if (s->hard_sync) {
        int64_t duration = stream_frames_to_micros(s, frames);
        int64_t age = server_now - head - buffer + dac;
        if (age < -duration) {
            memset(out, 0, n * sizeof(float));
            return false;
        }
        if (age > 0) {
            // too late: skip ahead to the frame that is due now
            stream_skip_frames(s, stream_micros_to_frames(s, age));
            if (!stream_head_time(s, &head)) {
                memset(out, 0, n * sizeof(float));
                return false;
            }
            age = server_now - head - buffer + dac;
            if (age > 0) age = 0;
        }
        size_t silent = stream_micros_to_frames(s, -age);
        if (silent > frames) silent = frames;
        if (stream_available_frames(s) < frames - silent) {
            memset(out, 0, n * sizeof(float));
            return false;
        }
        memset(out, 0, silent * ch * sizeof(float));
        (void)stream_read_frames(s, &out[silent * ch], frames - silent);
        s->hard_sync = false;
        stream_reset_medians(s);
        return true;
    }

    // soft sync: read one frame more or less every correct_after frames
    int64_t correction = 0;
    if (s->correct_after != 0) {
        s->since_correction += (int64_t)frames;
        if (s->since_correction >= stream_abs(s->correct_after)) {
            correction = s->since_correction / s->correct_after;
            s->since_correction %= stream_abs(s->correct_after);
        }
    }
    int64_t want = (int64_t)frames + correction;
    size_t to_read = want > 1 ? (size_t)want : 1;
    s->scratch.len = 0;
    spt_cast_samples_grow(&s->scratch, to_read * ch);
    bool complete = stream_read_frames(s, s->scratch.items, to_read);
    // spread the dropped or repeated frames evenly over the buffer
    for (size_t j = 0; j < frames; j++) {
        size_t src = j * to_read / frames;
        memcpy(&out[j * ch], &s->scratch.items[src * ch], ch * sizeof(float));
    }
    if (!complete) {
        stream_start_hard_sync(s);
        return true;
    }

    int64_t age = server_now - head - buffer + dac;
    int64_t abs_age = stream_abs(age);
    s->correct_after = 0;
    if ((medians_full(&s->long_ages) && stream_abs(s->long_median) > 2000 && abs_age > 500) ||
        (medians_full(&s->short_ages) && stream_abs(s->short_median) > 5000 && abs_age > 500) ||
        (medians_full(&s->mini_ages) && stream_abs(medians_median(&s->mini_ages)) > 50000 && abs_age > 500) ||
        abs_age > 500000) {
        stream_start_hard_sync(s);
    } else if (medians_full(&s->short_ages)) {
        int64_t mini = medians_median(&s->mini_ages);
        if (s->short_median > SYNC_CORRECTION_BEGIN && mini > 50 && age > 50) {
            s->correct_after = (int64_t)round(1.0 / stream_rate_off(s->short_median));
        } else if (s->short_median < -SYNC_CORRECTION_BEGIN && mini < -50 && age < -50) {
            s->correct_after = -(int64_t)round(1.0 / stream_rate_off(-s->short_median));
        }
    }
    medians_add(&s->long_ages, age);
    medians_add(&s->short_ages, age);
    medians_add(&s->mini_ages, age);
    s->since_stats += frames;
    if (s->since_stats >= (size_t)s->rate) {
        s->since_stats = 0;
        s->long_median = medians_median(&s->long_ages);
        s->short_median = medians_median(&s->short_ages);
    }
    return true;
}

// The sound card side of the home cast (cast/output.rs).
#include "cast_output.h"

#include "drawn.h"
#include "platform/core.h"
#include "problem.h"
#include "utils.h"

#include <string.h>

// What the visualization's queue holds at most; more is dropped, as the Rust's bounded channel does.
#define OUTPUT_PLAYED_MAX ((size_t)64)
// A chunk that begins this much before the end of the one before it is one that comes again.
#define FEED_SAME_US ((int64_t)1000)

void spt_cast_event_drop(struct spt_cast_event *e) {
    buf_drop(&e->name);
    platform_buf_list_drop(&e->names);
}

// An event with nothing owned yet.
static struct spt_cast_event output_event(enum spt_cast_event_kind kind, struct allocator *a) {
    struct spt_cast_event e = {.kind = kind};
    buf_init(&e.name, a);
    platform_buf_list_init(&e.names, a);
    return e;
}

static void output_send(struct platform_queue *q, struct spt_cast_event *e) {
    if (!platform_queue_send(q, e)) spt_cast_event_drop(e);
}

// --- One output's copy of the stream --------------------------------------------------------------------

static void shared_reset(struct spt_cast_shared *s, struct allocator *a) {
    if (s->has_resampler) spt_cast_resampler_drop(&s->resampler);
    s->has_resampler = s->has_input;
    if (s->has_input) spt_cast_resampler_init(&s->resampler, SPT_CAST_CHANNELS, s->input.rate, s->out_rate, a);
    spt_cast_stream_drop(&s->stream);
    spt_cast_stream_init(&s->stream, s->out_rate, SPT_CAST_CHANNELS, a);
    spt_cast_stream_set_buffer(&s->stream, s->buffer);
}

static void shared_push_chunk(struct spt_cast_shared *s, int64_t start, str pcm, int64_t server_now,
                              struct allocator *a) {
    if (!s->has_input || !s->has_resampler) return;
    s->decoded.len = 0;
    size_t n = pcm.len / 2;
    spt_cast_samples_grow(&s->decoded, n);
    for (size_t i = 0; i < n; i++) {
        uint16_t u = (uint16_t)((uint8_t)pcm.ptr[2 * i] | ((uint16_t)(uint8_t)pcm.ptr[(2 * i) + 1] << 8U));
        s->decoded.items[i] = (float)(int16_t)u / 32768.0F;
    }
    double offset = spt_cast_resampler_next_offset(&s->resampler);
    struct spt_cast_samples samples;
    spt_cast_samples_init(&samples, a);
    spt_cast_resampler_process(&s->resampler, s->decoded.items, n, &samples);
    // the first output frame sits a fraction of a frame before or after the chunk's first
    int64_t at = start + (int64_t)(offset * 1e6 / (double)s->input.rate);
    spt_cast_stream_push(&s->stream, at, &samples, server_now);
    spt_cast_samples_drop(&samples);
}

void spt_cast_shared_free(struct spt_cast_shared *s, struct allocator *a) {
    if (s->has_resampler) spt_cast_resampler_drop(&s->resampler);
    spt_cast_stream_drop(&s->stream);
    spt_cast_samples_drop(&s->decoded);
    platform_mutex_finish(&s->lock);
    alloc_c_free(a, s, ALLOC_SITE);
}

// --- The feed -------------------------------------------------------------------------------------------

void spt_cast_feed_init(struct spt_cast_feed *f, struct platform_queue *events, struct allocator *a) {
    *f = (struct spt_cast_feed){
        .a = a, .buffer = 1000000, .volume = 1.0F, .events = platform_queue_ref(events), .end = INT64_MIN};
    platform_mutex_init(&f->lock);
}

static void feed_pop_recent(struct spt_cast_feed *f) {
    buf_drop(&f->recent[0].pcm);
    f->recent_count--;
    if (f->recent_count > 0) memmove(f->recent, &f->recent[1], f->recent_count * sizeof(struct spt_cast_recent));
}

static void feed_clear_recent(struct spt_cast_feed *f) {
    while (f->recent_count > 0) feed_pop_recent(f);
    f->end = INT64_MIN;
}

void spt_cast_feed_drop(struct spt_cast_feed *f) {
    feed_clear_recent(f);
    if (f->recent != nullptr) alloc_c_free(f->a, f->recent, ALLOC_SITE);
    if (f->outputs != nullptr) alloc_c_free(f->a, (void *)f->outputs, ALLOC_SITE);
    platform_queue_unref(f->events);
    platform_mutex_finish(&f->lock);
}

void spt_cast_feed_set_input(struct spt_cast_feed *f, struct spt_cast_format format) {
    platform_mutex_lock(&f->lock);
    if (f->has_input && memcmp(&f->input, &format, sizeof format) == 0) {
        platform_mutex_unlock(&f->lock); // a call after another: what is here stays
        return;
    }
    f->has_input = true;
    f->input = format;
    feed_clear_recent(f);
    for (size_t i = 0; i < f->output_count; i++) {
        struct spt_cast_shared *s = f->outputs[i];
        platform_mutex_lock(&s->lock);
        s->has_input = true;
        s->input = format;
        shared_reset(s, f->a);
        platform_mutex_unlock(&s->lock);
    }
    platform_mutex_unlock(&f->lock);
}

void spt_cast_feed_set_buffer(struct spt_cast_feed *f, int64_t buffer) {
    platform_mutex_lock(&f->lock);
    f->buffer = buffer;
    for (size_t i = 0; i < f->output_count; i++) {
        struct spt_cast_shared *s = f->outputs[i];
        platform_mutex_lock(&s->lock);
        s->buffer = buffer;
        spt_cast_stream_set_buffer(&s->stream, buffer);
        platform_mutex_unlock(&s->lock);
    }
    platform_mutex_unlock(&f->lock);
}

void spt_cast_feed_set_volume(struct spt_cast_feed *f, float volume) {
    platform_mutex_lock(&f->lock);
    f->volume = volume;
    for (size_t i = 0; i < f->output_count; i++) {
        struct spt_cast_shared *s = f->outputs[i];
        platform_mutex_lock(&s->lock);
        s->volume = volume;
        platform_mutex_unlock(&s->lock);
    }
    platform_mutex_unlock(&f->lock);
}

void spt_cast_feed_clear(struct spt_cast_feed *f) {
    platform_mutex_lock(&f->lock);
    feed_clear_recent(f);
    f->volume = 1.0F;
    for (size_t i = 0; i < f->output_count; i++) {
        struct spt_cast_shared *s = f->outputs[i];
        platform_mutex_lock(&s->lock);
        s->volume = f->volume; // with what it was for: never a moment at full volume
        shared_reset(s, f->a);
        platform_mutex_unlock(&s->lock);
    }
    platform_mutex_unlock(&f->lock);
}

// With the lock held: audio comes, which the outputs are open for.
static void feed_wakes(struct spt_cast_feed *f, uint64_t now_ms) {
    f->has_last_chunk = true;
    f->last_chunk_ms = now_ms;
    if (f->closed) {
        f->closed = false;
        struct spt_cast_event e = output_event(spt_cast_event_audio, f->a);
        output_send(f->events, &e);
    }
}

void spt_cast_feed_comes(struct spt_cast_feed *f, uint64_t now_ms) {
    platform_mutex_lock(&f->lock);
    feed_wakes(f, now_ms);
    platform_mutex_unlock(&f->lock);
}

void spt_cast_feed_push_chunk(struct spt_cast_feed *f, int64_t start, str pcm, int64_t server_now, uint64_t now_ms) {
    platform_mutex_lock(&f->lock);
    feed_wakes(f, now_ms);
    if (pcm.len > 0 && start < f->end - FEED_SAME_US) {
        platform_mutex_unlock(&f->lock); // it was here before, from the session's call before this one
        return;
    }
    const size_t frame = f->input.channels * sizeof(int16_t);
    f->end = start + (frame > 0 ? (int64_t)(pcm.len / frame) * 1000000 / f->input.rate : 0);
    if (f->recent_count == f->recent_cap) {
        size_t cap = f->recent_cap < 16 ? 16 : f->recent_cap * 2;
        struct spt_cast_recent *recent =
            (struct spt_cast_recent *)alloc_c_malloc(f->a, cap * sizeof(struct spt_cast_recent), ALLOC_SITE);
        if (f->recent_count > 0) memcpy(recent, f->recent, f->recent_count * sizeof(struct spt_cast_recent));
        if (f->recent != nullptr) alloc_c_free(f->a, f->recent, ALLOC_SITE);
        f->recent = recent;
        f->recent_cap = cap;
    }
    struct spt_cast_recent *r = &f->recent[f->recent_count];
    r->start = start;
    buf_init(&r->pcm, f->a);
    buf_put(&r->pcm, pcm);
    f->recent_count++;
    while (f->recent_count > 0 && server_now - f->recent[0].start > f->buffer) feed_pop_recent(f);
    for (size_t i = 0; i < f->output_count; i++) {
        struct spt_cast_shared *s = f->outputs[i];
        platform_mutex_lock(&s->lock);
        shared_push_chunk(s, start, pcm, server_now, f->a);
        platform_mutex_unlock(&s->lock);
    }
    platform_mutex_unlock(&f->lock);
}

bool spt_cast_feed_plays(struct spt_cast_feed *f, int64_t server_now) {
    platform_mutex_lock(&f->lock);
    const bool plays = f->end > server_now - f->buffer;
    platform_mutex_unlock(&f->lock);
    return plays;
}

bool spt_cast_feed_until_idle(struct spt_cast_feed *f, uint64_t now_ms, uint64_t *left_ms) {
    platform_mutex_lock(&f->lock);
    bool open = false;
    if (f->has_last_chunk) {
        uint64_t since = now_ms > f->last_chunk_ms ? now_ms - f->last_chunk_ms : 0;
        if (since < SPT_CAST_IDLE_MS) {
            *left_ms = SPT_CAST_IDLE_MS - since;
            open = true;
        }
    }
    f->closed = !open;
    platform_mutex_unlock(&f->lock);
    return open;
}

struct spt_cast_shared *spt_cast_feed_output(struct spt_cast_feed *f, uint32_t out_rate) {
    struct spt_cast_shared *s =
        (struct spt_cast_shared *)alloc_c_malloc(f->a, sizeof(struct spt_cast_shared), ALLOC_SITE);
    platform_mutex_lock(&f->lock);
    *s = (struct spt_cast_shared){
        .has_input = f->has_input, .input = f->input, .out_rate = out_rate, .buffer = f->buffer};
    platform_mutex_unlock(&f->lock);
    platform_mutex_init(&s->lock);
    spt_cast_samples_init(&s->decoded, f->a);
    spt_cast_stream_init(&s->stream, out_rate, SPT_CAST_CHANNELS, f->a);
    shared_reset(s, f->a);
    return s;
}

void spt_cast_feed_attach(struct spt_cast_feed *f, struct spt_cast_shared *s, bool has_server_now,
                          int64_t server_now) {
    platform_mutex_lock(&f->lock);
    platform_mutex_lock(&s->lock);
    s->volume = f->volume;
    // the format or buffer may have changed while the output's stream was opening
    bool same_input = s->has_input == f->has_input &&
                      (!f->has_input || memcmp(&s->input, &f->input, sizeof(struct spt_cast_format)) == 0);
    if (!same_input || s->buffer != f->buffer) {
        s->has_input = f->has_input;
        s->input = f->input;
        s->buffer = f->buffer;
        shared_reset(s, f->a);
    }
    if (has_server_now) {
        for (size_t i = 0; i < f->recent_count; i++) {
            shared_push_chunk(s, f->recent[i].start, buf_str(&f->recent[i].pcm), server_now, f->a);
        }
    }
    platform_mutex_unlock(&s->lock);
    if (f->output_count == f->output_cap) {
        size_t cap = f->output_cap < 4 ? 4 : f->output_cap * 2;
        struct spt_cast_shared **outputs =
            (struct spt_cast_shared **)alloc_c_malloc(f->a, cap * sizeof(struct spt_cast_shared *), ALLOC_SITE);
        if (f->output_count > 0) memcpy((void *)outputs, (void *)f->outputs, f->output_count * sizeof(void *));
        if (f->outputs != nullptr) alloc_c_free(f->a, (void *)f->outputs, ALLOC_SITE);
        f->outputs = outputs;
        f->output_cap = cap;
    }
    f->outputs[f->output_count] = s;
    f->output_count++;
    platform_mutex_unlock(&f->lock);
}

void spt_cast_feed_detach(struct spt_cast_feed *f, struct spt_cast_shared *s) {
    platform_mutex_lock(&f->lock);
    size_t kept = 0;
    for (size_t i = 0; i < f->output_count; i++) {
        if (f->outputs[i] != s) {
            f->outputs[kept] = f->outputs[i];
            kept++;
        }
    }
    f->output_count = kept;
    platform_mutex_unlock(&f->lock);
}

// --- An open output -------------------------------------------------------------------------------------

// The audio thread's side of an output playing the stream.
struct output_callback {
    struct allocator *a;
    struct spt_cast_shared *shared;
    struct spt_cast_clock *clock;
    const atomic_bool *muted;
    int64_t (*now_us)(void);
    struct platform_queue *played; // nullptr unless it feeds the visualization
    struct platform_queue *changes;
    uint32_t rate;
    struct buf name;
    struct spt_cast_samples buf;
};

static void output_fill(void *ctx, float *out, size_t frames, size_t channels, int64_t dac) {
    struct output_callback *cb = ctx;
    cb->buf.len = 0;
    spt_cast_samples_grow(&cb->buf, frames * SPT_CAST_CHANNELS);
    bool is_audio = false;
    if (spt_cast_clock_is_synced(cb->clock)) {
        platform_mutex_lock(&cb->shared->lock);
        int64_t server_now = spt_cast_clock_server_now(cb->clock, cb->now_us());
        is_audio = spt_cast_stream_fill(&cb->shared->stream, cb->buf.items, cb->buf.len, server_now, dac);
        for (size_t i = 0; is_audio && i < cb->buf.len; i++) cb->buf.items[i] *= cb->shared->volume;
        platform_mutex_unlock(&cb->shared->lock);
    }
    if (!is_audio) {
        memset(cb->buf.items, 0, cb->buf.len * sizeof(float));
    } else if (cb->played != nullptr && platform_queue_len(cb->played) < OUTPUT_PLAYED_MAX) {
        struct spt_cast_played p = {
            .rate = cb->rate,
            .samples = (float *)alloc_c_malloc(cb->a, cb->buf.len * sizeof(float), ALLOC_SITE),
            .len = cb->buf.len,
        };
        memcpy(p.samples, cb->buf.items, cb->buf.len * sizeof(float));
        if (!platform_queue_send(cb->played, &p)) alloc_c_free(cb->a, p.samples, ALLOC_SITE);
    }
    float gain = atomic_load(cb->muted) ? 0.0F : 1.0F;
    const float *src = cb->buf.items;
    for (size_t f = 0; f < frames; f++) {
        if (channels == 1) {
            double mid = ((double)src[f * SPT_CAST_CHANNELS] + (double)src[(f * SPT_CAST_CHANNELS) + 1]) / 2.0;
            out[f] = (float)mid * gain;
            continue;
        }
        for (size_t c = 0; c < channels; c++) {
            float v = c < SPT_CAST_CHANNELS ? src[(f * SPT_CAST_CHANNELS) + c] : 0.0F;
            out[(f * channels) + c] = v * gain;
        }
    }
}

static void output_lost(void *ctx) {
    struct output_callback *cb = ctx;
    struct spt_cast_event e = output_event(spt_cast_event_lost, cb->a);
    buf_put(&e.name, buf_str(&cb->name));
    output_send(cb->changes, &e);
}

// An output playing the stream.
struct output_open {
    struct buf name;
    void *handle;
    struct output_callback *callback;
};

struct output_list {
    struct output_open *items;
    size_t len;
    size_t cap;
};

static void output_close(struct spt_cast_outputs *o, struct output_open *open) {
    o->devices.close(o->devices.ctx, open->handle);
    spt_cast_feed_detach(o->feed, open->callback->shared);
    spt_cast_shared_free(open->callback->shared, o->a);
    buf_drop(&open->callback->name);
    spt_cast_samples_drop(&open->callback->buf);
    alloc_c_free(o->a, open->callback, ALLOC_SITE);
    buf_drop(&open->name);
}

STATUS static enum status output_open(struct spt_cast_outputs *o, str name, bool is_default, struct output_open *out,
                                      struct error *err) {
    void *handle = nullptr;
    uint32_t rate = 0;
    size_t channels = 0;
    if (o->devices.open(o->devices.ctx, name, is_default, &handle, &rate, &channels, err) != status_ok) {
        return status_failed;
    }
    struct output_callback *cb =
        (struct output_callback *)alloc_c_malloc(o->a, sizeof(struct output_callback), ALLOC_SITE);
    *cb = (struct output_callback){
        .a = o->a,
        .shared = spt_cast_feed_output(o->feed, rate),
        .clock = o->clock,
        .muted = o->muted,
        .now_us = o->now_us,
        .played = is_default ? o->played : nullptr,
        .changes = o->changes,
        .rate = rate,
    };
    buf_init(&cb->name, o->a);
    buf_put(&cb->name, name);
    spt_cast_samples_init(&cb->buf, o->a);
    *out = (struct output_open){.handle = handle, .callback = cb};
    buf_init(&out->name, o->a);
    buf_put(&out->name, name);
    struct spt_cast_render render = {.fill = output_fill, .lost = output_lost, .ctx = cb};
    if (o->devices.start(o->devices.ctx, handle, render, err) != status_ok) {
        o->devices.close(o->devices.ctx, handle);
        spt_cast_shared_free(cb->shared, o->a);
        buf_drop(&cb->name);
        spt_cast_samples_drop(&cb->buf);
        alloc_c_free(o->a, cb, ALLOC_SITE);
        buf_drop(&out->name);
        return status_failed;
    }
    spt_log(spt_log_info, "Using audio device: %.*s (%zu channels at %u Hz), open after %llu ms", (int)name.len,
            name.ptr, channels, rate, (unsigned long long)(platform_timer_ms() - o->woke_ms));
    bool synced = spt_cast_clock_is_synced(o->clock);
    spt_cast_feed_attach(o->feed, cb->shared, synced, synced ? spt_cast_clock_server_now(o->clock, o->now_us()) : 0);
    return status_ok;
}

static void output_list_push(struct spt_cast_outputs *o, struct output_list *l, struct output_open open) {
    if (l->len == l->cap) {
        size_t cap = l->cap < 4 ? 4 : l->cap * 2;
        struct output_open *items =
            (struct output_open *)alloc_c_malloc(o->a, cap * sizeof(struct output_open), ALLOC_SITE);
        if (l->len > 0) memcpy(items, l->items, l->len * sizeof(struct output_open));
        if (l->items != nullptr) alloc_c_free(o->a, l->items, ALLOC_SITE);
        l->items = items;
        l->cap = cap;
    }
    l->items[l->len] = open;
    l->len++;
}

// Closes the outputs that keep says not to keep.
static void output_list_retain(struct spt_cast_outputs *o, struct output_list *l,
                               bool (*keep)(const struct output_open *open, const void *arg), const void *arg) {
    size_t kept = 0;
    for (size_t i = 0; i < l->len; i++) {
        if (keep(&l->items[i], arg)) {
            l->items[kept] = l->items[i];
            kept++;
        } else {
            output_close(o, &l->items[i]);
        }
    }
    l->len = kept;
}

static bool output_names_have(const struct platform_buf_list *names, str name) {
    for (size_t i = 0; i < names->len; i++) {
        if (str_eq(buf_str(&names->items[i]), name)) return true;
    }
    return false;
}

static bool output_keep_none(const struct output_open *open, const void *arg) {
    (void)open;
    (void)arg;
    return false;
}

static bool output_keep_other(const struct output_open *open, const void *arg) {
    return !str_eq(buf_str(&open->name), *(const str *)arg);
}

// What the outputs keep: chosen, and not the default output.
struct output_keep_chosen {
    const struct platform_buf_list *chosen;
    bool has_default;
    str default_name;
};

static bool output_keep_chosen(const struct output_open *open, const void *arg) {
    const struct output_keep_chosen *k = arg;
    str name = buf_str(&open->name);
    return output_names_have(k->chosen, name) && !(k->has_default && str_eq(name, k->default_name));
}

static void output_handle(struct spt_cast_outputs *o, struct spt_cast_event *e, bool *has_main,
                          struct output_open *main_output, struct output_list *extras) {
    switch (e->kind) {
    case spt_cast_event_lost: {
        str name = buf_str(&e->name);
        spt_log(spt_log_warn, "The audio output %.*s went away", (int)name.len, name.ptr);
        if (*has_main && str_eq(buf_str(&main_output->name), name)) {
            output_close(o, main_output);
            *has_main = false;
        }
        output_list_retain(o, extras, output_keep_other, &name);
        break;
    }
    case spt_cast_event_default_changed:
        if (*has_main) {
            spt_log(spt_log_info, "The default audio output device changed; reopening on it");
            output_close(o, main_output);
            *has_main = false;
        }
        break;
    case spt_cast_event_devices_changed:
        break;
    case spt_cast_event_chosen: {
        struct platform_buf_list t = o->chosen;
        o->chosen = e->names;
        e->names = t;
        break;
    }
    case spt_cast_event_audio:
        // the loop opens the outputs again
        break;
    }
    spt_cast_event_drop(e);
}

static void output_noticed(void *ctx, bool default_changed) {
    struct spt_cast_outputs *o = ctx;
    struct spt_cast_event e =
        output_event(default_changed ? spt_cast_event_default_changed : spt_cast_event_devices_changed, o->a);
    output_send(o->changes, &e);
}

// A failure for the problem: what wouldn't play, and why.
static void output_failure(struct buf *failures, str what, const struct error *err) {
    if (failures->len > 0) buf_put(failures, STR(", "));
    str why = error_text(err);
    buf_format(failures, "%.*s (%.*s)", (int)what.len, what.ptr, (int)why.len, why.ptr);
}

void spt_cast_outputs_run(struct spt_cast_outputs *o) {
    struct spt_cast_device_notice notice = {.changed = output_noticed, .ctx = o};
    void *watch = o->devices.watch(o->devices.ctx, notice);
    bool has_main = false;
    struct output_open main_output = {0};
    struct output_list extras = {0};
    struct buf default_name;
    buf_init(&default_name, o->a);
    struct buf failures;
    buf_init(&failures, o->a);
    for (;;) {
        o->woke_ms = platform_timer_ms();
        buf_clear(&default_name);
        bool has_default = o->devices.default_name(o->devices.ctx, &default_name);
        platform_mutex_lock(o->default_lock);
        const bool another =
            has_default != *o->has_default_output || !str_eq(buf_str(o->default_output), buf_str(&default_name));
        buf_clear(o->default_output);
        buf_put(o->default_output, buf_str(&default_name));
        *o->has_default_output = has_default;
        platform_mutex_unlock(o->default_lock);
        if (another) spt_drawn_changed(); // the list of outputs names it

        uint64_t idle_in = 0;
        if (!spt_cast_feed_until_idle(o->feed, platform_timer_ms(), &idle_in)) {
            if (has_main || extras.len > 0) {
                spt_log(spt_log_info, "No audio from the session; closing the audio outputs until there is");
                if (has_main) output_close(o, &main_output);
                has_main = false;
                output_list_retain(o, &extras, output_keep_none, nullptr);
            }
            // nothing is failing to play while there is nothing to play
            spt_problem_clear(spt_problem_output);
            struct spt_cast_event e;
            if (!platform_queue_recv(o->changes, &e)) break;
            output_handle(o, &e, &has_main, &main_output, &extras);
            while (platform_queue_try_recv(o->changes, &e)) output_handle(o, &e, &has_main, &main_output, &extras);
            continue;
        }
        bool retry = false;
        buf_clear(&failures);

        if (!has_main) {
            struct error err = {0};
            enum status opened = status_failed;
            if (has_default) {
                opened = output_open(o, buf_str(&default_name), true, &main_output, &err);
            } else {
                error_set(&err, "no audio output device");
            }
            if (opened == status_ok) {
                has_main = true;
            } else {
                spt_log(spt_log_warn, "Failed to open an audio output: %s", err.text);
                output_failure(&failures, has_default ? buf_str(&default_name) : STR("the default speaker"), &err);
                retry = true;
            }
        }

        // a chosen output that is now the default plays once, as the default
        struct output_keep_chosen keep = {
            .chosen = &o->chosen, .has_default = has_default, .default_name = buf_str(&default_name)};
        output_list_retain(o, &extras, output_keep_chosen, &keep);
        size_t missing = 0;
        for (size_t i = 0; i < o->chosen.len; i++) {
            str name = buf_str(&o->chosen.items[i]);
            bool open = false;
            for (size_t j = 0; j < extras.len; j++) open = open || str_eq(buf_str(&extras.items[j].name), name);
            if (!(has_default && str_eq(name, buf_str(&default_name))) && !open) missing++;
        }
        if (missing > 0) {
            struct platform_buf_list devices;
            platform_buf_list_init(&devices, o->a);
            struct error err = {0};
            if (o->devices.names(o->devices.ctx, &devices, &err) == status_ok) {
                for (size_t i = 0; i < devices.len; i++) {
                    str name = buf_str(&devices.items[i]);
                    bool wanted = output_names_have(&o->chosen, name) &&
                                  !(has_default && str_eq(name, buf_str(&default_name)));
                    for (size_t j = 0; wanted && j < extras.len; j++) {
                        wanted = !str_eq(buf_str(&extras.items[j].name), name);
                    }
                    if (!wanted) continue;
                    struct output_open opened;
                    if (output_open(o, name, false, &opened, &err) == status_ok) {
                        output_list_push(o, &extras, opened);
                    } else {
                        spt_log(spt_log_warn, "Failed to open a chosen audio output: %s", err.text);
                        output_failure(&failures, name, &err);
                        retry = true;
                    }
                }
            } else {
                spt_log(spt_log_warn, "Failed to list the audio outputs: %s", err.text);
                output_failure(&failures, STR("the chosen speakers"), &err);
                retry = true;
            }
            platform_buf_list_drop(&devices);
        }
        if (failures.len == 0) {
            spt_problem_clear(spt_problem_output);
        } else {
            struct buf text;
            buf_init(&text, o->a);
            buf_format(&text, "Can't play on %.*s", (int)failures.len, failures.ptr);
            spt_problem_set(spt_problem_output, buf_str(&text));
            buf_drop(&text);
        }
#ifndef _WIN32
        // without Windows' device notices, a chosen output that isn't there is looked for again
        retry = retry || missing > 0;
#endif

        // woken by a change, a retry, or the time the audio would have to stop by to close them
        uint64_t wait = retry && SPT_CAST_REOPEN_MS < idle_in ? SPT_CAST_REOPEN_MS : idle_in;
        struct spt_cast_event e;
        enum platform_recv got = platform_queue_recv_ms(o->changes, &e, wait);
        if (got == platform_recv_closed) break;
        if (got == platform_recv_got) {
            output_handle(o, &e, &has_main, &main_output, &extras);
            while (platform_queue_try_recv(o->changes, &e)) output_handle(o, &e, &has_main, &main_output, &extras);
        }
    }
    if (has_main) output_close(o, &main_output);
    output_list_retain(o, &extras, output_keep_none, nullptr);
    if (extras.items != nullptr) alloc_c_free(o->a, extras.items, ALLOC_SITE);
    if (watch != nullptr) o->devices.unwatch(o->devices.ctx, watch);
    buf_drop(&default_name);
    buf_drop(&failures);
}

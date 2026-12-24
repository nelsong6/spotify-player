// The home cast's reach into the OS, all through ix/platform: the monotonic clock, Nagle off on the
// cast connection, and the outputs as platform's audio has them (audio.h): shared mode at the
// device's mix format, filled each time the device has room, and the time until the speaker taken
// as the frames being written, as cpal 0.16 drove it. Off Windows there is no audio, and opening an
// output says so.
#include "cast_os.h"

#include "platform/audio.h"
#include "platform/usage.h"
#include "utils.h"

#include <stdatomic.h>
#include <string.h>

static const char os_no_audio[] = "no audio on this OS yet";

// --- The clock and the socket ---------------------------------------------------------------------------

int64_t spt_cast_now_us(void) {
    static _Atomic int64_t base = -1;
    int64_t us = (int64_t)(platform_timer_ns() / 1000);
    int64_t expected = -1;
    (void)atomic_compare_exchange_strong(&base, &expected, us);
    return us - atomic_load(&base);
}

void spt_cast_nodelay(struct platform_stream s) {
    platform_stream_nodelay(s);
}

// --- Words ----------------------------------------------------------------------------------------------

// Platform's failure into err, in this program's words where it has its own.
static void os_error(struct error *err, const struct platform_audio_error *e) {
    if (e->kind == platform_audio_not_here) {
        error_set(err, "%s", os_no_audio);
    } else if (e->kind == platform_audio_unreadable) {
        error_set(err, "unsupported sample format");
    } else {
        error_set(err, "%s", e->err.text);
    }
}

// --- The devices ----------------------------------------------------------------------------------------

static bool os_default_name(void *ctx, struct buf *out) {
    (void)ctx;
    struct buf id;
    struct buf name;
    buf_init(&id, alloc_heap());
    buf_init(&name, alloc_heap());
    struct platform_audio_error e;
    bool found = platform_audio_default(platform_audio_output, &id, &name, &e) == status_ok;
    if (found) {
        buf_put(out, name.len > 0 ? buf_str(&name) : STR("[unknown name]"));
    }
    buf_drop(&id);
    buf_drop(&name);
    return found;
}

// The active outputs, in Windows' order; err says why not.
STATUS static enum status os_outputs(struct platform_audio_devices *out, struct error *err) {
    platform_audio_devices_init(out, alloc_heap());
    struct platform_audio_error e;
    if (platform_audio_list(platform_audio_output, out, &e) != status_ok) {
        os_error(err, &e);
        platform_audio_devices_drop(out);
        return status_failed;
    }
    return status_ok;
}

STATUS static enum status os_names(void *ctx, struct platform_buf_list *out, struct error *err) {
    (void)ctx;
    struct platform_audio_devices all;
    if (os_outputs(&all, err) != status_ok) return status_failed;
    for (size_t i = 0; i < all.len; i++) {
        // a device Windows gives no name for can't be chosen by one
        if (all.items[i].name.len > 0) platform_buf_list_push(out, buf_str(&all.items[i].name));
    }
    platform_audio_devices_drop(&all);
    return status_ok;
}

// --- An open output -------------------------------------------------------------------------------------

struct os_output {
    struct allocator *a;
    struct buf name;
    struct platform_audio_stream *stream;
    struct platform_audio_format format;
    uint32_t capacity;
    // set by start, once render is
    atomic_bool started;
    struct spt_cast_render render;
    struct spt_cast_samples scratch;
};

static float os_clamp(float v) { return v < -1.0F ? -1.0F : (v > 1.0F ? 1.0F : v); }

// The samples into the device's buffer, in its format.
static void os_write(uint8_t *data, const float *v, size_t n, enum platform_audio_sample kind) {
    switch (kind) {
    case platform_audio_f32:
        memcpy(data, v, n * sizeof(float));
        break;
    case platform_audio_i16:
        for (size_t i = 0; i < n; i++) {
            int16_t s = (int16_t)(os_clamp(v[i]) * 32767.0F);
            memcpy(&data[i * sizeof s], &s, sizeof s);
        }
        break;
    case platform_audio_i32:
        for (size_t i = 0; i < n; i++) {
            int32_t s = (int32_t)((double)os_clamp(v[i]) * 2147483647.0);
            memcpy(&data[i * sizeof s], &s, sizeof s);
        }
        break;
    case platform_audio_i24:
        break; // refused when it opened
    }
}

// The time until frames written now reach the speaker, as cpal's output_timestamp took it: the
// frames being written, at the device's rate, through a Duration's nanoseconds.
static int64_t os_dac_us(uint32_t frames, uint32_t rate) {
    double secs = (double)frames / (double)rate;
    uint64_t whole = (uint64_t)secs;
    uint64_t nanos = (uint64_t)((secs - (double)whole) * 1000000000.0);
    return (int64_t)(((whole * 1000000000) + nanos) / 1000);
}

STATUS static enum status os_opened(void *context, struct platform_audio_io *io, const struct platform_audio_opened *o,
                                    struct error *err) {
    (void)io;
    struct os_output *out = context;
    if (o->output.sample == platform_audio_i24) {
        error_set(err, "unsupported sample format");
        return status_failed;
    }
    out->format = o->output;
    out->capacity = o->output_buffer;
    return status_ok;
}

// The device has room: what start's render gives, or silence before it.
static bool os_ready(void *context, struct platform_audio_io *io) {
    struct os_output *o = context;
    uint32_t padding = 0;
    if (!platform_audio_padding(io, &padding)) return false;
    uint32_t frames = o->capacity - padding;
    if (frames == 0) return true;
    uint8_t *data = nullptr;
    if (!platform_audio_write(io, frames, &data)) return false;
    if (!atomic_load_explicit(&o->started, memory_order_acquire)) return platform_audio_write_done(io, frames, true);
    size_t channels = o->format.channels;
    size_t n = (size_t)frames * channels;
    o->scratch.len = 0;
    spt_cast_samples_grow(&o->scratch, n);
    o->render.fill(o->render.ctx, o->scratch.items, frames, channels, os_dac_us(frames, o->format.rate));
    os_write(data, o->scratch.items, n, o->format.sample);
    return platform_audio_write_done(io, frames, false);
}

static void os_finished(void *context, const struct platform_audio_finish *f) {
    struct os_output *o = context;
    if (!f->started || f->failed == nullptr) return;
    spt_log(spt_log_warn, "Audio stream error on %.*s: %s", (int)o->name.len, o->name.ptr, f->failed->err.text);
    // Whatever stopped it (unplugged, Windows' audio service restarted), nothing plays on it any more.
    if (atomic_load_explicit(&o->started, memory_order_acquire)) o->render.lost(o->render.ctx);
}

static void os_output_free(struct os_output *o) {
    spt_cast_samples_drop(&o->scratch);
    buf_drop(&o->name);
    alloc_c_free(o->a, o, ALLOC_SITE);
}

STATUS static enum status os_open(void *ctx, str name, bool is_default, void **output, uint32_t *rate,
                                  size_t *channels, struct error *err) {
    struct allocator *a = ctx;
    struct buf id;
    buf_init(&id, alloc_heap());
    if (!is_default) {
        struct platform_audio_devices all;
        if (os_outputs(&all, err) != status_ok) {
            buf_drop(&id);
            return status_failed;
        }
        bool found = false;
        for (size_t i = 0; i < all.len && !found; i++) {
            if (str_eq(buf_str(&all.items[i].name), name)) {
                buf_put(&id, buf_str(&all.items[i].id));
                found = true;
            }
        }
        platform_audio_devices_drop(&all);
        if (!found) {
            buf_drop(&id);
            error_set(err, "it isn't there any more");
            return status_failed;
        }
    }
    struct os_output *o = (struct os_output *)alloc_c_malloc(a, sizeof(struct os_output), ALLOC_SITE);
    *o = (struct os_output){.a = a};
    atomic_init(&o->started, false);
    buf_init(&o->name, a);
    buf_put(&o->name, name);
    spt_cast_samples_init(&o->scratch, a);
    // an empty id is Windows' default output
    struct platform_audio_config config = {
        .output = {.on = true, .device = buf_str(&id), .shape = platform_audio_mix},
        .task = platform_audio_playback,
        .thread_name = "cast-audio",
        .callbacks = {.context = o, .opened = os_opened, .ready = os_ready, .finished = os_finished},
    };
    struct platform_audio_error e;
    enum status st = platform_audio_open(&config, &o->stream, &e);
    buf_drop(&id);
    if (st != status_ok) {
        os_error(err, &e);
        os_output_free(o);
        return status_failed;
    }
    *output = o;
    *rate = o->format.rate;
    *channels = o->format.channels;
    return status_ok;
}

STATUS static enum status os_start(void *ctx, void *output, struct spt_cast_render render, struct error *err) {
    (void)ctx;
    (void)err;
    struct os_output *o = output;
    o->render = render;
    atomic_store_explicit(&o->started, true, memory_order_release);
    return status_ok;
}

static void os_close(void *ctx, void *output) {
    (void)ctx;
    struct os_output *o = output;
    platform_audio_close(o->stream);
    os_output_free(o);
}

// --- Windows' device notices ----------------------------------------------------------------------------

struct os_watch {
    struct allocator *a;
    struct spt_cast_device_notice notice;
    struct platform_audio_watch *watch;
};

static void os_notice(void *context, const struct platform_audio_notice *n) {
    const struct os_watch *w = context;
    switch (n->change) {
    case platform_audio_state_changed:
    case platform_audio_added:
    case platform_audio_removed:
        w->notice.changed(w->notice.ctx, false);
        break;
    case platform_audio_default_changed:
        // cpal's default output is the console role's render device
        if (!n->any_flow && n->flow == platform_audio_output && n->role == 0) w->notice.changed(w->notice.ctx, true);
        break;
    }
}

static void *os_watch_devices(void *ctx, struct spt_cast_device_notice notice) {
    struct allocator *a = ctx;
    struct os_watch *w = (struct os_watch *)alloc_c_malloc(a, sizeof(struct os_watch), ALLOC_SITE);
    *w = (struct os_watch){.a = a, .notice = notice};
    struct platform_audio_error e;
    if (platform_audio_watch_start(os_notice, w, &w->watch, &e) != status_ok) {
        if (e.kind != platform_audio_not_here) {
            spt_log(spt_log_warn, "Failed to watch for audio device changes: %s", e.err.text);
        }
        alloc_c_free(a, w, ALLOC_SITE);
        return nullptr;
    }
    return w;
}

static void os_unwatch(void *ctx, void *watch) {
    (void)ctx;
    struct os_watch *w = watch;
    platform_audio_watch_stop(w->watch);
    alloc_c_free(w->a, w, ALLOC_SITE);
}

struct spt_cast_devices spt_cast_os_devices(struct allocator *a) {
    return (struct spt_cast_devices){
        .default_name = os_default_name,
        .names = os_names,
        .open = os_open,
        .start = os_start,
        .close = os_close,
        .watch = os_watch_devices,
        .unwatch = os_unwatch,
        .ctx = a,
    };
}

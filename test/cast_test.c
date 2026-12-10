// The home cast on a PC: the feed as the Rust's own tests in cast/output.rs check it, the outputs
// following the devices (fake ones), and the connection against a fake cast server on loopback.
#include "../src/cast.h"
#include "../src/cast_os.h"
#include "../src/problem.h"
#include "platform.h"
#include "check.h"

#include <stdio.h>
#include <string.h>

#define WAIT_FOR(condition)                                                                                            \
    do {                                                                                                               \
        for (int waited_ = 0; !(condition) && waited_ < 1000; waited_++) platform_retry_pause_ms(10);                  \
        CHECK(condition);                                                                                              \
    } while (0)

static const struct spt_cast_format test_format = {.rate = 44100, .channels = 2, .bits = 16};
#define TEST_CHUNK ((int64_t)20000)
// 480 stereo frames: 10 ms of a sound card's period at 48 kHz.
#define TEST_PERIOD ((size_t)960)

// 20 ms of a constant, non-silent 16-bit stereo signal at rate.
static void pcm(struct buf *out, uint32_t rate) {
    int64_t frames = (int64_t)rate * TEST_CHUNK / 1000000;
    for (int64_t i = 0; i < frames * 2; i++) {
        buf_put_byte(out, (char)(uint8_t)(8000U & 0xffU));
        buf_put_byte(out, (char)(uint8_t)(8000U >> 8U));
    }
}

static bool next_event(struct platform_queue *q, enum spt_cast_event_kind kind) {
    struct spt_cast_event e;
    if (!platform_queue_try_recv(q, &e)) return false;
    bool is = e.kind == kind;
    spt_cast_event_drop(&e);
    return is;
}

static bool problem_is(enum spt_problem_kind kind, str text) {
    struct buf got;
    buf_init(&got, alloc_heap());
    bool set = spt_problem_get(kind, &got);
    bool is = set && str_eq(buf_str(&got), text);
    if (set && !is) (void)fprintf(stderr, "problem: %.*s\n", (int)got.len, got.ptr);
    buf_drop(&got);
    return is;
}

static bool no_problem(enum spt_problem_kind kind) {
    struct buf got;
    buf_init(&got, alloc_heap());
    bool set = spt_problem_get(kind, &got);
    buf_drop(&got);
    return !set;
}

// --- The feed -------------------------------------------------------------------------------------------

static void closes_without_audio_and_wakes_on_the_next(void) {
    struct platform_queue *events = platform_queue_new(alloc_heap(), sizeof(struct spt_cast_event));
    struct spt_cast_feed feed;
    spt_cast_feed_init(&feed, events, alloc_heap());
    struct buf chunk;
    buf_init(&chunk, alloc_heap());
    pcm(&chunk, test_format.rate);
    uint64_t start = 1000000;
    uint64_t left = 0;
    CHECK(!spt_cast_feed_until_idle(&feed, start, &left)); // nothing has played yet

    spt_cast_feed_push_chunk(&feed, 0, buf_str(&chunk), 0, start);
    CHECK(next_event(events, spt_cast_event_audio));
    spt_cast_feed_push_chunk(&feed, TEST_CHUNK, buf_str(&chunk), TEST_CHUNK, start);
    CHECK(platform_queue_len(events) == 0); // one wake-up per close

    CHECK(spt_cast_feed_until_idle(&feed, start + 4000, &left) && left == SPT_CAST_IDLE_MS - 4000);
    spt_cast_feed_push_chunk(&feed, 2 * TEST_CHUNK, buf_str(&chunk), 2 * TEST_CHUNK, start);
    CHECK(platform_queue_len(events) == 0); // still open, so nothing to wake
    CHECK(!spt_cast_feed_until_idle(&feed, start + SPT_CAST_IDLE_MS, &left));
    spt_cast_feed_push_chunk(&feed, 3 * TEST_CHUNK, buf_str(&chunk), 3 * TEST_CHUNK, start + SPT_CAST_IDLE_MS);
    CHECK(next_event(events, spt_cast_event_audio));

    buf_drop(&chunk);
    spt_cast_feed_drop(&feed);
    platform_queue_unref(events);
}

static void an_output_that_opens_late_plays_what_already_arrived(void) {
    struct platform_queue *events = platform_queue_new(alloc_heap(), sizeof(struct spt_cast_event));
    struct spt_cast_feed feed;
    spt_cast_feed_init(&feed, events, alloc_heap());
    int64_t buffer = 600000;
    spt_cast_feed_set_input(&feed, test_format);
    spt_cast_feed_set_buffer(&feed, buffer);
    struct buf chunk;
    buf_init(&chunk, alloc_heap());
    pcm(&chunk, test_format.rate);
    int64_t server_now = 1000000;
    for (int64_t start = 0; start < server_now; start += TEST_CHUNK) {
        spt_cast_feed_push_chunk(&feed, start, buf_str(&chunk), start, 5);
    }
    // only what is not yet due at the speaker is kept
    int64_t kept = (buffer / TEST_CHUNK) + 1;
    CHECK(feed.recent_count == (size_t)kept);

    float out[TEST_PERIOD];
    struct spt_cast_shared *late = spt_cast_feed_output(&feed, 48000);
    spt_cast_feed_attach(&feed, late, true, server_now);
    CHECK(spt_cast_stream_fill(&late->stream, out, TEST_PERIOD, server_now, 10000));
    bool signal = true;
    for (size_t i = 0; i < TEST_PERIOD; i++) signal = signal && out[i] > 0.2F; // the signal, not silence
    CHECK(signal);

    struct spt_cast_shared *unsynced = spt_cast_feed_output(&feed, 48000);
    spt_cast_feed_attach(&feed, unsynced, false, 0);
    CHECK(!spt_cast_stream_fill(&unsynced->stream, out, TEST_PERIOD, server_now, 10000));

    spt_cast_feed_detach(&feed, late);
    spt_cast_feed_detach(&feed, unsynced);
    CHECK(feed.output_count == 0);
    spt_cast_shared_free(late, alloc_heap());
    spt_cast_shared_free(unsynced, alloc_heap());
    buf_drop(&chunk);
    spt_cast_feed_drop(&feed);
    platform_queue_unref(events);
}

// --- Fake devices ---------------------------------------------------------------------------------------

struct fake_output {
    struct buf name;
    bool is_default;
    bool started;
    struct spt_cast_render render;
};

#define FAKE_MAX 8

struct fake_devices {
    struct platform_mutex lock;
    bool has_default;
    struct buf default_name;
    struct platform_buf_list names;
    struct buf refuse; // the output that won't open
    struct fake_output *open[FAKE_MAX];
    size_t open_count;
    size_t opened;
    bool watching;
    struct spt_cast_device_notice notice;
};

static void fake_init(struct fake_devices *d, const char *default_name) {
    *d = (struct fake_devices){.has_default = true};
    platform_mutex_init(&d->lock);
    buf_init(&d->default_name, alloc_heap());
    buf_put(&d->default_name, (str){default_name, strlen(default_name)});
    platform_buf_list_init(&d->names, alloc_heap());
    platform_buf_list_push(&d->names, buf_str(&d->default_name));
    buf_init(&d->refuse, alloc_heap());
}

static void fake_drop(struct fake_devices *d) {
    buf_drop(&d->default_name);
    platform_buf_list_drop(&d->names);
    buf_drop(&d->refuse);
    platform_mutex_finish(&d->lock);
}

static bool fake_default_name(void *ctx, struct buf *out) {
    struct fake_devices *d = ctx;
    platform_mutex_lock(&d->lock);
    bool has = d->has_default;
    if (has) buf_put(out, buf_str(&d->default_name));
    platform_mutex_unlock(&d->lock);
    return has;
}

STATUS static enum status fake_names(void *ctx, struct platform_buf_list *out, struct error *err) {
    (void)err;
    struct fake_devices *d = ctx;
    platform_mutex_lock(&d->lock);
    for (size_t i = 0; i < d->names.len; i++) platform_buf_list_push(out, buf_str(&d->names.items[i]));
    platform_mutex_unlock(&d->lock);
    return status_ok;
}

STATUS static enum status fake_open(void *ctx, str name, bool is_default, void **output, uint32_t *rate,
                                    size_t *channels, struct error *err) {
    struct fake_devices *d = ctx;
    platform_mutex_lock(&d->lock);
    enum status st = status_failed;
    if (str_eq(name, buf_str(&d->refuse))) {
        error_set(err, "device busy");
    } else if (d->open_count < FAKE_MAX) {
        struct fake_output *o = alloc_c_malloc(alloc_heap(), sizeof(struct fake_output), ALLOC_SITE);
        *o = (struct fake_output){.is_default = is_default};
        buf_init(&o->name, alloc_heap());
        buf_put(&o->name, name);
        d->open[d->open_count] = o;
        d->open_count++;
        d->opened++;
        *output = o;
        *rate = 48000;
        *channels = 2;
        st = status_ok;
    }
    platform_mutex_unlock(&d->lock);
    return st;
}

STATUS static enum status fake_start(void *ctx, void *output, struct spt_cast_render render, struct error *err) {
    (void)err;
    struct fake_devices *d = ctx;
    platform_mutex_lock(&d->lock);
    struct fake_output *o = output;
    o->render = render;
    o->started = true;
    platform_mutex_unlock(&d->lock);
    return status_ok;
}

static void fake_close(void *ctx, void *output) {
    struct fake_devices *d = ctx;
    platform_mutex_lock(&d->lock);
    size_t kept = 0;
    for (size_t i = 0; i < d->open_count; i++) {
        if (d->open[i] != output) {
            d->open[kept] = d->open[i];
            kept++;
        }
    }
    d->open_count = kept;
    platform_mutex_unlock(&d->lock);
    struct fake_output *o = output;
    buf_drop(&o->name);
    alloc_c_free(alloc_heap(), o, ALLOC_SITE);
}

static void *fake_watch(void *ctx, struct spt_cast_device_notice notice) {
    struct fake_devices *d = ctx;
    platform_mutex_lock(&d->lock);
    d->notice = notice;
    d->watching = true;
    platform_mutex_unlock(&d->lock);
    return d;
}

static void fake_unwatch(void *ctx, void *watch) {
    (void)watch;
    struct fake_devices *d = ctx;
    platform_mutex_lock(&d->lock);
    d->watching = false;
    platform_mutex_unlock(&d->lock);
}

static struct spt_cast_devices fake_devices(struct fake_devices *d) {
    return (struct spt_cast_devices){
        .default_name = fake_default_name,
        .names = fake_names,
        .open = fake_open,
        .start = fake_start,
        .close = fake_close,
        .watch = fake_watch,
        .unwatch = fake_unwatch,
        .ctx = d,
    };
}

static size_t fake_count(struct fake_devices *d) {
    platform_mutex_lock(&d->lock);
    size_t n = d->open_count;
    platform_mutex_unlock(&d->lock);
    return n;
}

static size_t fake_opened(struct fake_devices *d) {
    platform_mutex_lock(&d->lock);
    size_t n = d->opened;
    platform_mutex_unlock(&d->lock);
    return n;
}

// Whether the output of that name is open and playing (as the default output when is_default).
static bool fake_playing(struct fake_devices *d, const char *name, bool is_default) {
    platform_mutex_lock(&d->lock);
    bool found = false;
    for (size_t i = 0; i < d->open_count; i++) {
        struct fake_output *o = d->open[i];
        found = found || (str_eq(buf_str(&o->name), (str){name, strlen(name)}) && o->started &&
                          o->is_default == is_default);
    }
    platform_mutex_unlock(&d->lock);
    return found;
}

// Has the open output of that name fill a period, as its sound card would; whether it found one.
static bool fake_fill(struct fake_devices *d, const char *name, float *out, size_t frames) {
    platform_mutex_lock(&d->lock);
    bool found = false;
    for (size_t i = 0; i < d->open_count && !found; i++) {
        struct fake_output *o = d->open[i];
        if (str_eq(buf_str(&o->name), (str){name, strlen(name)}) && o->started) {
            o->render.fill(o->render.ctx, out, frames, 2, 10000);
            found = true;
        }
    }
    platform_mutex_unlock(&d->lock);
    return found;
}

static void fake_lose(struct fake_devices *d, const char *name) {
    platform_mutex_lock(&d->lock);
    for (size_t i = 0; i < d->open_count; i++) {
        struct fake_output *o = d->open[i];
        if (str_eq(buf_str(&o->name), (str){name, strlen(name)})) o->render.lost(o->render.ctx);
    }
    platform_mutex_unlock(&d->lock);
}

static void fake_notice(struct fake_devices *d, bool default_changed) {
    platform_mutex_lock(&d->lock);
    struct spt_cast_device_notice notice = d->notice;
    platform_mutex_unlock(&d->lock);
    notice.changed(notice.ctx, default_changed);
}

// --- The outputs ----------------------------------------------------------------------------------------

// How many outputs the feed feeds, read under its lock (the outputs thread attaches them).
static size_t feed_outputs(struct spt_cast_feed *f) {
    platform_mutex_lock(&f->lock);
    size_t n = f->output_count;
    platform_mutex_unlock(&f->lock);
    return n;
}

static void send_chosen(struct platform_queue *changes, const char *first, const char *second) {
    struct spt_cast_event e = {.kind = spt_cast_event_chosen};
    buf_init(&e.name, alloc_heap());
    platform_buf_list_init(&e.names, alloc_heap());
    if (first != nullptr) platform_buf_list_push(&e.names, (str){first, strlen(first)});
    if (second != nullptr) platform_buf_list_push(&e.names, (str){second, strlen(second)});
    CHECK(platform_queue_send(changes, &e));
}

static void run_outputs(void *arg) { spt_cast_outputs_run(arg); }

static void outputs_follow_the_devices(void) {
    struct fake_devices d;
    fake_init(&d, "Speakers");
    platform_buf_list_push(&d.names, STR("TV"));
    struct platform_queue *changes = platform_queue_new(alloc_heap(), sizeof(struct spt_cast_event));
    struct spt_cast_feed feed;
    spt_cast_feed_init(&feed, changes, alloc_heap());
    struct spt_cast_clock clock;
    spt_cast_clock_init(&clock);
    struct spt_cast_mute mute;
    atomic_init(&mute.muted, false);
    atomic_init(&mute.following, false);
    atomic_init(&mute.play_followed, false);
    struct platform_mutex default_lock;
    platform_mutex_init(&default_lock);
    struct buf default_output;
    buf_init(&default_output, alloc_heap());
    bool has_default_output = false;
    struct spt_cast_outputs o = {
        .a = alloc_heap(),
        .devices = fake_devices(&d),
        .feed = &feed,
        .clock = &clock,
        .mute = &mute,
        .now_us = spt_cast_now_us,
        .changes = changes,
        .default_lock = &default_lock,
        .default_output = &default_output,
        .has_default_output = &has_default_output,
    };
    platform_buf_list_init(&o.chosen, alloc_heap());
    struct buf chunk;
    buf_init(&chunk, alloc_heap());
    pcm(&chunk, 48000);
    struct platform_thread *thread = nullptr;
    struct error err = {0};
    CHECK(platform_thread_start(run_outputs, &o, 0, "test-outputs", &thread, &err) == status_ok);

    // closed until audio arrives, then the default output plays it
    CHECK(fake_count(&d) == 0);
    spt_cast_feed_push_chunk(&feed, 0, buf_str(&chunk), 0, platform_timer_ms());
    WAIT_FOR(fake_playing(&d, "Speakers", true));
    platform_mutex_lock(&default_lock);
    CHECK(has_default_output && str_eq(buf_str(&default_output), STR("Speakers")));
    platform_mutex_unlock(&default_lock);
    CHECK(feed_outputs(&feed) == 1);

    // a chosen output plays too; one that won't open is a problem
    send_chosen(changes, "TV", nullptr);
    WAIT_FOR(fake_playing(&d, "TV", false));
    CHECK(fake_count(&d) == 2);
    platform_mutex_lock(&d.lock);
    platform_buf_list_push(&d.names, STR("Radio"));
    buf_put(&d.refuse, STR("Radio"));
    platform_mutex_unlock(&d.lock);
    send_chosen(changes, "TV", "Radio");
    WAIT_FOR(problem_is(spt_problem_output, STR("Can't play on Radio (device busy)")));
    platform_mutex_lock(&d.lock);
    buf_clear(&d.refuse);
    platform_mutex_unlock(&d.lock);
    WAIT_FOR(fake_playing(&d, "Radio", false)); // tried again
    WAIT_FOR(no_problem(spt_problem_output));
    send_chosen(changes, "TV", nullptr);
    WAIT_FOR(fake_count(&d) == 2);

    // the default output's device goes away: it opens again on the default
    size_t opened = fake_opened(&d);
    fake_lose(&d, "Speakers");
    WAIT_FOR(fake_opened(&d) == opened + 1 && fake_playing(&d, "Speakers", true));
    CHECK(fake_count(&d) == 2);

    // the default changes to the chosen TV, which then plays once, as the default
    platform_mutex_lock(&d.lock);
    buf_clear(&d.default_name);
    buf_put(&d.default_name, STR("TV"));
    platform_mutex_unlock(&d.lock);
    fake_notice(&d, true);
    WAIT_FOR(fake_playing(&d, "TV", true) && fake_count(&d) == 1);

    // without audio for long enough the outputs close, and the next audio opens them again
    spt_cast_feed_push_chunk(&feed, 0, buf_str(&chunk), 0, platform_timer_ms() - SPT_CAST_IDLE_MS);
    fake_notice(&d, false);
    WAIT_FOR(fake_count(&d) == 0);
    CHECK(feed_outputs(&feed) == 0);
    spt_cast_feed_push_chunk(&feed, 0, buf_str(&chunk), 0, platform_timer_ms());
    WAIT_FOR(fake_playing(&d, "TV", true));

    platform_queue_close(changes);
    platform_thread_join(thread);
    CHECK(fake_count(&d) == 0);
    CHECK(!d.watching);
    struct spt_cast_event e;
    while (platform_queue_try_recv(changes, &e)) spt_cast_event_drop(&e);
    platform_buf_list_drop(&o.chosen);
    buf_drop(&chunk);
    buf_drop(&default_output);
    platform_mutex_finish(&default_lock);
    spt_cast_clock_finish(&clock);
    spt_cast_feed_drop(&feed);
    platform_queue_unref(changes);
    fake_drop(&d);
}

// --- A fake cast server ---------------------------------------------------------------------------------

// A message the client sent, other than a time request.
struct seen {
    uint16_t kind;
    struct buf body;
};

struct fake_server {
    struct platform_tcp_listener listener;
    uint16_t port;
    struct platform_thread *accepter;
    struct platform_queue *accepted; // of struct platform_stream
    struct platform_stream conn;
    struct platform_mutex write_lock;
    struct platform_thread *reader;
    struct platform_queue *seen; // of struct seen
};

static void server_accept(void *arg) {
    struct fake_server *s = arg;
    for (;;) {
        struct platform_stream conn;
        struct error err = {0};
        if (platform_tcp_accept(&s->listener, &conn, &err) != status_ok) break;
        if (!platform_queue_send(s->accepted, &conn)) {
            platform_stream_close(&conn);
            break;
        }
    }
}

static void put_u32(struct buf *b, uint32_t v) {
    for (unsigned k = 0; k < 4; k++) buf_put_byte(b, (char)(uint8_t)((v >> (8U * k)) & 0xffU));
}

static void put_time(struct buf *b, int64_t us) {
    put_u32(b, (uint32_t)(int32_t)(us / 1000000));
    put_u32(b, (uint32_t)(int32_t)(us % 1000000));
}

static void sized(struct buf *b, str s) {
    put_u32(b, (uint32_t)s.len);
    buf_put(b, s);
}

static void server_send(struct fake_server *s, uint16_t kind, str body) {
    struct buf msg;
    buf_init(&msg, alloc_heap());
    spt_cast_frame(&msg, kind, 0, spt_cast_now_us(), body);
    platform_mutex_lock(&s->write_lock);
    size_t sent = 0;
    enum platform_stream_failure why = platform_stream_other;
    struct error err = {0};
    (void)platform_stream_write_within(s->conn, buf_str(&msg), 5000, &sent, &why, &err);
    platform_mutex_unlock(&s->write_lock);
    buf_drop(&msg);
}

// Reads what the client sends: answers its time requests as the server would, the server's clock
// being this PC's, and passes on the rest.
static void server_read(void *arg) {
    struct fake_server *s = arg;
    struct buf pending;
    buf_init(&pending, alloc_heap());
    char chunk[4096];
    for (;;) {
        size_t got = 0;
        struct error err = {0};
        enum platform_stream_failure why = platform_stream_other;
        if (platform_stream_read_within(s->conn, chunk, sizeof chunk, 0, &got, &why, &err) != status_ok || got == 0) {
            break;
        }
        buf_put(&pending, (str){chunk, got});
        struct spt_cast_header h;
        str body;
        size_t used = 0;
        size_t took = 0;
        while (spt_cast_split(str_slice(buf_str(&pending), used, pending.len - used), &h, &body, &took)) {
            used += took;
            if (h.kind == SPT_CAST_TIME) {
                struct buf latency;
                buf_init(&latency, alloc_heap());
                put_time(&latency, spt_cast_now_us() - h.sent);
                server_send(s, SPT_CAST_TIME, buf_str(&latency));
                buf_drop(&latency);
                continue;
            }
            struct seen m = {.kind = h.kind};
            buf_init(&m.body, alloc_heap());
            buf_put(&m.body, body);
            if (!platform_queue_send(s->seen, &m)) buf_drop(&m.body);
        }
        memmove(pending.ptr, &pending.ptr[used], pending.len - used);
        pending.len -= used;
    }
    buf_drop(&pending);
}

static bool server_next(struct fake_server *s) {
    if (platform_queue_recv_ms(s->accepted, &s->conn, 10000) != platform_recv_got) return false;
    struct error err = {0};
    return platform_thread_start(server_read, s, 0, "test-cast-reader", &s->reader, &err) == status_ok;
}

static void server_hang_up(struct fake_server *s) {
    platform_stream_shutdown(s->conn);
    platform_thread_join(s->reader);
    platform_stream_close(&s->conn);
    struct seen m;
    while (platform_queue_try_recv(s->seen, &m)) buf_drop(&m.body);
}

// The next message the client sent is of kind and holds text.
static bool server_got(struct fake_server *s, uint16_t kind, const char *text) {
    struct seen m;
    if (platform_queue_recv_ms(s->seen, &m, 10000) != platform_recv_got) return false;
    bool is = m.kind == kind && str_find(buf_str(&m.body), (str){text, strlen(text)}) < m.body.len;
    if (!is) (void)fprintf(stderr, "got a message of type %u: %.*s\n", m.kind, (int)m.body.len, m.body.ptr);
    buf_drop(&m.body);
    return is;
}

static void server_settings(struct fake_server *s, bool muted) {
    struct buf body;
    buf_init(&body, alloc_heap());
    sized(&body, muted ? STR("{\"bufferMs\":1000,\"latency\":0,\"muted\":true,\"volume\":100}")
                       : STR("{\"bufferMs\":1000,\"latency\":0,\"muted\":false,\"volume\":100}"));
    server_send(s, SPT_CAST_SERVER_SETTINGS, buf_str(&body));
    buf_drop(&body);
}

static void server_codec(struct fake_server *s, uint16_t bits) {
    struct buf wav, body;
    buf_init(&wav, alloc_heap());
    buf_init(&body, alloc_heap());
    uint32_t rate = 48000;
    buf_put(&wav, (str){"RIFF\0\0\0\0WAVEfmt ", 16});
    put_u32(&wav, 16);
    buf_put(&wav, (str){"\x01\x00\x02\x00", 4});
    put_u32(&wav, rate);
    put_u32(&wav, rate * 2U * bits / 8U);
    buf_put_byte(&wav, (char)(uint8_t)(2U * bits / 8U));
    buf_put_byte(&wav, 0);
    buf_put_byte(&wav, (char)(uint8_t)bits);
    buf_put_byte(&wav, 0);
    buf_put(&wav, (str){"data\0\0\0\0", 8});
    sized(&body, STR("pcm"));
    sized(&body, buf_str(&wav));
    server_send(s, SPT_CAST_CODEC_HEADER, buf_str(&body));
    buf_drop(&body);
    buf_drop(&wav);
}

// Two seconds of the signal, the first of it due at the speaker now.
static void server_audio(struct fake_server *s) {
    struct buf chunk, body;
    buf_init(&chunk, alloc_heap());
    buf_init(&body, alloc_heap());
    pcm(&chunk, 48000);
    int64_t start = spt_cast_now_us() - 1000000;
    for (int i = 0; i < 100; i++) {
        buf_clear(&body);
        put_time(&body, start + (i * TEST_CHUNK));
        sized(&body, buf_str(&chunk));
        server_send(s, SPT_CAST_WIRE_CHUNK, buf_str(&body));
    }
    buf_drop(&body);
    buf_drop(&chunk);
}

static void server_error(struct fake_server *s) {
    struct buf body;
    buf_init(&body, alloc_heap());
    put_u32(&body, 401);
    sized(&body, STR("Unauthorized"));
    sized(&body, STR("not on the list"));
    server_send(s, SPT_CAST_ERROR, buf_str(&body));
    buf_drop(&body);
}

// --- The connection -------------------------------------------------------------------------------------

struct vis_seen {
    atomic_int pushes;
    atomic_uint rate;
    atomic_int stops;
};

static void vis_push(void *ctx, uint32_t rate, const float *samples, size_t len) {
    (void)samples;
    (void)len;
    struct vis_seen *v = ctx;
    atomic_store(&v->rate, rate);
    atomic_fetch_add(&v->pushes, 1);
}

static void vis_stop(void *ctx) {
    struct vis_seen *v = ctx;
    atomic_fetch_add(&v->stops, 1);
}

static bool fills_signal(struct fake_devices *d) {
    float out[TEST_PERIOD];
    if (!fake_fill(d, "Speakers", out, 480)) return false;
    bool signal = true;
    for (size_t i = 0; i < TEST_PERIOD; i++) signal = signal && out[i] > 0.2F;
    return signal;
}

static bool fills_silence(struct fake_devices *d) {
    float out[TEST_PERIOD];
    if (!fake_fill(d, "Speakers", out, 480)) return false;
    bool silent = true;
    for (size_t i = 0; i < TEST_PERIOD; i++) silent = silent && out[i] == 0.0F;
    return silent;
}

static bool file_is(str folder, const char *name, const char *text) {
    struct buf path, got;
    buf_init(&path, alloc_heap());
    buf_init(&got, alloc_heap());
    platform_path_join(&path, folder, (str){name, strlen(name)});
    struct error err = {0};
    bool is = platform_file_read(buf_str(&path), &got, &err) == status_ok &&
              str_eq(buf_str(&got), (str){text, strlen(text)});
    buf_drop(&got);
    buf_drop(&path);
    return is;
}

static void plays_the_session_from_the_cast_server(void) {
    struct buf temp, dir, path;
    buf_init(&temp, alloc_heap());
    buf_init(&dir, alloc_heap());
    buf_init(&path, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err = {0};
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-cast-%llx", (unsigned long long)r);
    platform_path_join(&dir, buf_str(&temp), (str){leaf, (size_t)len});
    CHECK(platform_dir_create_all(buf_str(&dir), &err) == status_ok);
    // play here was off when this PC last ran
    platform_path_join(&path, buf_str(&dir), STR("play_here_off.json"));
    CHECK(platform_file_write(buf_str(&path), STR("true"), &err) == status_ok);

    struct fake_server s = {0};
    bool in_use = false;
    CHECK(platform_tcp_listen(0, &s.listener, &s.port, &in_use, &err) == status_ok);
    s.accepted = platform_queue_new(alloc_heap(), sizeof(struct platform_stream));
    s.seen = platform_queue_new(alloc_heap(), sizeof(struct seen));
    platform_mutex_init(&s.write_lock);
    CHECK(platform_thread_start(server_accept, &s, 0, "test-cast-server", &s.accepter, &err) == status_ok);
    char server[32];
    len = snprintf(server, sizeof server, "127.0.0.1:%u", (unsigned)s.port);
    str server_name = {server, (size_t)len};

    struct fake_devices d;
    fake_init(&d, "Speakers");
    struct vis_seen vis = {0};
    struct spt_cast_hooks hooks = {.vis_push = vis_push, .vis_stop = vis_stop, .ctx = &vis};
    struct spt_cast *c = alloc_c_malloc(alloc_heap(), sizeof(struct spt_cast), ALLOC_SITE);
    spt_cast_init_at(c, server_name, buf_str(&dir), STR("testpc"), STR("9.9.9"), fake_devices(&d), hooks,
                     alloc_heap());
    CHECK(!spt_cast_is_listening(c));
    CHECK(spt_cast_start(c, &err) == status_ok);

    // the hello, then this PC's own muting
    CHECK(server_next(&s));
    CHECK(server_got(&s, SPT_CAST_HELLO, "\"HostName\":\"testpc\",\"ID\":\"testpc\""));
    CHECK(server_got(&s, SPT_CAST_CLIENT_INFO, "{\"volume\":100,\"muted\":true}"));
    // the answer to the hello carries the server's stored muting, which this PC's replaces
    server_settings(&s, false);
    WAIT_FOR(spt_cast_clock_is_synced(&c->clock));
    CHECK(no_problem(spt_problem_audio));
    CHECK(!spt_cast_is_listening(c));
    spt_cast_set_muted(c, false);
    CHECK(server_got(&s, SPT_CAST_CLIENT_INFO, "{\"volume\":100,\"muted\":false}"));
    CHECK(file_is(buf_str(&dir), "play_here_off.json", "false"));
    CHECK(spt_cast_is_listening(c));

    // the audio opens the default output, which plays it in time and feeds the visualization
    server_codec(&s, 16);
    server_audio(&s);
    WAIT_FOR(fills_signal(&d));
    WAIT_FOR(atomic_load(&vis.pushes) > 0);
    CHECK(atomic_load(&vis.rate) == 48000);
    CHECK(fake_count(&d) == 1);

    // following something playing elsewhere is silent here until asked for
    spt_cast_set_following(c, true);
    CHECK(!spt_cast_is_listening(c));
    CHECK(fills_silence(&d));
    spt_cast_toggle_listening(c);
    CHECK(spt_cast_is_listening(c));
    CHECK(fills_signal(&d));
    spt_cast_toggle_listening(c);
    CHECK(!spt_cast_is_listening(c));
    spt_cast_set_following(c, false);
    CHECK(spt_cast_is_listening(c));
    WAIT_FOR(atomic_load(&vis.stops) > 0); // the two seconds have played

    // another PC mutes this one
    server_settings(&s, true);
    WAIT_FOR(!spt_cast_is_listening(c));
    // muted is set before the file is saved, on the cast's thread
    WAIT_FOR(file_is(buf_str(&dir), "play_here_off.json", "true"));
    spt_cast_toggle_listening(c);
    CHECK(server_got(&s, SPT_CAST_CLIENT_INFO, "\"muted\":false"));

    // the outputs: the default plays, others are chosen here and remembered
    struct platform_buf_list names;
    platform_buf_list_init(&names, alloc_heap());
    spt_cast_output_names(c, &names);
    CHECK(names.len == 1 && str_eq(buf_str(&names.items[0]), STR("Speakers")));
    platform_buf_list_drop(&names);
    CHECK(spt_cast_output_choice(c, STR("Speakers")) == spt_cast_output_default);
    CHECK(spt_cast_output_choice(c, STR("TV")) == spt_cast_output_off);
    spt_cast_toggle_output(c, STR("TV"));
    CHECK(spt_cast_output_choice(c, STR("TV")) == spt_cast_output_on);
    CHECK(file_is(buf_str(&dir), "outputs.json", "[\"TV\"]"));
    spt_cast_toggle_output(c, STR("Speakers"));
    CHECK(file_is(buf_str(&dir), "outputs.json", "[\"TV\"]"));
    spt_cast_toggle_output(c, STR("TV"));
    CHECK(file_is(buf_str(&dir), "outputs.json", "[]"));

    // quitting turns play here off on the way out
    spt_cast_leave(c);
    CHECK(server_got(&s, SPT_CAST_CLIENT_INFO, "\"muted\":true"));

    // a refusal ends the connection, which is tried again
    server_error(&s);
    struct buf want;
    buf_init(&want, alloc_heap());
    buf_format(&want, "No audio from the session on %s: the cast server refused: Unauthorized: not on the list",
               server);
    WAIT_FOR(problem_is(spt_problem_audio, buf_str(&want)));
    server_hang_up(&s);
    CHECK(server_next(&s));
    CHECK(server_got(&s, SPT_CAST_HELLO, "\"Version\":\"9.9.9\""));
    CHECK(server_got(&s, SPT_CAST_CLIENT_INFO, "\"muted\":false"));
    WAIT_FOR(no_problem(spt_problem_audio));

    // the stream must be 16-bit stereo
    server_settings(&s, false);
    server_codec(&s, 24);
    buf_clear(&want);
    buf_format(&want,
               "No audio from the session on %s: the cast server must stream 16-bit stereo, not "
               "Format { rate: 48000, channels: 2, bits: 24 }",
               server);
    WAIT_FOR(problem_is(spt_problem_audio, buf_str(&want)));
    server_hang_up(&s);
    CHECK(server_next(&s));

    spt_cast_drop(c);
    alloc_c_free(alloc_heap(), c, ALLOC_SITE);
    server_hang_up(&s);
    CHECK(fake_count(&d) == 0);
    platform_tcp_listener_stop(&s.listener);
    platform_thread_join(s.accepter);
    platform_tcp_listener_close(&s.listener);
    platform_queue_close(s.accepted);
    struct platform_stream left;
    while (platform_queue_try_recv(s.accepted, &left)) platform_stream_close(&left);
    platform_queue_unref(s.accepted);
    platform_queue_unref(s.seen);
    platform_mutex_finish(&s.write_lock);
    fake_drop(&d);
    spt_problem_clear(spt_problem_audio);
    CHECK(platform_dir_remove_all(buf_str(&dir), &err) == status_ok);
    buf_drop(&want);
    buf_drop(&path);
    buf_drop(&dir);
    buf_drop(&temp);
}

static void a_bad_port_is_a_problem(void) {
    struct fake_devices d;
    fake_init(&d, "Speakers");
    struct spt_cast *c = alloc_c_malloc(alloc_heap(), sizeof(struct spt_cast), ALLOC_SITE);
    spt_cast_init_at(c, STR("cast.home:70000"), STR(""), STR("testpc"), STR("9.9.9"), fake_devices(&d),
                     (struct spt_cast_hooks){0}, alloc_heap());
    struct error err = {0};
    CHECK(spt_cast_start(c, &err) == status_ok);
    WAIT_FOR(problem_is(spt_problem_audio,
                        STR("No audio from the session on cast.home:70000: number too large to fit in target type")));
    spt_cast_drop(c);
    alloc_c_free(alloc_heap(), c, ALLOC_SITE);
    spt_problem_clear(spt_problem_audio);
    fake_drop(&d);
    // nothing is asked of a cast that isn't there
    CHECK(!spt_cast_is_listening(nullptr));
    CHECK(spt_cast_output_choice(nullptr, STR("TV")) == spt_cast_output_off);
    spt_cast_toggle_listening(nullptr);
    spt_cast_set_muted(nullptr, true);
    spt_cast_leave(nullptr);
}

int main(void) {
    closes_without_audio_and_wakes_on_the_next();
    an_output_that_opens_late_plays_what_already_arrived();
    outputs_follow_the_devices();
    plays_the_session_from_the_cast_server();
    a_bad_port_is_a_problem();
    spt_problems_finish();
    return check_end("cast_test");
}

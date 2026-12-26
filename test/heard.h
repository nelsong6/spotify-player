// TRIAL ONLY, never to land: how long after a press the sound at a PC changes. The session's side (cast_serve.c) and a PC's
// (cast.c, cast_output.c, cast_sync.c) over a link to itself, with a made-up speaker that says when each piece of the
// song is heard, and a made-up player that writes as librespot does. What it found is printed, and it fails so that it is seen.
#include "../src/cast.h"
#include "../src/cast_os.h"
#include "../src/cast_serve.h"
#include "check.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/thread.h"

#include <retry.h>
#include <stdlib.h>
#include <string.h>

static struct allocator *heap;
static struct retry_stop *never;

static void nap(uint64_t ms) { (void)retry_pause(never, ms); }

// --- The made-up speaker: every 10 ms it takes 10 ms, heard 20 ms later

#define HEARD_MAX 60000
struct heard {
    int64_t at; // when its first frame is heard
    int song;   // 0: silence
    int from, to;
    float low, high; // the right side's: the song's level, all through it
};
static struct heard heard[HEARD_MAX];
static uint16_t first_volume = LIBRESPOT_MAX_VOLUME;
static atomic_size_t heard_count;
static atomic_int opens_ms; // how long the speaker takes to open
static atomic_int opened;

struct speaker {
    struct spt_cast_render render;
    struct platform_thread *thread;
    atomic_bool stop;
};

static int place_of(float v) { return (int)((v * 32768.0F - 500.0F) / 10.0F + 0.5F); }

static void speaker_run(void *arg) {
    struct speaker *s = arg;
    static float out[480 * 2];
    int64_t next = spt_cast_now_us();
    while (!atomic_load(&s->stop)) {
        const int64_t now = spt_cast_now_us();
        if (next > now) nap((uint64_t)((next - now) / 1000));
        s->render.fill(s->render.ctx, out, 480, 2, 20000 + (next - spt_cast_now_us()));
        const size_t n = atomic_load(&heard_count);
        if (n < HEARD_MAX) {
            struct heard *h = &heard[n];
            *h = (struct heard){.at = next + 20000, .low = 9.0F};
            for (size_t i = 0; i < 480; i++) {
                if (out[(2 * i) + 1] < h->low) h->low = out[(2 * i) + 1];
                if (out[(2 * i) + 1] > h->high) h->high = out[(2 * i) + 1];
            }
            // the first and the last frame that sound, and the song by the right side
            size_t a = 0, b = 480;
            while (a < 480 && out[2 * a] < 0.01F) a++;
            while (b > a && out[2 * (b - 1)] < 0.01F) b--;
            if (b > a + 8) {
                h->song = (int)((out[2 * b - 1] * 32768.0F / 1000.0F) + 0.5F);
                h->from = place_of(out[2 * (a + 4)]); // the first few are the resampler's, of what was written last
                h->to = place_of(out[2 * (b - 1)]);
                if (a > 0) h->at += (int64_t)a * 1000 / 48;
            }
            atomic_store(&heard_count, n + 1);
        }
        next += 10000;
    }
}

static bool dev_default(void *ctx, struct buf *out) {
    (void)ctx;
    buf_put(out, STR("made-up"));
    return true;
}
STATUS static enum status dev_names(void *ctx, struct platform_buf_list *out, struct error *err) {
    (void)ctx, (void)out, (void)err;
    return status_ok;
}
STATUS static enum status dev_open(void *ctx, str name, bool is_default, void **output, uint32_t *rate, size_t *channels,
                                   struct error *err) {
    (void)ctx, (void)name, (void)is_default, (void)err;
    nap((uint64_t)atomic_load(&opens_ms));
    *output = ALLOC_ZEROED(heap, struct speaker, 1);
    *rate = 48000;
    *channels = 2;
    return status_ok;
}
STATUS static enum status dev_start(void *ctx, void *output, struct spt_cast_render render, struct error *err) {
    (void)ctx;
    struct speaker *s = output;
    s->render = render;
    atomic_fetch_add(&opened, 1);
    return platform_thread_start(speaker_run, s, 0, "speaker", &s->thread, err);
}
static void dev_close(void *ctx, void *output) {
    (void)ctx;
    struct speaker *s = output;
    atomic_store(&s->stop, true);
    if (s->thread != nullptr) platform_thread_join(s->thread);
    // left as it is: a trial
}
static void *dev_watch(void *ctx, struct spt_cast_device_notice notice) {
    (void)ctx, (void)notice;
    return nullptr;
}
static void dev_unwatch(void *ctx, void *watch) { (void)ctx, (void)watch; }

static str where_here(void *ctx, struct retry_stop *stop) {
    (void)ctx, (void)stop;
    return STR("made-up");
}

// --- The made-up player: 1024 frames a packet; left says where in the song it is (10 for each ms), right which song

static struct spt_cast_server *server;
static struct librespot_sink sink;
static int song = 1;
static double place; // ms, of the next packet
static bool plays;

static void packet(void) {
    int16_t pcm[1024 * 2];
    for (size_t i = 0; i < 1024; i++) {
        const int ms = (int)(place + (double)i * 1000.0 / 44100.0) % 3000;
        pcm[2 * i] = (int16_t)(500 + ms * 10);
        pcm[2 * i + 1] = (int16_t)(song * 1000);
    }
    struct error err;
    CHECK(sink.write(sink.ctx, pcm, 1024 * 2, &err) == status_ok);
    place += 1024.0 * 1000.0 / 44100.0;
}
static void play_for(uint64_t ms) {
    const uint64_t end = platform_timer_ms() + ms;
    while (platform_timer_ms() < end) {
        if (plays) packet();
        else nap(2);
    }
}
static void drop(bool back) {
    const double unheard = plays ? (double)sink.drop(sink.ctx) * 1000.0 / 44100.0 : 0;
    (void)fprintf(stderr, "  [dropped %.1f ms, written to %.0f]\n", unheard, place);
    if (back) place -= unheard;
}
[[maybe_unused]] static void pause_it(void) {
    drop(true);
    plays = false;
    sink.stop(sink.ctx);
}
static void play_it(void) { plays = true; }
[[maybe_unused]] static void seek_to(double ms, uint64_t takes) {
    drop(false);
    nap(takes);
    place = ms;
}
[[maybe_unused]] static void next_song(uint64_t takes) {
    drop(false);
    nap(takes);
    song++;
    place = 0;
}

// --- What was heard after a press

// Every change from at on: where the song that sounds stops, and where it goes on, against where it had been.
[[maybe_unused]] static void tell(const char *what, int64_t at, int ms) {
    (void)fprintf(stderr, "%-34s", what);
    const size_t n = atomic_load(&heard_count);
    int last_song = 0, last_to = 0;
    bool sounds = false, first = true;
    int64_t since = 0;
    for (size_t i = 0; i < n; i++) {
        const struct heard *h = &heard[i];
        if (h->at < at) {
            if (h->song != 0) last_song = h->song, last_to = h->to;
            sounds = h->song != 0;
            since = h->at + 10000;
            continue;
        }
        if (h->at > at + (int64_t)ms * 1000) break;
        if (first) {
            (void)fprintf(stderr, sounds ? " plays;" : " silent;");
            first = false;
        }
        const int t = (int)((h->at - at) / 1000);
        if (h->at - since > 25000) (void)fprintf(stderr, " [no speaker %d ms]", (int)((h->at - since) / 1000));
        since = h->at + 10000;
        if (h->song == 0 && sounds) {
            (void)fprintf(stderr, " silent at %d (song %d heard to %d);", t, last_song, last_to);
            sounds = false;
        } else if (h->song != 0) {
            const int step = (h->from - last_to + 3000) % 3000;
            if (!sounds || h->song != last_song || (step > 6 && step < 2994)) {
                (void)fprintf(stderr, " %s at %d song %d from %d%s", sounds ? "JUMPS" : "sounds", t, h->song,
                                h->from, h->song == last_song ? "" : " (another song)");
                if (h->song == last_song) (void)fprintf(stderr, " (%+d ms)", step > 1500 ? step - 3000 : step);
                (void)fprintf(stderr, ";");
            }
            sounds = true;
            last_song = h->song;
            last_to = h->to;
        }
    }
    (void)fprintf(stderr, "\n");
}


// Every change of the level from at on, as a part of the whole.
[[maybe_unused]] static void levels(const char *what, int64_t at, int ms) {
    (void)fprintf(stderr, "%-34s", what);
    const size_t n = atomic_load(&heard_count);
    float low = -1.0F, high = -1.0F;
    const float whole = (float)song * 1000.0F / 32768.0F;
    for (size_t i = 0; i < n; i++) {
        const struct heard *h = &heard[i];
        if (h->at < at) {
            low = h->low, high = h->high;
            continue;
        }
        if (h->at > at + (int64_t)ms * 1000) break;
        if (h->low < low * 0.99F || h->low > low * 1.01F + 0.000002F || h->high < high * 0.99F || h->high > high * 1.01F + 0.000002F) {
            (void)fprintf(stderr, " %d: %.4f to %.4f;", (int)((h->at - at) / 1000), (double)(h->low / whole), (double)(h->high / whole));
        }
        low = h->low, high = h->high;
    }
    (void)fprintf(stderr, "\n");
}

static struct authclient_link *link;
static struct spt_cast cast;
static struct buf folder;

static uint64_t begin_ms = 900;

static void begin(const char *name) {
    heap = alloc_heap();
    never = retry_stop_new();
    struct error err;
    link = authclient_link_new(&(struct authclient_link_config){.self = STR("made-up")});
    CHECK(spt_cast_server_start(&(struct spt_cast_server_config){.a = heap, .link = link}, &server, &err) == status_ok);
    spt_cast_server_volume(server, first_volume);
    spt_cast_server_live(server, true);
    sink = spt_cast_server_sink(server);
    buf_init(&folder, heap);
    platform_temp_dir(&folder);
    buf_format(&folder, "/spt-heard-try-%s", name);
    CHECK(platform_dir_create_all(buf_str(&folder), &err) == status_ok);
    atomic_store(&opens_ms, 180);
    const struct spt_cast_session session = {.link = link, .where = where_here};
    const struct spt_cast_devices devices = {.default_name = dev_default, .names = dev_names, .open = dev_open,
                                             .start = dev_start, .close = dev_close, .watch = dev_watch,
                                             .unwatch = dev_unwatch};
    spt_cast_init_own(&cast, session, buf_str(&folder), STR("made-up"), STR("0"), devices, (struct spt_cast_hooks){0}, heap);
    CHECK(spt_cast_start(&cast, &err) == status_ok);
    nap(400); // its clock
    play_it();
    play_for(begin_ms);
}

// Fails, so that what it said is seen.
static int end(void) {
    (void)fprintf(stderr, "that is all\n");
    (void)fflush(stderr);
    _Exit(1);
}

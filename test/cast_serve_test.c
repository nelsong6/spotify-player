// The home cast over the PCs' link (src/cast_serve.c and src/cast.c, SES-1020's P13): three PCs' links in this
// process on loopback, as auth-client's link_test has them, a stand-in proving who each is. "one" holds the
// session first and "three" next; "two" plays it. The PCM is made up; the audio output is the test's own.
//
// - sync: two's clock is synced to the holder's over the link, and the chunks written to the holder's sink play at
//   two's output once their time comes;
// - mute: two muting itself, and the holder muting two (the PC list), each heard by the other;
// - the handover: the session stops running on one and starts on three; two's stream from one ends, it asks the
//   new holder, and plays three's.
#include "cast.h"
#include "cast_os.h"
#include "cast_serve.h"
#include "check.h"
#include "session_app.h"
#include "netclient.h"
#include "platform/core.h"
#include "problem.h"
#include "platform/file.h"
#include "platform/ipc.h"
#include "platform/system.h"
#include "platform/thread.h"

#include <stdatomic.h>
#include <string.h>

enum { ONE, TWO, THREE, PCS };
static const char *const names[PCS] = {"one", "two", "three"};

// The links' warnings, on stderr: why a link didn't come up.
static void say_fields(enum logline_level level, str message, const struct platform_log_field *fields, size_t count) {
    if (level < logline_level_warn) return;
    (void)fprintf(stderr, "%.*s", (int)message.len, message.ptr);
    for (size_t i = 0; i < count; i++) {
        (void)fprintf(stderr, " %.*s=%.*s", (int)fields[i].key.len, fields[i].key.ptr, (int)fields[i].value.len,
                      fields[i].value.ptr);
    }
    (void)fprintf(stderr, "\n");
}

static struct retry_stop *paused; // the test's own pauses

static void pause_ms(uint64_t ms) { (void)retry_pause(paused, ms); }

// Whether cond says true within ms, looked at every 20 ms.
static bool within(bool (*cond)(void), uint64_t ms) {
    for (uint64_t waited = 0; waited <= ms; waited += 20) {
        if (cond()) return true;
        pause_ms(20);
    }
    return false;
}

// --- Who each is: a stand-in (ix/auth's proof is tested there)

static uint64_t who_knows(void *ctx, str pc) {
    (void)ctx, (void)pc;
    return 1;
}

STATUS static enum status who_show(void *ctx, uint64_t since, str claim, struct buf *out, struct error *err) {
    (void)ctx, (void)since, (void)err;
    buf_put(out, claim);
    return status_ok;
}

STATUS static enum status who_check(void *ctx, str pc, str shown, str claim, struct error *err) {
    (void)ctx;
    if (!str_eq(shown, claim)) {
        error_set(err, "%.*s's proof isn't of this connection", (int)pc.len, pc.ptr);
        return status_failed;
    }
    return status_ok;
}

// --- The three links

struct pc {
    struct authclient_link *link;
    struct platform_tcp_listener door;
    uint16_t port;
    struct platform_thread *doorman;
};

static struct pc pcs[PCS];
static atomic_int visiting;

struct visit {
    struct pc *pc;
    struct platform_stream stream;
};

// A connection as ix's door serves it: its request read, 200 answered, the rest the link's.
static void visit_run(void *arg) {
    struct visit *v = arg;
    char head[256];
    size_t n = 0;
    struct error e = {};
    while (n < sizeof head && (n < 4 || memcmp(&head[n - 4], "\r\n\r\n", 4) != 0)) {
        size_t got = 0;
        if (platform_stream_read(v->stream, &head[n], 1, &got, &e) != status_ok || got == 0) break;
        n += got;
    }
    if (platform_stream_write_all(v->stream, STR("HTTP/1.1 200 OK\r\n\r\n"), &e) == status_ok) {
        authclient_link_serve(v->pc->link, v->stream, nullptr, nullptr);
    }
    platform_stream_close(&v->stream);
    ALLOC_DROP(alloc_heap(), v, 1);
    atomic_fetch_sub(&visiting, 1);
}

static void doorman_run(void *arg) {
    struct pc *pc = arg;
    struct platform_stream s;
    struct error e = {};
    while (platform_tcp_accept(&pc->door, &s, &e) == status_ok) {
        struct visit *v = ALLOC(alloc_heap(), struct visit, 1);
        *v = (struct visit){.pc = pc, .stream = s};
        atomic_fetch_add(&visiting, 1);
        struct platform_thread *t = nullptr;
        if (platform_thread_start(visit_run, v, 0, "visit", &t, &e) != status_ok) fault("%s", e.text);
        platform_thread_detach(t);
    }
}

static bool two_linked(void) {
    return authclient_link_up(pcs[TWO].link, str_from(names[ONE])) &&
           authclient_link_up(pcs[TWO].link, str_from(names[THREE])) &&
           authclient_link_up(pcs[ONE].link, str_from(names[TWO])) &&
           authclient_link_up(pcs[THREE].link, str_from(names[TWO]));
}

static void links_start(void) {
    const struct authclient_link_who who = {.ctx = pcs, .knows = who_knows, .show = who_show, .check = who_check};
    for (int i = 0; i < PCS; i++) {
        pcs[i].link = authclient_link_new(
            &(struct authclient_link_config){.self = str_from(names[i]), .who = who, .again_ms = 100});
    }
    // the two holders listen, and two dials both
    for (int i = ONE; i <= THREE; i += 2) {
        struct error e = {};
        bool in_use = false;
        if (platform_tcp_listen(0, &pcs[i].door, &pcs[i].port, &in_use, &e) != status_ok ||
            platform_thread_start(doorman_run, &pcs[i], 0, "doorman", &pcs[i].doorman, &e) != status_ok) {
            fault("%s", e.text);
        }
        authclient_link_open(pcs[i].link);
        if (authclient_link_dial(pcs[TWO].link, str_from(names[i]), STR("127.0.0.1"), pcs[i].port, &e) != status_ok) {
            fault("%s", e.text);
        }
    }
    CHECK(within(two_linked, 10000));
    if (!two_linked()) {
        (void)fprintf(stderr, "links: two-one %d, one-two %d, two-three %d, three-two %d\n",
                      authclient_link_up(pcs[TWO].link, STR("one")), authclient_link_up(pcs[ONE].link, STR("two")),
                      authclient_link_up(pcs[TWO].link, STR("three")), authclient_link_up(pcs[THREE].link, STR("two")));
    }
}

static void links_end(void) {
    for (int i = 0; i < PCS; i++) {
        authclient_link_undial(pcs[i].link);
        authclient_link_shut(pcs[i].link);
    }
    for (int i = ONE; i <= THREE; i += 2) {
        platform_tcp_listener_stop(&pcs[i].door);
        platform_thread_join(pcs[i].doorman);
        platform_tcp_listener_close(&pcs[i].door);
    }
    while (atomic_load(&visiting) > 0) pause_ms(10);
    for (int i = 0; i < PCS; i++) authclient_link_free(pcs[i].link);
}

// --- Where the session is, as two is told

static _Atomic int holder = ONE;

static str where(void *ctx, struct retry_stop *stop) {
    (void)stop;
    (void)ctx;
    return str_from(names[atomic_load(&holder)]);
}

// --- What each holder heard: the PCs playing it aloud

struct heard {
    struct platform_mutex lock;
    size_t count;
    bool two;
};

static struct heard heard_of[PCS];

static void heard(void *ctx, const str *pcs_aloud, size_t count) {
    struct heard *h = ctx;
    platform_mutex_lock(&h->lock);
    h->count = count;
    h->two = count == 1 && str_eq(pcs_aloud[0], STR("two"));
    platform_mutex_unlock(&h->lock);
}

static bool heard_two(int on) {
    struct heard *h = &heard_of[on];
    platform_mutex_lock(&h->lock);
    const bool two = h->two;
    platform_mutex_unlock(&h->lock);
    return two;
}

static bool heard_none(int on) {
    struct heard *h = &heard_of[on];
    platform_mutex_lock(&h->lock);
    const bool none = h->count == 0;
    platform_mutex_unlock(&h->lock);
    return none;
}

static bool one_hears_two(void) { return heard_two(ONE); }
static bool one_hears_none(void) { return heard_none(ONE); }
static bool three_hears_two(void) { return heard_two(THREE); }

// --- Two's audio output: one device, filled by the test

static struct {
    struct platform_mutex lock;
    bool open;
    bool started;
    struct spt_cast_render render;
} out;

static bool dev_default_name(void *ctx, struct buf *name) {
    (void)ctx;
    buf_put(name, STR("speakers"));
    return true;
}

STATUS static enum status dev_names(void *ctx, struct platform_buf_list *list, struct error *err) {
    (void)ctx, (void)err;
    platform_buf_list_push(list, STR("speakers"));
    return status_ok;
}

STATUS static enum status dev_open(void *ctx, str name, bool is_default, void **output, uint32_t *rate,
                                   size_t *channels, struct error *err) {
    (void)ctx, (void)name, (void)is_default, (void)err;
    platform_mutex_lock(&out.lock);
    out.open = true;
    platform_mutex_unlock(&out.lock);
    *output = &out;
    *rate = LIBRESPOT_SAMPLE_RATE;
    *channels = 2;
    return status_ok;
}

STATUS static enum status dev_start(void *ctx, void *output, struct spt_cast_render render, struct error *err) {
    (void)ctx, (void)output, (void)err;
    platform_mutex_lock(&out.lock);
    out.render = render;
    out.started = true;
    platform_mutex_unlock(&out.lock);
    return status_ok;
}

static void *dev_watch(void *ctx, struct spt_cast_device_notice notice) {
    (void)ctx, (void)notice;
    return nullptr; // no notices: the one device stays
}

static void dev_unwatch(void *ctx, void *watch) { (void)ctx, (void)watch; }

static void dev_close(void *ctx, void *output) {
    (void)ctx, (void)output;
    platform_mutex_lock(&out.lock);
    out.open = false;
    out.started = false;
    platform_mutex_unlock(&out.lock);
}

// What the speakers play now, 10 ms of it: whether any sample is near value (the session's PCM, as float).
static bool plays(float value) {
    float samples[441 * 2] = {};
    platform_mutex_lock(&out.lock);
    const bool started = out.started;
    if (started) out.render.fill(out.render.ctx, samples, 441, 2, 0);
    platform_mutex_unlock(&out.lock);
    bool found = false;
    for (size_t i = 0; i < 441U * 2U; i++) {
        const float d = samples[i] - value;
        found = found || (d < 0.001F && d > -0.001F);
    }
    return started && found;
}

// --- The holders' players: a steady tone of one value written to a holder's sink, paced by the sink

static struct {
    struct platform_thread *thread;
    struct librespot_sink sink;
    int16_t value;
    atomic_bool stop;
} writer;

static void writer_run(void *arg) {
    (void)arg;
    int16_t samples[441 * 2];
    for (size_t i = 0; i < 441U * 2U; i++) samples[i] = writer.value;
    writer.sink.start(writer.sink.ctx);
    while (!atomic_load(&writer.stop)) {
        struct error err = {};
        if (writer.sink.write(writer.sink.ctx, samples, 441U * 2U, &err) != status_ok) break;
    }
    writer.sink.stop(writer.sink.ctx);
}

static void writer_start(struct spt_cast_server *s, int16_t value) {
    writer.sink = spt_cast_server_sink(s);
    writer.value = value;
    atomic_store(&writer.stop, false);
    struct error err = {};
    if (platform_thread_start(writer_run, nullptr, 0, "writer", &writer.thread, &err) != status_ok) {
        fault("%s", err.text);
    }
}

static void writer_end(void) {
    atomic_store(&writer.stop, true);
    platform_thread_join(writer.thread);
}

static bool plays_one(void) { return plays(1000.0F / 32768.0F); }
static bool plays_three(void) { return plays(3000.0F / 32768.0F); }

static struct spt_cast cast;

// The holder's answer to `F`, as the session app's stands: counted, from two.
static atomic_int follows;

STATUS static enum status follow_asked(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    (void)ctx, (void)err;
    if (str_eq(q->from, STR("two"))) atomic_fetch_add(&follows, 1);
    return status_ok;
}

static bool two_unmuted(void) { return !atomic_load(&cast.mute.muted); }

static bool clock_synced(void) {
    if (!spt_cast_clock_is_synced(&cast.clock)) return false;
    // one process, one clock: the holder's time as two reckons it is its own, within a few ms
    const int64_t now = spt_cast_now_us();
    const int64_t off = spt_cast_clock_server_now(&cast.clock, now) - now;
    return off < 5000 && off > -5000;
}

int main(void) {
    paused = retry_stop_new();
    static const struct platform_upcalls upcalls = {.log_fields = say_fields};
    platform_set_upcalls(&upcalls);
    struct error crypto = {};
    if (netclient_crypto_start(&crypto) != status_ok) fault("%s", crypto.text);
    for (int i = 0; i < PCS; i++) platform_mutex_init(&heard_of[i].lock);
    platform_mutex_init(&out.lock);
    links_start();

    struct spt_cast_server *servers[PCS] = {};
    struct error err = {};
    for (int i = ONE; i <= THREE; i += 2) {
        const struct spt_cast_server_config config = {
            .a = alloc_heap(), .link = pcs[i].link, .heard = heard, .ctx = &heard_of[i]};
        CHECK(spt_cast_server_start(&config, &servers[i], &err) == status_ok);
    }
    spt_cast_server_live(servers[ONE], true);

    // two plays the session: one hears it
    struct buf folder;
    buf_init(&folder, alloc_heap());
    platform_temp_dir(&folder);
    buf_format(&folder, "%cspt-cast-%u", platform_path_separator(), (unsigned)platform_process_id());
    (void)platform_dir_create_all(buf_str(&folder), &err);
    const struct spt_cast_devices devices = {.default_name = dev_default_name,
                                             .names = dev_names,
                                             .open = dev_open,
                                             .start = dev_start,
                                             .close = dev_close,
                                             .watch = dev_watch,
                                             .unwatch = dev_unwatch};
    const struct spt_cast_session session = {.link = pcs[TWO].link, .where = where};
    spt_cast_init_own(&cast, session, buf_str(&folder), STR("two"), STR("test"), devices, (struct spt_cast_hooks){},
                     alloc_heap());
    CHECK(spt_cast_start(&cast, &err) == status_ok);
    CHECK(within(one_hears_two, 10000));

    // sync: two's clock follows one's, and one's PCM plays at two
    writer_start(servers[ONE], 1000);
    CHECK(within(clock_synced, 10000));
    CHECK(within(plays_one, 10000));

    // mute: two mutes itself, and one hears nobody; one unmutes two (the PC list), and two plays aloud again
    spt_cast_set_muted(&cast, true);
    CHECK(within(one_hears_none, 5000));
    CHECK(!plays_one()); // muted here: silence
    CHECK(spt_cast_server_mute(servers[ONE], STR("two"), false));
    CHECK(within(two_unmuted, 5000));
    CHECK(within(one_hears_two, 5000));
    CHECK(within(plays_one, 5000));
    CHECK(!spt_cast_server_mute(servers[ONE], STR("nobody"), true));

    // the handover: the session moves to three at the quiet moment; one's streams end and two asks three
    writer_end();
    atomic_store(&holder, THREE);
    spt_cast_server_live(servers[THREE], true);
    spt_cast_server_live(servers[ONE], false);
    CHECK(within(one_hears_none, 5000));
    CHECK(within(three_hears_two, 10000));
    writer_start(servers[THREE], 3000);
    CHECK(within(plays_three, 10000));
    writer_end();

    // a PC refused by one that doesn't hold it: a call made straight to one
    struct buf hello;
    buf_init(&hello, alloc_heap());
    spt_cast_hello(&hello, STR("two"), STR("two"), STR("test"), spt_cast_now_us());
    struct authclient_link_call call = {
        .pc = STR("one"), .kind = STR(SPT_CAST_KIND), .body = buf_str(&hello), .timeout_ms = 5000};
    CHECK(authclient_link_ask(pcs[TWO].link, &call, &err) != status_ok);
    CHECK(str_find(error_text(&err), STR("doesn't hold the session")) < error_text(&err).len);
    buf_drop(&hello);

    // `F`: two asks the holder to follow Spotify over the link; nothing answers it on one, and none without a holder
    authclient_link_answer(pcs[THREE].link, STR(SPT_SESSION_FOLLOW_KIND), follow_asked, nullptr);
    CHECK(spt_session_follow_ask(pcs[TWO].link, STR("three"), &err) == status_ok);
    CHECK(atomic_load(&follows) == 1);
    CHECK(spt_session_follow_ask(pcs[TWO].link, STR("one"), &err) != status_ok);
    CHECK(spt_session_follow_ask(pcs[TWO].link, STR(""), &err) != status_ok);
    CHECK(spt_session_follow_ask(nullptr, STR("three"), &err) != status_ok);
    authclient_link_answer(pcs[THREE].link, STR(SPT_SESSION_FOLLOW_KIND), nullptr, nullptr);

    spt_cast_leave(&cast);
    spt_cast_drop(&cast);
    spt_problems_finish();
    for (int i = ONE; i <= THREE; i += 2) spt_cast_server_end(servers[i]);
    links_end();
    (void)platform_dir_remove_all(buf_str(&folder), &err);
    buf_drop(&folder);
    platform_mutex_finish(&out.lock);
    for (int i = 0; i < PCS; i++) platform_mutex_finish(&heard_of[i].lock);
    retry_stop_free(paused);
    return check_end("cast_serve_test");
}

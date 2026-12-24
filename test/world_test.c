// spt in the one process (spotify_player.h, run.h's spt_run_world; ORD-698): spt run on a thread of
// its own with its World in process on a core's door, as entry starts an app. The core is the
// test's: it answers the pane channel as sessions' native panes do and counts the frames spt
// publishes. The session (the relay, the screen and the cast) is at a loopback address where nothing
// listens, so nothing leaves the PC and no audio device is ever opened (CI's Windows runs in session
// 0, with none). The test is only that spt starts, draws and ends without crashing. Every wait is
// bounded.
#include "check.h"
#include "language.h"
#include "logline.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/ipc.h"
#include "platform/system.h"
#include "platform/thread.h"
#include "problem.h"
#include "relay.h"
#include "run.h"
#include "save/save.h"
#include "saved.h"
#include "spotify_player.h"

// How long a test waits for what spt is to do (it draws every 32 ms).
#define WAIT_MS ((uint64_t)15000)

// --- The core -------------------------------------------------------------------------------------

struct core {
    struct platform_mutex lock;
    struct platform_cond changed;
    struct lang_outlet *outlet; // the pane channel's, once spt opens it
    bool hung_up;               // spt closed its pane
    size_t frames;
};

static struct core core;

// The pane's start, as sessions answers PaneUp in process: Started at 80x24.
static void core_open_locked(struct lang_envelope *e) {
    if (core.outlet != nullptr) lang_outlet_free(core.outlet);
    core.outlet = lang_envelope_outlet(e);
    core.hung_up = false;
    struct allocator *a = lang_outlet_allocator(core.outlet);
    struct lang_to_pane *to = lang_new(a, &lang_to_pane_desc);
    struct lang_pane_started *s = lang_new(a, &lang_pane_started_desc);
    s->pane = 5;
    s->size = lang_new(a, &lang_resize_desc);
    s->size->cols = 80;
    s->size->rows = 24;
    lang_to_pane_set_started(to, s);
    CHECK(lang_outlet_send(core.outlet, to));
}

// The door's post, on spt's threads: never waits but for the test's lock.
static void core_post(void *ctx, struct lang_envelope *e) {
    (void)ctx;
    platform_mutex_lock(&core.lock);
    enum lang_channel_step step = lang_envelope_step(e);
    if (step == lang_channel_opened && lang_envelope_channel(e) == (uint32_t)lang_channel_pane) {
        core_open_locked(e);
    } else if (step == lang_channel_frame) {
        struct lang_from_pane *f = lang_envelope_take_frame(e);
        if (f != nullptr) {
            core.frames++;
            lang_free(lang_envelope_allocator(e), &lang_from_pane_desc, f);
        }
    } else if (step == lang_channel_closed) {
        core.hung_up = true;
    }
    lang_envelope_free(e);
    platform_cond_broadcast(&core.changed);
    platform_mutex_unlock(&core.lock);
}

// Waits until spt has published a frame.
static bool core_wait_drawn(void) {
    uint64_t start = platform_timer_ms();
    platform_mutex_lock(&core.lock);
    while (core.frames == 0 && platform_timer_ms() - start < WAIT_MS) {
        (void)platform_cond_wait_ms(&core.changed, &core.lock, WAIT_MS - (platform_timer_ms() - start));
    }
    bool drawn = core.frames > 0;
    platform_mutex_unlock(&core.lock);
    return drawn;
}

static void core_key(const char *text) {
    platform_mutex_lock(&core.lock);
    struct allocator *a = core.outlet != nullptr ? lang_outlet_allocator(core.outlet) : alloc_heap();
    struct lang_key *k = lang_new(a, &lang_key_desc);
    lang_key_set_text(k, lang_str_copy(a, str_from(text)));
    struct lang_to_pane *to = lang_new(a, &lang_to_pane_desc);
    lang_to_pane_set_key(to, k);
    CHECK(core.outlet != nullptr && lang_outlet_send(core.outlet, to));
    platform_mutex_unlock(&core.lock);
}

// --- spt on its thread ------------------------------------------------------------------------------

static struct lang_door *door;
static struct buf folder, cache_folder, save_file;
static uint16_t nobody; // a loopback port nobody listens on: free a moment ago

struct spt_thread {
    struct lang_world *w;
    struct platform_thread *thread;
    int code;
    bool done; // under core.lock
};

static void spt_thread_run(void *arg) {
    struct spt_thread *t = arg;
    // as entry's app thread: the app's World is the thread's
    lang_world_set_current(t->w);
    const str args[] = {STR("-C"), buf_str(&cache_folder)};
    struct spt_run_places places = {.save = buf_str(&save_file), .screen = nobody};
    int code = spt_run_world(sizeof args / sizeof *args, args, t->w, &places);
    lang_world_set_current(nullptr);
    platform_mutex_lock(&core.lock);
    t->code = code;
    t->done = true;
    platform_cond_broadcast(&core.changed);
    platform_mutex_unlock(&core.lock);
}

// Starts spt with a World of its own on the door, its caller pane %5.
static void spt_start(struct spt_thread *t) {
    *t = (struct spt_thread){0};
    struct lang_app_caller caller = {.has_pane = true, .pane = 5, .instance = 1};
    struct lang_world_error werr;
    CHECK(lang_world_in_process(alloc_heap(), door, &caller, &t->w, &werr) == status_ok);
    struct error err;
    CHECK(platform_thread_start(spt_thread_run, t, 0, "spt", &t->thread, &err) == status_ok);
}

// Waits for spt's run to return (closing its World if it hasn't, so the thread always ends), and
// lets it go: its exit code.
static int spt_join(struct spt_thread *t) {
    uint64_t start = platform_timer_ms();
    platform_mutex_lock(&core.lock);
    while (!t->done && platform_timer_ms() - start < WAIT_MS) {
        (void)platform_cond_wait_ms(&core.changed, &core.lock, WAIT_MS - (platform_timer_ms() - start));
    }
    bool ended = t->done;
    platform_mutex_unlock(&core.lock);
    CHECK(ended);
    if (!ended) lang_world_close(t->w);
    platform_thread_join(t->thread);
    lang_world_free(t->w);
    return t->code;
}

// --- The test -------------------------------------------------------------------------------------

// spt starts in the world, takes its pane and draws in it, and `q` ends it cleanly: it returns 0 and
// hangs up its pane.
static void runs_in_its_pane(void) {
    struct spt_thread t;
    spt_start(&t);
    CHECK(core_wait_drawn());
    core_key("q");
    CHECK(spt_join(&t) == 0);
    platform_mutex_lock(&core.lock);
    CHECK(core.hung_up);
    platform_mutex_unlock(&core.lock);
}

// The world's log, as the test's stderr: what the platform says when a check fails (spt's own lines are
// in its log).
static void world_log(enum logline_level level, str text) {
    (void)fprintf(stderr, "spt %.*s: %.*s\n", (int)logline_level_name(level).len, logline_level_name(level).ptr,
                  (int)text.len, text.ptr);
}

// --- Set up ---------------------------------------------------------------------------------------

static void folders_up(void) {
    buf_init(&folder, alloc_heap());
    buf_init(&cache_folder, alloc_heap());
    buf_init(&save_file, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-world-%llx", (unsigned long long)r);
    platform_path_join(&folder, buf_str(&temp), (str){leaf, (size_t)len});
    buf_drop(&temp);
    platform_path_join(&cache_folder, buf_str(&folder), STR("cache"));
    platform_path_join(&save_file, buf_str(&folder), STR("spotify-player.save"));
    CHECK(platform_dir_create_all(buf_str(&folder), &err) == status_ok);
    // the session where nothing listens: a setting changed in spt's save, as one changed while ix ran
    struct spt_save save = {0};
    struct platform_tcp_listener was;
    bool in_use = false;
    CHECK(platform_tcp_listen(0, &was, &nobody, &in_use, &err) == status_ok);
    platform_tcp_listener_close(&was);
    struct buf server, session;
    buf_init(&server, alloc_heap());
    buf_format(&server, "127.0.0.1:%u", (unsigned)nobody);
    spt_settings_set_cast_server(alloc_heap(), &save, buf_str(&server));
    buf_drop(&server);
    buf_init(&session, alloc_heap());
    platform_path_join(&session, buf_str(&folder), STR("last_session.json")); // not Nelson's own, on the NAS
    spt_settings_set_session_file(alloc_heap(), &save, buf_str(&session));
    buf_drop(&session);
    struct save_file f;
    bool held = false;
    CHECK(save_open_at(buf_str(&save_file), spt_save_declaration, &f, &held, &err) == status_ok);
    CHECK(save_write(&f, &spt_save_desc, &save, &err) == status_ok);
    CHECK(save_flush(&f, &err) == status_ok);
    save_close(&f);
    lang_clear(alloc_heap(), &spt_save_desc, &save);
    // the test's own saves and secrets, never the PC's
    platform_saves_dir_for_test();
    secrets_for_test();
}

static void folders_down(void) {
    // the test's secrets let go of, their save closed
    secrets_for_test();
    struct error err;
    CHECK(platform_dir_remove_all(buf_str(&folder), &err) == status_ok);
    buf_drop(&folder);
    buf_drop(&cache_folder);
    buf_drop(&save_file);
}

int main(void) {
    struct platform_upcalls calls = {.log = world_log};
    platform_set_upcalls(&calls);
    folders_up();
    platform_mutex_init(&core.lock);
    platform_cond_init(&core.changed);
    door = lang_door_new(alloc_heap(), core_post, nullptr);

    runs_in_its_pane();

    lang_door_close(door, STR("the test is over"));
    if (core.outlet != nullptr) lang_outlet_free(core.outlet);
    lang_door_free(door);
    platform_cond_finish(&core.changed);
    platform_mutex_finish(&core.lock);
    folders_down();
    spt_problems_finish();
    struct platform_upcalls none = {0};
    platform_set_upcalls(&none);
    return check_end("world_test");
}

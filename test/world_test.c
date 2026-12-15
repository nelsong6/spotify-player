// spt in the one process (spotify_player.h, run.h's spt_run_world; ORD-698): spt run on a thread of
// its own with its World in process on a core's door, as entry starts an app. The core is the
// test's: it answers the pane channel as sessions' native panes do and lays each frame spt
// publishes on a screen of cells. The relay is the recorded one (fake_relay.h); the session's
// screen and cast are at a loopback address where nothing listens, so no audio device is ever
// opened (CI's Windows runs in session 0, with none). Every wait is bounded.
#include "cli.h"
#include "fake_relay.h"
#include "language.h"
#include "logline.h"
#include "platform/file.h"
#include "platform/system.h"
#include "problem.h"
#include "run.h"
#include "saved.h"
#include "spotify_player.h"

#define MAX_COLS 120
#define MAX_ROWS 40
// How long a test waits for what spt is to do (it draws every 32 ms).
#define WAIT_MS ((uint64_t)15000)

// --- The core -------------------------------------------------------------------------------------

struct core {
    struct platform_mutex lock;
    struct platform_cond changed;
    struct lang_outlet *outlet; // the pane channel's, once spt opens it
    bool refuse;                // answers the pane with Refused
    bool hung_up;               // spt closed its pane
    uint32_t cols, rows;
    char screen[MAX_ROWS][MAX_COLS + 1];
    size_t frames;
};

static struct core core;

static void core_clear_locked(void) {
    for (uint32_t y = 0; y < MAX_ROWS; y++) {
        memset(core.screen[y], ' ', MAX_COLS);
        core.screen[y][core.cols] = 0;
    }
}

// A frame's Runs laid on the screen (its other ops have nothing a test reads).
static void core_lay_locked(const struct lang_draw *d) {
    for (size_t i = 0; i < d->ops.len; i++) {
        const struct lang_run *r = lang_draw_op_get_run(&d->ops.items[i]);
        for (size_t k = 0; r != nullptr && k < r->cells.len; k++) {
            uint32_t x = r->col + (uint32_t)k;
            if (r->row >= core.rows || x >= core.cols) continue;
            str text = r->cells.items[k].text;
            // a cell of one printable ASCII character is itself; any other is '?'
            char c = text.len == 1 ? text.ptr[0] : '?';
            if (c < ' ' || c > '~') c = '?';
            core.screen[r->row][x] = text.len == 0 ? ' ' : c;
        }
    }
}

// The pane's start, as sessions answers PaneUp in process: Started at the core's size, or Refused.
static void core_open_locked(struct lang_envelope *e) {
    if (core.outlet != nullptr) lang_outlet_free(core.outlet);
    core.outlet = lang_envelope_outlet(e);
    core.hung_up = false;
    struct allocator *a = lang_outlet_allocator(core.outlet);
    struct lang_to_pane *to = lang_new(a, &lang_to_pane_desc);
    if (core.refuse) {
        struct lang_pane_refused *r = lang_new(a, &lang_pane_refused_desc);
        r->message = lang_str_copy(a, STR("the app's pane isn't a native pane"));
        lang_to_pane_set_refused(to, r);
    } else {
        struct lang_pane_started *s = lang_new(a, &lang_pane_started_desc);
        s->pane = 5;
        s->size = lang_new(a, &lang_resize_desc);
        s->size->cols = core.cols;
        s->size->rows = core.rows;
        lang_to_pane_set_started(to, s);
    }
    CHECK(lang_outlet_send(core.outlet, to));
    if (core.refuse) lang_outlet_end(core.outlet);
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
            const struct lang_draw *d = lang_from_pane_get_draw(f);
            if (d != nullptr) core_lay_locked(d);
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

// The hold's changed: an app reached its stopping spot.
static void core_changed(void *ctx) {
    (void)ctx;
    platform_mutex_lock(&core.lock);
    platform_cond_broadcast(&core.changed);
    platform_mutex_unlock(&core.lock);
}

static bool core_shows_locked(const char *text) {
    for (uint32_t y = 0; y < core.rows; y++) {
        if (strstr(core.screen[y], text) != nullptr) return true;
    }
    return false;
}

static void core_print_locked(void) {
    (void)fprintf(stderr, "screen (%u frames):\n", (unsigned)core.frames);
    for (uint32_t y = 0; y < core.rows; y++) (void)fprintf(stderr, "|%s|\n", core.screen[y]);
}

// Waits until a row of the screen holds text.
static bool core_wait_shows(const char *text) {
    uint64_t start = platform_timer_ms();
    platform_mutex_lock(&core.lock);
    bool shown = core_shows_locked(text);
    while (!shown && platform_timer_ms() - start < WAIT_MS) {
        (void)platform_cond_wait_ms(&core.changed, &core.lock, WAIT_MS - (platform_timer_ms() - start));
        shown = core_shows_locked(text);
    }
    if (!shown) {
        (void)fprintf(stderr, "expected on the screen: %s\n", text);
        core_print_locked();
    }
    platform_mutex_unlock(&core.lock);
    return shown;
}

// Whether anything is drawn at or past column from: what a wider pane shows.
static bool core_drawn_past_locked(uint32_t from) {
    for (uint32_t y = 0; y < core.rows; y++) {
        for (uint32_t x = from; x < core.cols; x++) {
            if (core.screen[y][x] != ' ') return true;
        }
    }
    return false;
}

static bool core_wait_drawn_past(uint32_t from) {
    uint64_t start = platform_timer_ms();
    platform_mutex_lock(&core.lock);
    bool drawn = core_drawn_past_locked(from);
    while (!drawn && platform_timer_ms() - start < WAIT_MS) {
        (void)platform_cond_wait_ms(&core.changed, &core.lock, WAIT_MS - (platform_timer_ms() - start));
        drawn = core_drawn_past_locked(from);
    }
    if (!drawn) core_print_locked();
    platform_mutex_unlock(&core.lock);
    return drawn;
}

// The core says to to the pane.
static void core_say(struct lang_to_pane *to) {
    platform_mutex_lock(&core.lock);
    CHECK(core.outlet != nullptr && lang_outlet_send(core.outlet, to));
    platform_mutex_unlock(&core.lock);
}

static struct allocator *core_allocator(void) {
    platform_mutex_lock(&core.lock);
    struct allocator *a = core.outlet != nullptr ? lang_outlet_allocator(core.outlet) : alloc_heap();
    platform_mutex_unlock(&core.lock);
    return a;
}

static void core_key(const char *text) {
    struct allocator *a = core_allocator();
    struct lang_key *k = lang_new(a, &lang_key_desc);
    lang_key_set_text(k, lang_str_copy(a, str_from(text)));
    struct lang_to_pane *to = lang_new(a, &lang_to_pane_desc);
    lang_to_pane_set_key(to, k);
    core_say(to);
}

// The pane resized: the screen starts again at the new size, which spt draws whole.
static void core_resize(uint32_t cols, uint32_t rows) {
    platform_mutex_lock(&core.lock);
    core.cols = cols;
    core.rows = rows;
    core_clear_locked();
    platform_mutex_unlock(&core.lock);
    struct allocator *a = core_allocator();
    struct lang_resize *r = lang_new(a, &lang_resize_desc);
    r->cols = cols;
    r->rows = rows;
    struct lang_to_pane *to = lang_new(a, &lang_to_pane_desc);
    lang_to_pane_set_resize(to, r);
    core_say(to);
}

// --- spt on its thread ------------------------------------------------------------------------------

static struct lang_door *door;
static struct buf folder, config_folder, cache_folder, key_file, save_file, base;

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
    const str args[] = {STR("-c"), buf_str(&config_folder), STR("-C"), buf_str(&cache_folder)};
    struct spt_run_places places = {.save = buf_str(&save_file), .relay = buf_str(&base), .relay_key = buf_str(&key_file)};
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
    // what the screen shows from now on is this run's: its pane opens at the first size
    platform_mutex_lock(&core.lock);
    core.cols = 80;
    core.rows = 24;
    core_clear_locked();
    platform_mutex_unlock(&core.lock);
    struct lang_app_caller caller = {.has_pane = true, .pane = 5, .instance = 1};
    struct lang_world_error werr;
    CHECK(lang_world_in_process(alloc_heap(), door, &caller, &t->w, &werr) == status_ok);
    struct error err;
    CHECK(platform_thread_start(spt_thread_run, t, 0, "spt", &t->thread, &err) == status_ok);
}

// Waits up to ms for spt's run to return: whether it did.
static bool spt_ended_within(struct spt_thread *t, uint64_t ms) {
    uint64_t start = platform_timer_ms();
    platform_mutex_lock(&core.lock);
    while (!t->done && platform_timer_ms() - start < ms) {
        (void)platform_cond_wait_ms(&core.changed, &core.lock, ms - (platform_timer_ms() - start));
    }
    bool done = t->done;
    platform_mutex_unlock(&core.lock);
    return done;
}

// Waits for spt's run to return (closing its World if it hasn't, so the thread always ends), and
// lets it go: its exit code.
static int spt_join(struct spt_thread *t) {
    bool ended = spt_ended_within(t, WAIT_MS);
    CHECK(ended);
    if (!ended) lang_world_close(t->w);
    platform_thread_join(t->thread);
    lang_world_free(t->w);
    return t->code;
}

// Whether the relay was sent line (in any order: the workers take requests side by side).
static bool fake_got(const char *line) {
    platform_mutex_lock(&fake.lock);
    bool got = str_find(buf_str(&fake.log), str_from(line)) < fake.log.len;
    if (!got) {
        (void)fprintf(stderr, "requests:\n%.*s---- expected among them: %s", (int)fake.log.len, fake.log.ptr, line);
    }
    platform_mutex_unlock(&fake.lock);
    return got;
}

static bool saved_open(void) {
    bool open = false;
    struct error err;
    CHECK(spt_saved_open(buf_str(&save_file), &open, alloc_heap(), &err) == status_ok);
    return open;
}

static void library_routes(void) {
    ROUTES({"GET /v1/me/", 200, "{\"id\":\"someone\",\"display_name\":\"Some One\",\"type\":\"user\"}"},
           {"GET /v1/me/playlists?market=from_token&limit=50&offset=0", 200, "{\"items\":[],\"total\":0}"},
           {"GET /v1/me/albums?market=from_token&limit=50&offset=0", 200, "{\"items\":[],\"total\":0}"},
           {"GET /v1/me/following?type=artist", 200, "{\"artists\":{\"items\":[],\"next\":null}}"});
}

// --- The tests ------------------------------------------------------------------------------------

// spt opens its pane on its World, draws the library into it, draws it again at the pane's new
// size, and takes its keys from the pane: `q` ends it, hangs up its pane and writes it closed.
static void draws_in_its_pane(void) {
    library_routes();
    struct spt_thread t;
    spt_start(&t);
    CHECK(core_wait_shows("Playlists"));
    core_resize(110, 30);
    CHECK(core_wait_drawn_past(100));
    CHECK(core_wait_shows("Playlists"));
    core_key("q");
    CHECK(spt_join(&t) == 0);
    platform_mutex_lock(&core.lock);
    CHECK(core.hung_up);
    platform_mutex_unlock(&core.lock);
    CHECK(!saved_open());
    CHECK(fake_got("GET /v1/me/ [key-one] - \n"));
}

// The move holds spt at the top of its loop's turn: the door's hold comes ready while spt runs, and
// a key sent while it's held waits until the hold ends.
static void held_at_its_turn(void) {
    library_routes();
    struct spt_thread t;
    spt_start(&t);
    CHECK(core_wait_shows("Playlists"));
    lang_door_hold(door, core_changed, nullptr);
    uint64_t start = platform_timer_ms();
    bool ready = lang_door_hold_ready(door);
    while (!ready && platform_timer_ms() - start < WAIT_MS) {
        platform_mutex_lock(&core.lock);
        // changed wakes this; the bound only guards a wake that came between the two looks
        (void)platform_cond_wait_ms(&core.changed, &core.lock, 50);
        platform_mutex_unlock(&core.lock);
        ready = lang_door_hold_ready(door);
    }
    CHECK(ready);
    core_key("q");
    CHECK(!spt_ended_within(&t, 500));
    lang_door_release(door);
    CHECK(spt_join(&t) == 0);
    CHECK(!saved_open());
}

// entry's stop closes the World: the pane's channel ends, spt's run returns 0, and its save still
// says open, so the next start restores it.
static void a_stop_leaves_it_open(void) {
    library_routes();
    struct spt_thread t;
    spt_start(&t);
    CHECK(core_wait_shows("Playlists"));
    lang_world_close(t.w);
    CHECK(spt_join(&t) == 0);
    CHECK(saved_open());
    // started again, it restores and runs as before
    spt_start(&t);
    CHECK(core_wait_shows("Playlists"));
    core_key("q");
    CHECK(spt_join(&t) == 0);
    CHECK(!saved_open());
}

// A command run in the same process reaches the open spt: it reads what is on its screen, and quits
// it as `q` does.
static void a_command_reaches_it(void) {
    library_routes();
    struct spt_thread t;
    spt_start(&t);
    CHECK(core_wait_shows("Playlists"));
    struct spt_cli_request r;
    spt_cli_request_init(&r, alloc_heap());
    r.kind = spt_cli_get_key;
    r.key = spt_cli_key_app;
    struct buf data;
    buf_init(&data, alloc_process());
    struct error err;
    CHECK(spt_cli_ask(&r, &data, &err) == spt_cli_answered);
    CHECK(str_find(buf_str(&data), STR("Playlists")) < data.len);
    const str quit[] = {STR("-c"), buf_str(&config_folder), STR("-C"), buf_str(&cache_folder), STR("quit")};
    CHECK(spt_run_world(sizeof quit / sizeof quit[0], quit, nullptr, nullptr) == 0);
    CHECK(spt_join(&t) == 0);
    CHECK(!saved_open());
    // closed: nobody answers
    CHECK(spt_cli_ask(&r, &data, &err) == spt_cli_nobody);
    buf_drop(&data);
    spt_cli_request_drop(&r);
}

// One spt in the process: a second start while one runs ends at once with 1; and a pane the world
// refuses ends spt with 1 rather than taking ix.exe's console.
static void one_in_the_process(void) {
    library_routes();
    struct spt_thread first, second;
    spt_start(&first);
    CHECK(core_wait_shows("Playlists"));
    spt_start(&second);
    CHECK(spt_join(&second) == 1);
    core_key("q");
    CHECK(spt_join(&first) == 0);

    platform_mutex_lock(&core.lock);
    core.refuse = true;
    platform_mutex_unlock(&core.lock);
    spt_start(&second);
    CHECK(spt_join(&second) == 1);
    platform_mutex_lock(&core.lock);
    core.refuse = false;
    platform_mutex_unlock(&core.lock);
}

// Outside the world (no World of the thread's) spt_world_app is spt as its own program.
static void outside_the_world(void) {
    library_routes();
    const str args[] = {STR("--version")};
    CHECK(spt_world_app(args, 1, nullptr) == 0);
    // it printed its version and asked the relay nothing
    CHECK(fake_log_is(""));
}

// The world's log, as the test's stderr: what spt says when a check fails.
static void world_log(enum logline_level level, str text) {
    (void)fprintf(stderr, "spt %.*s: %.*s\n",(int)logline_level_name(level).len, logline_level_name(level).ptr,
                  (int)text.len, text.ptr);
}

// --- Set up ---------------------------------------------------------------------------------------

static void folders_up(void) {
    buf_init(&folder, alloc_heap());
    buf_init(&config_folder, alloc_heap());
    buf_init(&cache_folder, alloc_heap());
    buf_init(&key_file, alloc_heap());
    buf_init(&save_file, alloc_heap());
    buf_init(&base, alloc_heap());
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
    platform_path_join(&config_folder, buf_str(&folder), STR("config"));
    platform_path_join(&cache_folder, buf_str(&folder), STR("cache"));
    platform_path_join(&key_file, buf_str(&folder), STR("relay.key"));
    platform_path_join(&save_file, buf_str(&folder), STR("spotify-player.save"));
    CHECK(platform_dir_create_all(buf_str(&config_folder), &err) == status_ok);
    // the session where nothing listens
    struct buf app_toml;
    buf_init(&app_toml, alloc_heap());
    platform_path_join(&app_toml, buf_str(&config_folder), STR("app.toml"));
    CHECK(platform_file_write(buf_str(&app_toml), STR("cast_server = \"127.0.0.1\"\n"), &err) ==
          status_ok);
    buf_drop(&app_toml);
    CHECK(platform_file_write(buf_str(&key_file), STR("key-one"), &err) == status_ok);
    fake.key = "key-one";
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)fake.port);
}

static void folders_down(void) {
    struct error err;
    CHECK(platform_dir_remove_all(buf_str(&folder), &err) == status_ok);
    buf_drop(&folder);
    buf_drop(&config_folder);
    buf_drop(&cache_folder);
    buf_drop(&key_file);
    buf_drop(&save_file);
    buf_drop(&base);
}

int main(void) {
    struct platform_upcalls calls = {.log = world_log};
    platform_set_upcalls(&calls);
    fake_start();
    folders_up();
    platform_mutex_init(&core.lock);
    platform_cond_init(&core.changed);
    door = lang_door_new(alloc_heap(), core_post, nullptr);

    draws_in_its_pane();
    held_at_its_turn();
    a_stop_leaves_it_open();
    a_command_reaches_it();
    one_in_the_process();
    outside_the_world();

    lang_door_close(door, STR("the test is over"));
    if (core.outlet != nullptr) lang_outlet_free(core.outlet);
    lang_door_free(door);
    platform_cond_finish(&core.changed);
    platform_mutex_finish(&core.lock);
    folders_down();
    fake_stop();
    spt_problems_finish();
    struct platform_upcalls none = {0};
    platform_set_upcalls(&none);
    return check_end("world_test");
}

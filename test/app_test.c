// The app's runner against the recorded relay (fake_relay.h) and ix/tui's test backend: what it asks
// for when it starts, its loop's draws and keys, and the lines the logs page keeps. Nothing calls
// Spotify, and no terminal is taken.
#include "app.h"
#include "fake_relay.h"
#include "platform/file.h"
#include "platform/system.h"
#include "tui_event.h"

static struct spt_configs configs;
static struct buf base, key_path;

static void configs_up(void) {
    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, alloc_heap());
    spt_keymap_config_default(&configs.keymap, alloc_heap());
    spt_theme_config_default(&configs.theme, alloc_heap());
    buf_init(&configs.config_folder, alloc_heap());
    buf_init(&configs.cache_folder, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-app-%llx", (unsigned long long)r);
    platform_path_join(&configs.cache_folder, buf_str(&temp), (str){leaf, (size_t)len});
    platform_path_join(&configs.config_folder, buf_str(&configs.cache_folder), STR("config"));
    buf_drop(&temp);
    CHECK(platform_dir_create_all(buf_str(&configs.config_folder), &err) == status_ok);
    buf_init(&key_path, alloc_heap());
    spt_relay_key_path(&key_path, spt_session_folder(&configs));
    CHECK(platform_file_write(buf_str(&key_path), STR("key-one"), &err) == status_ok);
    fake.key = "key-one";
    buf_init(&base, alloc_heap());
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)fake.port);
}

static void configs_down(void) {
    struct error err;
    CHECK(platform_dir_remove_all(buf_str(&configs.cache_folder), &err) == status_ok);
    buf_drop(&base);
    buf_drop(&key_path);
    spt_app_config_drop(&configs.app);
    spt_keymap_config_drop(&configs.keymap);
    spt_theme_config_drop(&configs.theme);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
}

// Whether the relay was sent line (in any order: the workers take requests side by side).
static bool fake_got(const char *line) {
    platform_mutex_lock(&fake.lock);
    bool got = str_find(buf_str(&fake.log), str_from(line)) < fake.log.len;
    if (!got) (void)fprintf(stderr, "requests:\n%.*s---- expected among them: %s\n", (int)fake.log.len, fake.log.ptr, line);
    platform_mutex_unlock(&fake.lock);
    return got;
}

static struct spt_app *socket_app;

static void record_socket(void *ctx, struct spt_app *app) {
    (void)ctx;
    socket_app = app;
}

static void push_key(struct spt_app *app, uint32_t ch) {
    struct tui_event ev = {.kind = tui_event_key, .key = tui_key_new(tui_char(ch), 0)};
    CHECK(platform_queue_send(app->inputs, &ev));
}

static void push_resize(struct spt_app *app, uint16_t width, uint16_t height) {
    struct tui_event ev = {.kind = tui_event_resize, .width = width, .height = height};
    CHECK(platform_queue_send(app->inputs, &ev));
}

// Whether a row of the screen last drawn holds text, without printing the screen when it doesn't.
static bool screen_shows_quietly(struct spt_app *app, const char *text) {
    struct platform_buf_list rows;
    platform_buf_list_init(&rows, alloc_heap());
    spt_app_screen(app, &rows);
    bool found = false;
    for (size_t i = 0; i < rows.len && !found; i++) {
        found = str_find(buf_str(&rows.items[i]), str_from(text)) < rows.items[i].len;
    }
    platform_buf_list_drop(&rows);
    return found;
}

// Whether a row of the screen last drawn holds text.
static bool screen_shows(struct spt_app *app, const char *text) {
    struct platform_buf_list rows;
    platform_buf_list_init(&rows, alloc_heap());
    spt_app_screen(app, &rows);
    bool found = false;
    for (size_t i = 0; i < rows.len && !found; i++) {
        found = str_find(buf_str(&rows.items[i]), str_from(text)) < rows.items[i].len;
    }
    if (!found) {
        (void)fprintf(stderr, "screen:\n");
        for (size_t i = 0; i < rows.len; i++) {
            (void)fprintf(stderr, "%.*s\n", (int)rows.items[i].len, rows.items[i].ptr);
        }
    }
    platform_buf_list_drop(&rows);
    return found;
}

// The test's own save file, in the cache folder.
static void save_path(struct buf *out) {
    buf_init(out, alloc_heap());
    platform_path_join(out, buf_str(&configs.cache_folder), STR("spotify-player.save"));
    struct error err;
    if (platform_file_exists(buf_str(out))) (void)platform_file_remove(buf_str(out), &err);
}

// Whether spt's save says it was open.
static bool saved_open(const struct buf *path) {
    bool open = false;
    struct error err;
    CHECK(spt_saved_open(buf_str(path), &open, alloc_heap(), &err) == status_ok);
    return open;
}

static size_t screen_rows(struct spt_app *app) {
    struct platform_buf_list rows;
    platform_buf_list_init(&rows, alloc_heap());
    spt_app_screen(app, &rows);
    size_t n = rows.len;
    platform_buf_list_drop(&rows);
    return n;
}

// Starting asks for the user and starts the socket; the loop's first step loads the library, as a
// PC does the first time the page is seen; it draws, takes the keys queued, and ends at `q`, which
// writes spt closed in its save (with the mouse left to the terminal by `M`).
static void runs(void) {
    ROUTES({"GET /v1/me/", 200, "{\"id\":\"someone\",\"display_name\":\"Some One\",\"type\":\"user\"}"},
           {"GET /v1/me/playlists?market=from_token&limit=50&offset=0", 200, "{\"items\":[],\"total\":0}"},
           {"GET /v1/me/albums?market=from_token&limit=50&offset=0", 200, "{\"items\":[],\"total\":0}"},
           {"GET /v1/me/following?type=artist", 200, "{\"artists\":{\"items\":[],\"next\":null}}"});
    struct spt_app app;
    spt_app_init_at(&app, &configs, buf_str(&base), buf_str(&key_path), alloc_heap());
    struct error err;
    socket_app = nullptr;
    CHECK(spt_app_start(&app, (struct spt_app_hooks){.start_socket = record_socket}, &err) == status_ok);
    CHECK(socket_app == &app);
    CHECK(screen_rows(&app) == 0);
    struct buf path;
    save_path(&path);
    CHECK(spt_app_save(&app, buf_str(&path), false, &err) == status_ok);

    struct tui_test_backend backend;
    tui_test_backend_init(&backend, alloc_heap(), 100, 30);
    struct tui_terminal terminal;
    CHECK(tui_terminal_init(&terminal, alloc_heap(), &backend.base, (struct tui_viewport){0}, &err) == status_ok);
    // a terminal more than 2.3 times as wide as tall, then a tall one
    push_resize(&app, 100, 30);
    push_resize(&app, 200, 30);
    push_key(&app, 'M');
    push_key(&app, 'q');
    CHECK(spt_app_loop(&app, &terminal, false, &err) == status_ok);
    CHECK(app.state.ui.orientation == spt_orientation_horizontal);
    CHECK(!app.state.ui.is_running);
    CHECK(screen_rows(&app) == 30);
    CHECK(screen_shows(&app, "Playlists"));
    CHECK(app.client.library_loaded);
    CHECK(!app.state.ui.mouse_capture);

    // the logs page's lines are kept while the app is
    spt_log(spt_log_info, "app test line");
    struct platform_buf_list lines;
    platform_buf_list_init(&lines, alloc_heap());
    spt_log_lines_copy(&app.logs, &lines);
    CHECK(lines.len > 0 && str_find(buf_str(&lines.items[lines.len - 1]), STR("app test line")) <
                               lines.items[lines.len - 1].len);
    platform_buf_list_drop(&lines);

    tui_terminal_drop(&terminal);
    tui_test_backend_drop(&backend);
    // dropping it handles the requests already sent
    spt_app_drop(&app);
    CHECK(fake_got("GET /v1/me/ [key-one] - \n"));
    CHECK(fake_got("GET /v1/me/playlists?market=from_token&limit=50&offset=0 [key-one] - \n"));
    CHECK(fake_got("GET /v1/me/albums?market=from_token&limit=50&offset=0 [key-one] - \n"));
    CHECK(fake_got("GET /v1/me/following?type=artist [key-one] - \n"));
    CHECK(!saved_open(&path));
    buf_drop(&path);
}

// The terminal's events are taken in order between draws: a tall terminal turns the layout, and
// the loop ends when its queue is closed (the host's end) as at `q`, leaving spt open in its save,
// so entry starts it again.
static void events_between_draws(void) {
    ROUTES({"GET /v1/me/", 200, "{\"id\":\"someone\",\"display_name\":\"Some One\",\"type\":\"user\"}"});
    struct spt_app app;
    spt_app_init_at(&app, &configs, buf_str(&base), buf_str(&key_path), alloc_heap());
    struct error err;
    struct tui_test_backend backend;
    struct buf path;
    save_path(&path);
    CHECK(spt_app_save(&app, buf_str(&path), false, &err) == status_ok);
    tui_test_backend_init(&backend, alloc_heap(), 60, 40);
    struct tui_terminal terminal;
    CHECK(tui_terminal_init(&terminal, alloc_heap(), &backend.base, (struct tui_viewport){0}, &err) == status_ok);
    push_resize(&app, 200, 30);
    push_resize(&app, 60, 40);
    platform_queue_close(app.inputs);
    CHECK(spt_app_loop(&app, &terminal, false, &err) == status_ok);
    CHECK(app.state.ui.orientation == spt_orientation_vertical);
    CHECK(app.state.ui.is_running);
    CHECK(screen_rows(&app) == 40);
    tui_terminal_drop(&terminal);
    tui_test_backend_drop(&backend);
    spt_app_drop(&app);
    // with nothing started, nothing was sent
    CHECK(fake_log_is(""));
    CHECK(saved_open(&path));
    buf_drop(&path);
}

// With app.toml's enable_audio_visualization the visualization is up from the start, over the
// library, which waits until it's switched off; the bars' analyzer is told it's shown.
static void visualization_first(void) {
    ROUTES({"GET /v1/me/", 200, "{\"id\":\"someone\",\"display_name\":\"Some One\",\"type\":\"user\"}"});
    configs.app.enable_audio_visualization = true;
    struct spt_app app;
    spt_app_init_at(&app, &configs, buf_str(&base), buf_str(&key_path), alloc_heap());
    struct error err;
    struct tui_test_backend backend;
    tui_test_backend_init(&backend, alloc_heap(), 100, 30);
    struct tui_terminal terminal;
    CHECK(tui_terminal_init(&terminal, alloc_heap(), &backend.base, (struct tui_viewport){0}, &err) == status_ok);
    push_resize(&app, 100, 30);
    platform_queue_close(app.inputs);
    CHECK(spt_app_loop(&app, &terminal, false, &err) == status_ok);
    CHECK(screen_shows(&app, " Visualization "));
    CHECK(!screen_shows_quietly(&app, "Playlists"));
    CHECK(spt_viz_bands_enabled(&app.viz.bands));
    CHECK(!app.client.library_loaded);
    tui_terminal_drop(&terminal);
    tui_test_backend_drop(&backend);
    spt_app_drop(&app);
    CHECK(fake_log_is(""));
    configs.app.enable_audio_visualization = false;
}

int main(void) {
    fake_start();
    configs_up();
    runs();
    events_between_draws();
    visualization_first();
    configs_down();
    fake_stop();
    spt_problems_finish();
    return check_end("app_test");
}

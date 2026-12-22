// O (OpenSpotifyLinkFromClipboard) with no Spotify link on the clipboard: what the clipboard held
// reaches no line, neither the log file's (kept for good) nor the logs page's. The clipboard is the test's own, and the
// secret is made up.
#include "check.h"
#include "config.h"
#include "events.h"
#include "platform/file.h"
#include "platform/system.h"
#include "problem.h"
#include "utils.h"

#define SECRET "made-up-hunter2"

static const char *held;
static struct buf log_path;

static void send_nothing(void *ctx, struct spt_client_request *r) {
    (void)ctx;
    (void)r;
    CHECK(false);
}

STATUS static enum status paste_held(void *ctx, struct buf *out, struct error *err) {
    (void)ctx;
    (void)err;
    buf_put(out, str_from(held));
    return status_ok;
}

// The key pressed with text on the clipboard logs one line, says, and nothing of the text; the screen says shows.
static void pressed(struct spt_events *e, struct spt_log_lines *page, const char *text, const char *says,
                    const char *shows) {
    held = text;
    struct error err;
    (void)platform_file_remove(buf_str(&log_path), &err);
    struct tui_event key = {.kind = tui_event_key};
    key.key = (struct tui_key_event){.code = {.key = tui_key_char, .ch = 'O'}, .kind = tui_key_press};
    spt_events_handle(e, &key, 1);
    struct buf logged;
    buf_init(&logged, alloc_heap());
    CHECK(platform_file_read(buf_str(&log_path), &logged, &err) == status_ok);
    // Not the last line for certain: the app's other tests, run beside this one, log to the same file.
    CHECK(str_find(buf_str(&logged), str_from(says)) < logged.len);
    CHECK(str_find(buf_str(&logged), STR(SECRET)) == logged.len);
    buf_drop(&logged);

    struct platform_buf_list shown;
    platform_buf_list_init(&shown, alloc_heap());
    spt_log_lines_copy(page, &shown);
    CHECK(shown.len > 0);
    for (size_t i = 0; i < shown.len; i++) {
        str line = buf_str(&shown.items[i]);
        CHECK(str_find(line, STR(SECRET)) == line.len);
    }
    platform_buf_list_drop(&shown);

    struct buf said;
    buf_init(&said, alloc_heap());
    CHECK(spt_problem_get(spt_problem_command, &said) && str_eq(buf_str(&said), str_from(shows)));
    buf_drop(&said);
}

int main(void) {
    struct allocator *heap = alloc_heap();
    buf_init(&log_path, heap);
    platform_app_log_path(STR("spotify-player"), &log_path);
    struct spt_configs configs;
    struct error err;
    CHECK(spt_configs_load(&configs, nullptr, STR("cache"), heap, &err) == status_ok);
    struct spt_state state;
    spt_state_init(&state, &configs, heap);
    struct spt_log_lines page;
    spt_log_lines_init(&page, 10, heap);
    spt_log_keep(&page);
    struct spt_events e = {.state = &state, .hooks = {.send = send_nothing, .paste = paste_held}};

    pressed(&e, &page, SECRET, "the clipboard held no Spotify link\n",
            "There is no Spotify link on the clipboard");
    pressed(&e, &page, "https://open.spotify.com/" SECRET "/x",
            "Failed to handle terminal event: the clipboard's Spotify link is to no track, playlist, artist or album\n",
            "The link on the clipboard is to no song, playlist, artist or album");

    spt_events_drop(&e);
    spt_log_keep(nullptr);
    spt_log_lines_drop(&page);
    spt_state_drop(&state);
    spt_configs_drop(&configs);
    spt_problems_finish();
    buf_drop(&log_path);
    return check_end("clipboard_test");
}

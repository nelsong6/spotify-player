// O (OpenSpotifyLinkFromClipboard) with no Spotify link on the clipboard: what the clipboard held
// reaches no line, neither the log's nor the logs page's. The clipboard is the test's own, and the
// secret is made up.
#include "check.h"
#include "config.h"
#include "events.h"
#include "logline.h"
#include "platform/core.h"
#include "platform/system.h"
#include "problem.h"
#include "utils.h"

#define SECRET "made-up-hunter2"

static const char *held;
static struct buf logged;

static void log_line(enum logline_level level, str text) {
    (void)level;
    buf_put(&logged, text);
    buf_put_byte(&logged, '\n');
}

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

// The key pressed with text on the clipboard logs one line, says, and nothing of the text.
static void pressed(struct spt_events *e, struct spt_log_lines *page, const char *text, const char *says) {
    held = text;
    buf_clear(&logged);
    struct tui_event key = {.kind = tui_event_key};
    key.key = (struct tui_key_event){.code = {.key = tui_key_char, .ch = 'O'}, .kind = tui_key_press};
    spt_events_handle(e, &key, 1);
    CHECK(str_eq(buf_str(&logged), str_from(says)));

    struct platform_buf_list shown;
    platform_buf_list_init(&shown, alloc_heap());
    spt_log_lines_copy(page, &shown);
    CHECK(shown.len > 0);
    for (size_t i = 0; i < shown.len; i++) {
        str line = buf_str(&shown.items[i]);
        CHECK(str_find(line, STR(SECRET)) == line.len);
    }
    platform_buf_list_drop(&shown);
}

int main(void) {
    struct allocator *heap = alloc_heap();
    buf_init(&logged, heap);
    struct platform_upcalls calls = {.log = log_line};
    platform_set_upcalls(&calls);
    struct spt_configs configs;
    struct error err;
    CHECK(spt_configs_load(&configs, nullptr, STR("cache"), heap, &err) == status_ok);
    struct spt_state state;
    spt_state_init(&state, &configs, heap);
    struct spt_log_lines page;
    spt_log_lines_init(&page, 10, heap);
    spt_log_keep(&page);
    struct spt_events e = {.state = &state, .hooks = {.send = send_nothing, .paste = paste_held}};

    pressed(&e, &page, SECRET, "the clipboard held no Spotify link\n");
    pressed(&e, &page, "https://open.spotify.com/" SECRET "/x",
            "Failed to handle terminal event: the clipboard's Spotify link is to no track, playlist, artist or album\n");

    spt_events_drop(&e);
    spt_log_keep(nullptr);
    spt_log_lines_drop(&page);
    spt_state_drop(&state);
    spt_configs_drop(&configs);
    spt_problems_finish();
    struct platform_upcalls none = {0};
    platform_set_upcalls(&none);
    buf_drop(&logged);
    return check_end("clipboard_test");
}

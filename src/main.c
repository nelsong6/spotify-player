// spotify-player as its own program (spt), for this repo's builds and a PC without the world's app
// table yet; in the world, its app table runs spt_world_app (include/spotify_player.h, ORD-698).
// What a process owns is here: its stdout and stderr, and where platform's own lines go: spt's log.
#include <logline.h>

#include "platform/core.h"
#include "platform/system.h"
#include "platform/tty.h"
#include "run.h"
#include "tui_event.h"

static struct logline_logger main_logger;

static void main_write(void *ctx, bool to_stderr, str text) {
    (void)ctx;
    struct error err;
    // stdout or stderr gone: there's nowhere left to say so
    (void)(to_stderr ? platform_stderr_write(text, &err) : platform_stdout_write(text, &err));
}

static void main_log(enum logline_level level, str text) {
    logline_log(&main_logger, level, text, nullptr, 0);
}

static void main_log_fields(enum logline_level level, str message, const struct platform_log_field *fields,
                            size_t count) {
    // logline's fields are platform's present ones, by name and value (16 at most)
    struct logline_field kept[16];
    size_t n = 0;
    for (size_t i = 0; i < count && n < 16; i++) {
        if (fields[i].present) kept[n++] = (struct logline_field){.key = fields[i].key, .value = fields[i].value};
    }
    logline_log(&main_logger, level, message, kept, n);
}

static void main_log_open(void) {
    struct buf path;
    buf_init(&path, alloc_heap());
    platform_app_log_path(STR("spotify-player"), &path);
    logline_logger_open(&main_logger, buf_str(&path));
    buf_drop(&path);
    struct platform_upcalls calls = {.log = main_log, .log_fields = main_log_fields};
    platform_set_upcalls(&calls);
}

int main(int argc, char **argv) {
    size_t count = argc > 1 ? (size_t)argc - 1 : 0;
    str *args = ALLOC(alloc_heap(), str, count > 0 ? count : 1);
    for (size_t i = 0; i < count; i++) {
        args[i] = str_from(argv[i + 1]);
    }
    main_log_open();
    struct spt_run_hooks hooks = {.write = main_write};
    int code = spt_run(count, args, hooks);
    struct platform_upcalls none = {0};
    platform_set_upcalls(&none);
    logline_close(&main_logger);
    tui_event_close();
    ALLOC_DROP(alloc_heap(), args, count > 0 ? count : 1);
    return code;
}

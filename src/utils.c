// Small helpers the pages share (utils.rs).
#include "utils.h"

#include <stddef.h>
#include <string.h>

#include "drawn.h"
#include "logline.h"
#include "platform.h"
#include "uniseg.h"

// Where spt_log keeps its lines, when anywhere.
static struct {
    struct platform_mutex lock;
    struct spt_log_lines *lines;
} log_keeper = {.lock = PLATFORM_MUTEX_INIT};

static int64_t log_floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

// The line as BufferLayer writes it: the local time, the level right-aligned in five, the target
// (the crate's name: C has no module path) and the message, kept when lines are.
static void log_keep_line(enum spt_log_level level, str message) {
    static const char *const words[] = {[spt_log_info] = "INFO", [spt_log_warn] = "WARN", [spt_log_error] = "ERROR"};
    bool copied = false;
    platform_mutex_lock(&log_keeper.lock);
    struct spt_log_lines *l = log_keeper.lines;
    if (l != nullptr) {
        int64_t secs = log_floor_div(platform_unix_ms(), 1000);
        int64_t local = secs + platform_utc_offset(secs);
        int64_t day = local - log_floor_div(local, 86400) * 86400;
        platform_mutex_lock(&l->lock);
        struct buf *line = nullptr;
        if (l->len < l->max) {
            line = &l->lines[(l->start + l->len++) % l->max];
        } else {
            line = &l->lines[l->start];
            l->start = (l->start + 1) % l->max;
        }
        line->len = 0;
        buf_format(line, "%02d:%02d:%02d %5s spotify_player: %.*s", (int)(day / 3600), (int)(day % 3600 / 60),
                   (int)(day % 60), words[level], (int)message.len, message.ptr);
        copied = l->copied;
        l->copied = false;
        platform_mutex_unlock(&l->lock);
    }
    platform_mutex_unlock(&log_keeper.lock);
    if (copied) spt_drawn_changed();
}

// The line in the log's file. A line opens and closes the file itself (logline), so nothing is held
// between lines.
static void log_write_line(enum logline_level level, str text) {
    struct buf path;
    buf_init(&path, alloc_heap());
    platform_app_log_path(STR("spotify-player"), &path);
    struct logline_logger log = {0};
    logline_logger_open(&log, buf_str(&path));
    logline_log(&log, level, text, nullptr, 0);
    logline_close(&log);
    buf_drop(&path);
}

void spt_log(enum spt_log_level level, const char *format, ...) {
    static const enum logline_level levels[] = {
        [spt_log_info] = logline_level_info,
        [spt_log_warn] = logline_level_warn,
        [spt_log_error] = logline_level_error,
    };
    struct buf said, text;
    buf_init(&said, alloc_heap());
    buf_init(&text, alloc_heap());
    va_list args;
    va_start(args, format);
    buf_vformat(&said, format, args);
    va_end(args);
    logline_redact(buf_str(&said), &text);
    log_write_line(levels[level], buf_str(&text));
    log_keep_line(level, buf_str(&text));
    buf_drop(&text);
    buf_drop(&said);
}

void spt_log_lines_init(struct spt_log_lines *l, size_t max, struct allocator *a) {
    *l = (struct spt_log_lines){.a = a, .max = max > 0 ? max : 1};
    platform_mutex_init(&l->lock);
    l->lines = ALLOC(a, struct buf, l->max);
    for (size_t i = 0; i < l->max; i++) buf_init(&l->lines[i], a);
}

void spt_log_lines_drop(struct spt_log_lines *l) {
    for (size_t i = 0; i < l->max; i++) buf_drop(&l->lines[i]);
    ALLOC_DROP(l->a, l->lines, l->max);
    platform_mutex_finish(&l->lock);
    *l = (struct spt_log_lines){0};
}

void spt_log_keep(struct spt_log_lines *l) {
    platform_mutex_lock(&log_keeper.lock);
    log_keeper.lines = l;
    platform_mutex_unlock(&log_keeper.lock);
}

void spt_log_lines_copy(struct spt_log_lines *l, struct platform_buf_list *out) {
    platform_mutex_lock(&l->lock);
    for (size_t i = 0; i < l->len; i++) platform_buf_list_push(out, buf_str(&l->lines[(l->start + i) % l->max]));
    l->copied = true;
    platform_mutex_unlock(&l->lock);
}

void spt_format_duration(struct buf *out, int64_t ms) {
    // chrono's num_seconds rounds toward zero, Rust's / and % keep the sign as C's do, and {:02}
    // pads a negative as %02 does ("-5")
    int64_t secs = ms / 1000;
    buf_format(out, "%lld:%02lld", (long long)(secs / 60), (long long)(secs % 60));
}

void spt_parse_uri(struct buf *out, str uri) {
    size_t colons[5];
    size_t count = 0;
    for (size_t i = 0; i < uri.len; i++) {
        if (uri.ptr[i] == ':') {
            if (count < 5) colons[count] = i;
            count++;
        }
    }
    if (count != 4) {
        buf_put(out, uri);
        return;
    }
    // parts 0, 3 and 4
    buf_put(out, str_slice(uri, 0, colons[0]));
    buf_put(out, str_slice(uri, colons[2], uri.len));
}

void spt_lowercase(struct buf *out, str s) {
    uniseg_lowercase(out, s);
}

bool spt_query_matches(str query, str text) {
    if (query.len == 0) return true;
    struct buf lower;
    buf_init(&lower, alloc_heap());
    uniseg_lowercase(&lower, text);
    str t = buf_str(&lower);
    bool all = true;
    size_t start = 0;
    for (size_t i = 0; i <= query.len && all; i++) {
        if (i == query.len || query.ptr[i] == ' ') {
            str word = str_slice(query, start, i - start);
            if (word.len > 0 && str_find(t, word) >= t.len) all = false;
            start = i + 1;
        }
    }
    buf_drop(&lower);
    return all;
}

// A bottom-up merge sort: runs of width items merged pairwise from items into the spare array and
// back, so equal items keep their order.
void spt_stable_sort(void *items, size_t count, size_t size, int (*compare)(const void *, const void *, void *),
                     void *ctx, struct allocator *a) {
    if (count < 2) return;
    char *from = items;
    // aligned for any item, as compare reads the items where they are
    char *to = alloc_grab(a, count, size, alignof(max_align_t), ALLOC_SITE);
    char *spare = to;
    for (size_t width = 1; width < count; width = width > count / 2 ? count : width * 2) {
        for (size_t lo = 0; lo < count; lo += 2 * width) {
            size_t mid = lo + width < count ? lo + width : count;
            size_t hi = mid + width < count ? mid + width : count;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                // the right one goes first only when it is strictly smaller
                if (compare(&from[j * size], &from[i * size], ctx) < 0) {
                    memcpy(&to[k++ * size], &from[j++ * size], size);
                } else {
                    memcpy(&to[k++ * size], &from[i++ * size], size);
                }
            }
            memcpy(&to[k * size], &from[i * size], (mid - i) * size);
            k += mid - i;
            memcpy(&to[k * size], &from[j * size], (hi - j) * size);
        }
        char *swap = from;
        from = to;
        to = swap;
    }
    if (from != items) memcpy(items, from, count * size);
    alloc_drop(a, spare, count, size, alignof(max_align_t), ALLOC_SITE);
}

// --- The tries to reach the session --------------------------------------------------------------------

void spt_tries_init(struct spt_tries *t, struct allocator *a) {
    *t = (struct spt_tries){.there_ms = platform_timer_ms()};
    buf_init(&t->said, a);
}

void spt_tries_drop(struct spt_tries *t) {
    buf_drop(&t->said);
}

void spt_tries_worked(struct spt_tries *t) {
    t->there_ms = platform_timer_ms();
    buf_clear(&t->said);
}

bool spt_tries_new(struct spt_tries *t, str why) {
    if (str_eq(buf_str(&t->said), why)) return false;
    buf_clear(&t->said);
    buf_put(&t->said, why);
    return true;
}

uint64_t spt_tries_pause(const struct spt_tries *t) {
    return platform_timer_ms() - t->there_ms < (uint64_t)60 * 1000 ? (uint64_t)2 * 1000 : (uint64_t)15 * 1000;
}

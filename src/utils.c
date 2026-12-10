// Small helpers the pages share (utils.rs).
#include "utils.h"

#include "platform.h"
#include "uniseg.h"

void spt_log(enum spt_log_level level, const char *format, ...) {
    static const enum logline_level levels[] = {
        [spt_log_info] = logline_level_info,
        [spt_log_warn] = logline_level_warn,
        [spt_log_error] = logline_level_error,
    };
    struct buf text;
    buf_init(&text, alloc_heap());
    va_list args;
    va_start(args, format);
    buf_vformat(&text, format, args);
    va_end(args);
    platform_log(levels[level], buf_str(&text));
    buf_drop(&text);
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

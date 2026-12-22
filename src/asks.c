// spotify-player's named calls, asked (asks.h).
#include "asks.h"

#include "platform/thread.h"
#include "spotify_player.h"

#include "history/calls.h"
#include "history/calls.inc"
#include "history/types.inc"

// How many times a change is made again when another got there first.
#define ASKS_TRIES 8
// What one Bring puts at most: well inside one change.
enum : size_t { ASKS_PUTS = 256, ASKS_BYTES = (size_t)256 * 1024 };

STATUS static enum status asks_no_line(void *ctx, str ask, struct retry_stop *stop, struct buf *answer,
                                       struct error *err) {
    (void)ctx, (void)ask, (void)stop, (void)answer;
    error_set(err, "this ix has no line to spotify-player's database");
    return status_failed;
}

#define ASKS_NO_LINE {.carrier = {.carry = asks_no_line}}

static struct {
    struct platform_mutex lock;
    struct lang_line line;
} asks = {.lock = PLATFORM_MUTEX_INIT, .line = ASKS_NO_LINE};

void spt_line_set(struct lang_line line) {
    platform_mutex_lock(&asks.lock);
    const bool none = line.here == nullptr && line.carrier.carry == nullptr;
    asks.line = none ? (struct lang_line)ASKS_NO_LINE : line;
    platform_mutex_unlock(&asks.lock);
}

STATUS static enum status asks_ask(const struct lang_call *call, struct allocator *a, const void *in, void *out,
                                   struct retry_stop *stop, struct error *err) {
    platform_mutex_lock(&asks.lock);
    const struct lang_line line = asks.line;
    platform_mutex_unlock(&asks.lock);
    const struct lang_asking how = {.stop = stop};
    enum status s = status_failed;
    bool stale = true;
    for (unsigned tries = 0; stale && tries < ASKS_TRIES; tries++) {
        stale = false;
        s = lang_line_ask(&line, call, a, in, out, &how, &stale, err);
        if (stale) {
            lang_clear(a, call->out, out);
        }
    }
    if (stale) {
        error_set(err, "other PCs kept changing it first");
        s = status_failed;
    }
    return s;
}

enum status spt_last_session_read(struct allocator *a, struct spt_rec_last_session *out, bool *found,
                                  struct retry_stop *stop, struct error *err) {
    struct spt_rec_read_last_answer answer = {};
    *out = (struct spt_rec_last_session){};
    *found = false;
    if (asks_ask(&spt_rec_read_last_call, a, &(struct spt_rec_read_last_ask){}, &answer, stop, err) != status_ok) {
        return status_failed;
    }
    if (answer.session != nullptr) {
        *found = true;
        *out = *answer.session; // its strings are out's from here on
        *answer.session = (struct spt_rec_last_session){};
    }
    lang_clear(a, &spt_rec_read_last_answer_desc, &answer);
    return status_ok;
}

enum status spt_last_session_record_start(const struct spt_last_start *start, struct retry_stop *stop,
                                          struct error *err) {
    struct spt_rec_start_last_ask ask = {.has_context_uri = !start->is_tracks};
    if (start->is_tracks) {
        ask.uris.items = (str *)start->uris; // only read
        ask.uris.len = start->uri_count;
    } else {
        ask.context_uri = start->context_uri;
    }
    return asks_ask(&spt_rec_start_last_call, alloc_heap(), &ask, &(struct spt_rec_last_kept){}, stop, err);
}

enum status spt_last_session_record_place(const struct spt_last_place *place, struct retry_stop *stop,
                                          struct error *err) {
    const struct spt_rec_place_last_ask ask = {
        .current_uri = place->current_uri, .progress_ms = place->progress_ms, .state = place->state};
    return asks_ask(&spt_rec_place_last_call, alloc_heap(), &ask, &(struct spt_rec_last_kept){}, stop, err);
}

enum status spt_play_keep(struct buf *key, const struct spt_rec_play *play, struct retry_stop *stop,
                          struct error *err) {
    const struct spt_rec_keep_play_ask ask = {.key = buf_str(key), .play = (struct spt_rec_play *)play}; // only read
    struct spt_rec_keep_play_answer answer = {};
    if (asks_ask(&spt_rec_keep_play_call, alloc_heap(), &ask, &answer, stop, err) != status_ok) {
        return status_failed;
    }
    if (key->len == 0) {
        buf_format(key, "%012llu", (unsigned long long)answer.number);
    }
    lang_clear(alloc_heap(), &spt_rec_keep_play_answer_desc, &answer);
    return status_ok;
}

enum status spt_plays_read(struct allocator *a, struct spt_plays *out, struct retry_stop *stop, struct error *err) {
    for (bool more = true; more;) {
        const struct spt_rec_plays_ask ask = {.after = out->len > 0 ? out->items[out->len - 1].key : STR("")};
        struct spt_rec_plays_answer page = {};
        if (asks_ask(&spt_rec_plays_call, a, &ask, &page, stop, err) != status_ok) {
            return status_failed;
        }
        if (out->len + page.rows.len > out->cap) {
            const size_t cap = (out->len + page.rows.len) * 2;
            out->items = out->cap == 0 ? ALLOC(a, struct spt_rec_play_row, cap)
                                       : ALLOC_RESIZE(a, out->items, out->cap, cap);
            out->cap = cap;
        }
        for (size_t i = 0; i < page.rows.len; i++) {
            out->items[out->len++] = page.rows.items[i];
        }
        more = page.more && page.rows.len > 0;
    }
    return status_ok;
}

enum status spt_play_forget(str key, bool song, size_t *plays, struct retry_stop *stop, struct error *err) {
    const struct spt_rec_forget_play_ask ask = {.key = key, .song = song};
    struct spt_rec_forgot forgot = {};
    *plays = 0;
    if (asks_ask(&spt_rec_forget_play_call, alloc_heap(), &ask, &forgot, stop, err) != status_ok) {
        return status_failed;
    }
    *plays = (size_t)forgot.plays;
    return status_ok;
}

enum status spt_bring_ask(const struct spt_rec_play_at *plays, size_t count, const struct spt_rec_last_session *last,
                          size_t *put, struct error *err) {
    enum status s = status_ok;
    *put = 0;
    struct buf bytes;
    buf_init(&bytes, alloc_heap());
    for (size_t at = 0; s == status_ok && (at < count || last != nullptr);) {
        size_t n = 0;
        for (buf_clear(&bytes); at + n < count && n < ASKS_PUTS && bytes.len < ASKS_BYTES; n++) {
            lang_encode(&spt_rec_play_at_desc, &plays[at + n], &bytes);
        }
        struct spt_rec_bring_ask ask = {};
        ask.plays.items = n > 0 ? (struct spt_rec_play_at *)&plays[at] : nullptr; // only read
        ask.plays.len = n;
        ask.last.items = (struct spt_rec_last_session *)last; // only read
        ask.last.len = last != nullptr ? 1 : 0;
        struct spt_rec_brought answer = {};
        s = asks_ask(&spt_rec_bring_call, alloc_heap(), &ask, &answer, nullptr, err);
        *put += s == status_ok ? (size_t)answer.count : 0;
        at += n;
        last = nullptr; // with the first
    }
    buf_drop(&bytes);
    return s;
}

enum status spt_outside_ask(const struct spt_rec_bring_outside_ask *ask, struct spt_rec_brought_outside *out,
                            struct error *err) {
    *out = (struct spt_rec_brought_outside){};
    return asks_ask(&spt_rec_bring_outside_call, alloc_heap(), ask, out, nullptr, err);
}

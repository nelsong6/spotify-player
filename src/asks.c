// spotify-player's named calls, asked (asks.h).
#include "asks.h"

#include "platform/system.h"
#include "platform/thread.h"
#include "spotify_player.h"

#include <house_pcs.h>
#include <language/follow.h>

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

STATUS static enum status asks_no_follow(void *ctx, str follow, bool lost, struct retry_stop *stop, struct buf *told,
                                         struct error *err) {
    (void)told, (void)lost;
    return asks_no_line(ctx, follow, stop, nullptr, err);
}

#define ASKS_NO_LINE {.carrier = {.carry = asks_no_line, .follow = asks_no_follow}}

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

static struct lang_line asks_line(void) {
    platform_mutex_lock(&asks.lock);
    const struct lang_line line = asks.line;
    platform_mutex_unlock(&asks.lock);
    return line;
}

STATUS static enum status asks_ask(const struct lang_call *call, struct allocator *a, const void *in, void *out,
                                   struct retry_stop *stop, struct error *err) {
    const struct lang_line line = asks_line();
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

// The answer's session is out's from here on, and what is left of the answer let go.
static void asks_last_of(struct allocator *a, struct spt_rec_read_last_answer *answer, struct spt_rec_last_session *out,
                         bool *found) {
    *found = answer->session != nullptr;
    *out = (struct spt_rec_last_session){};
    if (*found) {
        *out = *answer->session;
        *answer->session = (struct spt_rec_last_session){};
    }
    lang_clear(a, &spt_rec_read_last_answer_desc, answer);
}

enum status spt_last_session_read(struct allocator *a, struct spt_rec_last_session *out, bool *found,
                                  struct retry_stop *stop, struct error *err) {
    struct spt_rec_read_last_answer answer = {};
    *out = (struct spt_rec_last_session){};
    *found = false;
    if (asks_ask(&spt_rec_read_last_call, a, &(struct spt_rec_read_last_ask){}, &answer, stop, err) != status_ok) {
        return status_failed;
    }
    asks_last_of(a, &answer, out, found);
    return status_ok;
}

struct spt_last_follow {
    struct allocator *a;
    struct lang_line line; // which the follow points to
    struct lang_follow *f;
};

enum status spt_last_session_follow(void (*told)(void *ctx), void *ctx, struct spt_last_follow **out,
                                    struct error *err) {
    struct spt_last_follow *f = ALLOC_ZEROED(alloc_heap(), struct spt_last_follow, 1);
    f->a = alloc_heap();
    f->line = asks_line();
    const struct lang_follow_config c = {.line = &f->line,
                                         .call = &spt_rec_read_last_call,
                                         .in = &(struct spt_rec_read_last_ask){},
                                         .told = told,
                                         .ctx = ctx};
    if (lang_follow_start(&c, &f->f, err) != status_ok) {
        ALLOC_DROP(alloc_heap(), f, 1);
        f = nullptr;
    }
    *out = f;
    return f != nullptr ? status_ok : status_failed;
}

enum status spt_last_session_take(struct spt_last_follow *f, struct allocator *a, struct spt_rec_last_session *out,
                                  bool *found, struct retry_stop *stop, struct error *err) {
    struct spt_rec_read_last_answer answer = {};
    // one that was lost or refused is asked for again here, which says why if it still is
    if (f == nullptr || lang_follow_take(f->f, &answer, err) != lang_follow_answered) {
        return spt_last_session_read(a, out, found, stop, err);
    }
    asks_last_of(f->a, &answer, out, found);
    if (a != f->a && *found) {
        struct spt_rec_last_session *mine = lang_copy(a, &spt_rec_last_session_desc, out);
        lang_clear(f->a, &spt_rec_last_session_desc, out);
        *out = *mine;
        *mine = (struct spt_rec_last_session){};
        lang_free(a, &spt_rec_last_session_desc, mine);
    }
    return status_ok;
}

void spt_last_session_follow_end(struct spt_last_follow *f) {
    if (f != nullptr) {
        lang_follow_end(f->f);
        ALLOC_DROP(f->a, f, 1);
    }
}

enum status spt_last_session_record_start(const struct spt_last_start *start, struct retry_stop *stop,
                                          struct error *err) {
    struct spt_rec_start_last_ask ask = {.has_context_uri = !start->is_tracks, .radio = start->radio}; // only read
    if (start->is_tracks) {
        ask.uris.items = (str *)start->uris; // only read
        ask.uris.len = start->uri_count;
    } else {
        ask.context_uri = start->context_uri;
    }
    return asks_ask(&spt_rec_start_last_call, alloc_heap(), &ask, &(struct spt_rec_last_kept){}, stop, err);
}

// This PC by the house's name; empty when it isn't one of the house's.
static str asks_this_pc(void) {
    struct buf computer;
    buf_init(&computer, alloc_heap());
    platform_hostname(&computer);
    const struct house_pc *self = house_pc_of_computer(buf_str(&computer));
    buf_drop(&computer);
    return self != nullptr ? str_from(self->name) : STR("");
}

enum status spt_last_session_record_place(const struct spt_last_place *place, struct retry_stop *stop,
                                          struct error *err) {
    const struct spt_rec_place_last_ask ask = {.current_uri = place->current_uri,
                                               .progress_ms = place->progress_ms,
                                               .state = place->state,
                                               .pc = asks_this_pc()};
    return asks_ask(&spt_rec_place_last_call, alloc_heap(), &ask, &(struct spt_rec_last_kept){}, stop, err);
}

enum status spt_last_session_record_radio(const struct spt_saved_radio *radio, struct retry_stop *stop,
                                          struct error *err) {
    struct alloc_arena arena;
    alloc_arena_init(&arena, alloc_heap());
    const struct spt_rec_radio_last_ask ask = {.radio = spt_last_radio_of(radio, &arena.allocator)};
    const enum status st =
        asks_ask(&spt_rec_radio_last_call, alloc_heap(), &ask, &(struct spt_rec_last_kept){}, stop, err);
    alloc_arena_finish(&arena);
    return st;
}

enum status spt_last_session_record_mode(enum spt_continue_mode mode, struct retry_stop *stop, struct error *err) {
    const struct spt_rec_mode_last_ask ask = {.continue_mode = spt_continue_mode_decl.words[mode]};
    return asks_ask(&spt_rec_mode_last_call, alloc_heap(), &ask, &(struct spt_rec_last_kept){}, stop, err);
}

enum status spt_screen_read(struct buf *screen_json, struct buf *controller, struct retry_stop *stop, struct error *err) {
    struct spt_rec_read_screen_answer answer = {};
    if (asks_ask(&spt_rec_read_screen_call, alloc_heap(), &(struct spt_rec_read_screen_ask){}, &answer, stop, err) !=
        status_ok) {
        return status_failed;
    }
    if (answer.screen != nullptr) {
        buf_put(screen_json, answer.screen->screen_json);
        buf_put(controller, answer.screen->controller);
    }
    lang_clear(alloc_heap(), &spt_rec_read_screen_answer_desc, &answer);
    return status_ok;
}

enum status spt_screen_record(str screen_json, str controller, struct retry_stop *stop, struct error *err) {
    const struct spt_rec_keep_screen_ask ask = {.screen_json = screen_json, .controller = controller};
    return asks_ask(&spt_rec_keep_screen_call, alloc_heap(), &ask, &(struct spt_rec_screen_kept){}, stop, err);
}

enum status spt_carried_read(struct allocator *a, struct spt_rec_carried *out, bool *found, struct retry_stop *stop,
                             struct error *err) {
    struct spt_rec_read_carried_answer answer = {};
    *out = (struct spt_rec_carried){};
    *found = false;
    if (asks_ask(&spt_rec_read_carried_call, a, &(struct spt_rec_read_carried_ask){}, &answer, stop, err) != status_ok) {
        return status_failed;
    }
    *found = answer.carried != nullptr;
    if (*found) {
        *out = *answer.carried; // its list is out's from here on
        *answer.carried = (struct spt_rec_carried){};
    }
    lang_clear(a, &spt_rec_read_carried_answer_desc, &answer);
    return status_ok;
}

enum status spt_carried_record(const struct spt_rec_carried *carried, struct retry_stop *stop, struct error *err) {
    const struct spt_rec_keep_carried_ask ask = {.carried = (struct spt_rec_carried *)carried, // only read
                                                 .pc = asks_this_pc()};
    return asks_ask(&spt_rec_keep_carried_call, alloc_heap(), &ask, &(struct spt_rec_carried_kept){}, stop, err);
}

enum status spt_playlist_read(struct allocator *a, str id, struct spt_rec_kept_playlist *out, struct retry_stop *stop,
                              struct error *err) {
    struct spt_rec_read_playlist_answer answer = {};
    *out = (struct spt_rec_kept_playlist){};
    const struct spt_rec_read_playlist_ask ask = {.id = id};
    if (asks_ask(&spt_rec_read_playlist_call, a, &ask, &answer, stop, err) != status_ok) {
        return status_failed;
    }
    if (answer.kept != nullptr) {
        *out = *answer.kept; // its strings are out's from here on
        *answer.kept = (struct spt_rec_kept_playlist){};
    }
    lang_clear(a, &spt_rec_read_playlist_answer_desc, &answer);
    return status_ok;
}

enum status spt_playlist_record(str id, const struct spt_rec_kept_playlist *kept, struct retry_stop *stop,
                                struct error *err) {
    const struct spt_rec_keep_playlist_ask ask = {.id = id, .kept = (struct spt_rec_kept_playlist *)kept}; // only read
    return asks_ask(&spt_rec_keep_playlist_call, alloc_heap(), &ask, &(struct spt_rec_playlist_kept){}, stop, err);
}

enum status spt_where_plays_ask(struct buf *pc, struct retry_stop *stop, struct error *err) {
    struct spt_rec_where_plays_answer answer = {};
    if (asks_ask(&spt_rec_where_plays_call, alloc_heap(), &(struct spt_rec_where_plays_ask){}, &answer, stop, err) !=
        status_ok) {
        return status_failed;
    }
    buf_put(pc, answer.pc);
    lang_clear(alloc_heap(), &spt_rec_where_plays_answer_desc, &answer);
    return status_ok;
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

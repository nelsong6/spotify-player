// The plays and the last session on the house's log from before spotify-player's database (gen/history_old), brought into
// it once a run of ix and left where they are. Each is put where there is none of its key, so nothing changed since is
// undone and none is there twice. ix.log says how many lay there and how many were put. It goes once every PC that holds
// the databases has run it.
#include "brought.h"

#include "asks.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "spotify_player.h"

#include <house_pc.h>
#include <stdio.h>

#include "history_old/records.h"
#include "history_old/records.inc"

#define BROUGHT_UP_MS 30000U

static struct {
    struct platform_mutex lock;
    struct house_host *test_house; // a test's; nullptr for this PC's
    bool brought;                  // this run's bring is made
} brought = {.lock = PLATFORM_MUTEX_INIT};

void spt_brought_from(struct house_host *h) {
    platform_mutex_lock(&brought.lock);
    brought.test_house = h;
    brought.brought = false;
    platform_mutex_unlock(&brought.lock);
}

bool spt_brought_is(void) {
    platform_mutex_lock(&brought.lock);
    const bool is = brought.brought;
    platform_mutex_unlock(&brought.lock);
    return is;
}

struct brought_rows {
    struct allocator *a; // an arena's
    struct error *err;
    bool failed;
    struct spt_rec_play_at *plays;
    size_t len, cap;
    struct spt_rec_last_session *last; // nullptr: none lay there
};

// The database's record: the same fields, numbered alike.
static void *brought_as(struct brought_rows *r, const struct lang_desc *from, const void *msg,
                        const struct lang_desc *to) {
    struct buf bytes;
    buf_init(&bytes, r->a);
    lang_encode(from, msg, &bytes);
    void *out = lang_new(r->a, to);
    r->failed = lang_decode(r->a, to, buf_str(&bytes), out, r->err) != status_ok;
    return out;
}

static bool brought_play(void *ctx, str key, uint64_t version, const struct spt_old_play *record) {
    (void)version;
    struct brought_rows *r = ctx;
    if (r->len == r->cap) {
        const size_t cap = r->cap * 2 + 64;
        struct spt_rec_play_at *more = ALLOC(r->a, struct spt_rec_play_at, cap);
        for (size_t i = 0; i < r->len; i++) {
            more[i] = r->plays[i];
        }
        r->plays = more;
        r->cap = cap;
    }
    r->plays[r->len++] =
        (struct spt_rec_play_at){.key = lang_str_copy(r->a, key),
                                 .play = brought_as(r, &spt_old_play_desc, record, &spt_rec_play_desc)};
    return !r->failed;
}

static bool brought_last(void *ctx, str key, uint64_t version, const struct spt_old_last_session *record) {
    (void)key, (void)version;
    struct brought_rows *r = ctx;
    r->last = brought_as(r, &spt_old_last_session_desc, record, &spt_rec_last_session_desc);
    return !r->failed;
}

static void brought_declared(void *ctx, struct house_node *node) {
    *(bool *)ctx = spt_old_records_declared_on(node);
}

// What lies on h's log, put.
STATUS static enum status brought_make(struct house_host *h, struct brought_rows *r, size_t *put) {
    bool declared = false;
    if (house_host_call(h, brought_declared, &declared, r->err) != status_ok) {
        return status_failed;
    }
    if (!declared) {
        return status_ok; // a house that never had any
    }
    enum status s = spt_old_play_list(h, r->a, STR(""), brought_play, r, r->err);
    s = s == status_ok && !r->failed ? spt_old_last_session_list(h, r->a, STR(""), brought_last, r, r->err) : s;
    return s == status_ok && !r->failed ? spt_bring_ask(r->plays, r->len, r->last, put, r->err) : status_failed;
}

enum status spt_bring_before(struct error *err) {
    platform_mutex_lock(&brought.lock);
    struct house_host *test = brought.test_house;
    const bool made = brought.brought;
    platform_mutex_unlock(&brought.lock);
    if (made) {
        return status_ok;
    }
    struct house_host *h = test != nullptr ? test : house_pc_host(BROUGHT_UP_MS, err);
    // Not from a copy that hasn't had what the PCs share: it would be taken for none.
    if (h == nullptr || (test == nullptr && !house_pc_readable(err))) {
        return status_failed;
    }
    struct alloc_arena arena;
    alloc_arena_init(&arena, alloc_heap());
    struct brought_rows rows = {.a = &arena.allocator, .err = err};
    size_t put = 0;
    const enum status s = brought_make(h, &rows, &put);
    if (s == status_ok) {
        platform_mutex_lock(&brought.lock);
        brought.brought = true;
        platform_mutex_unlock(&brought.lock);
        char counts[120];
        (void)snprintf(counts, sizeof counts, "%zu of %zu plays and %d last sessions", put, rows.len,
                       rows.last != nullptr ? 1 : 0);
        platform_log_fields(logline_level_info,
                            STR("spotify-player: what lay on the house's log is in its database"),
                            &(struct platform_log_field){STR("put"), str_from(counts), true}, 1);
    }
    alloc_arena_finish(&arena);
    return s;
}

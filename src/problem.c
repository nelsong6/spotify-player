// What's wrong right now (problem.rs).
#include "problem.h"

#include "drawn.h"
#include "platform.h"
#include "yyjson.h"

DECL_DESCRIBE(spt_problem, SPT_PROBLEM_FIELDS);
DECL_DESCRIBE(spt_problems, SPT_PROBLEMS_FIELDS);

#define SPT_PROBLEM_WORD_(id, word) STR(word),
static const str kind_words[] = {SPT_PROBLEM_KINDS(SPT_PROBLEM_WORD_)};
#undef SPT_PROBLEM_WORD_

// serde's #[serde(other)]: a word it doesn't know is other; anything but a string is an error.
STATUS static enum status kind_read(void *value, yyjson_val *json, struct allocator *a, struct error *err) {
    (void)a;
    struct spt_problem_kind_value *k = value;
    if (!yyjson_is_str(json)) {
        error_set(err, "invalid type: expected variant identifier");
        return status_failed;
    }
    str word = {yyjson_get_str(json), yyjson_get_len(json)};
    k->kind = spt_problem_other;
    for (size_t i = 0; i < sizeof kind_words / sizeof kind_words[0]; i++) {
        if (str_eq(kind_words[i], word)) k->kind = (enum spt_problem_kind)i;
    }
    return status_ok;
}

static void kind_write(const void *value, struct decl_json_writer *w) {
    decl_json_string(w, kind_words[((const struct spt_problem_kind_value *)value)->kind]);
}

static void kind_drop(void *value) {
    (void)value;
}

static bool kind_is_empty(const void *value) {
    (void)value;
    return false;
}

const struct decl_type spt_problem_kind_value_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_problem_kind_value),
    .align = alignof(struct spt_problem_kind_value),
    .name = STR("enum Kind"),
    .read_json = kind_read,
    .write_json = kind_write,
    .drop = kind_drop,
    .is_empty = kind_is_empty,
};

bool spt_problem_is_current(const struct spt_problem *p, int64_t now_ms) {
    return !p->until_ms.some || p->until_ms.value > now_ms;
}

int64_t spt_problem_now_ms(void) {
    return platform_unix_ms();
}

// The two lists (a watch channel each in the Rust, whose session was a process of its own): the PC's and the session's.
// Every thread reports to them, so they are the process's, not the heap's of whichever came first.
struct problem_list {
    struct platform_mutex lock;
    uint64_t version;
    struct spt_problems list;
    void (*told)(void *ctx); // called after each change, under no lock of the list's
    void *ctx;
};

static void problems_drawn(void *ctx) {
    (void)ctx;
    spt_drawn_changed();
}

static struct problem_list problems = {.lock = PLATFORM_MUTEX_INIT, .told = problems_drawn},
                           session = {.lock = PLATFORM_MUTEX_INIT};

static void lock(struct problem_list *l) {
    platform_mutex_lock(&l->lock);
}

static void unlock_changed(struct problem_list *l, bool changed) {
    if (changed) {
        l->version++;
    }
    void (*told)(void *ctx) = changed ? l->told : nullptr;
    void *ctx = l->ctx;
    platform_mutex_unlock(&l->lock);
    if (told != nullptr) told(ctx);
}

static struct spt_problem *find_kind(struct problem_list *l, enum spt_problem_kind kind) {
    for (size_t i = 0; i < l->list.items.len; i++) {
        if (l->list.items.items[i].kind.kind == kind) return &l->list.items.items[i];
    }
    return nullptr;
}

static void put(struct problem_list *l, enum spt_problem_kind kind, str text, bool has_until, int64_t until_ms) {
    int64_t now = spt_problem_now_ms();
    lock(l);
    struct spt_problem *existing = find_kind(l, kind);
    bool changed = true;
    if (existing != nullptr) {
        bool same = spt_problem_is_current(existing, now) && str_eq(buf_str(&existing->text), text) &&
                    existing->until_ms.some == has_until && (!has_until || existing->until_ms.value == until_ms);
        if (same) {
            changed = false;
        } else {
            if (!spt_problem_is_current(existing, now)) existing->since_ms = now;
            buf_clear(&existing->text);
            buf_put(&existing->text, text);
            existing->until_ms.some = has_until;
            existing->until_ms.value = has_until ? until_ms : 0;
        }
    } else {
        struct spt_problem *p = DECL_PUSH(l->list.items, alloc_process());
        p->kind.kind = kind;
        buf_init(&p->text, alloc_process());
        buf_put(&p->text, text);
        p->since_ms = now;
        p->until_ms.some = has_until;
        p->until_ms.value = has_until ? until_ms : 0;
        // kept sorted by kind: the new one moves back past every more urgent one
        size_t at = l->list.items.len - 1;
        while (at > 0 && l->list.items.items[at - 1].kind.kind > kind) {
            struct spt_problem t = l->list.items.items[at - 1];
            l->list.items.items[at - 1] = l->list.items.items[at];
            l->list.items.items[at] = t;
            at--;
        }
    }
    unlock_changed(l, changed);
}

static int64_t millis(uint64_t duration_ms) {
    return duration_ms > INT64_MAX / 2 ? INT64_MAX / 2 : (int64_t)duration_ms;
}

static void problem_wait(struct problem_list *l, enum spt_problem_kind kind, str text, uint64_t duration_ms) {
    int64_t until = spt_problem_now_ms() + millis(duration_ms);
    lock(l);
    const struct spt_problem *existing = find_kind(l, kind);
    bool longer = existing != nullptr && existing->until_ms.some && existing->until_ms.value > until;
    unlock_changed(l, false);
    if (!longer) put(l, kind, text, true, until);
}

static void problem_clear(struct problem_list *l, enum spt_problem_kind kind) {
    lock(l);
    size_t kept = 0;
    size_t before = l->list.items.len;
    for (size_t i = 0; i < before; i++) {
        struct spt_problem *p = &l->list.items.items[i];
        if (p->kind.kind == kind) {
            decl_drop(&spt_problem_decl, p);
        } else {
            l->list.items.items[kept++] = *p;
        }
    }
    l->list.items.len = kept;
    unlock_changed(l, kept != before);
}

static void problems_current(struct problem_list *l, struct spt_problems *out, struct allocator *a) {
    int64_t now = spt_problem_now_ms();
    lock(l);
    for (size_t i = 0; i < l->list.items.len; i++) {
        const struct spt_problem *p = &l->list.items.items[i];
        if (!spt_problem_is_current(p, now)) continue;
        struct spt_problem *copy = DECL_PUSH(out->items, a);
        copy->kind = p->kind;
        buf_init(&copy->text, a);
        buf_put(&copy->text, buf_str(&p->text));
        copy->since_ms = p->since_ms;
        copy->until_ms = p->until_ms;
    }
    unlock_changed(l, false);
}

static void problems_drop(struct problem_list *l) {
    lock(l);
    decl_drop(&spt_problems_decl, &l->list);
    l->list = (struct spt_problems){0};
    unlock_changed(l, true);
}

// --- The PC's

void spt_problem_set(enum spt_problem_kind kind, str text) {
    put(&problems, kind, text, false, 0);
}

void spt_problem_show_for(enum spt_problem_kind kind, str text, uint64_t duration_ms) {
    put(&problems, kind, text, true, spt_problem_now_ms() + millis(duration_ms));
}

void spt_problem_wait(enum spt_problem_kind kind, str text, uint64_t duration_ms) {
    problem_wait(&problems, kind, text, duration_ms);
}

void spt_problem_clear(enum spt_problem_kind kind) {
    problem_clear(&problems, kind);
}

bool spt_problem_get(enum spt_problem_kind kind, struct buf *out) {
    int64_t now = spt_problem_now_ms();
    lock(&problems);
    const struct spt_problem *p = find_kind(&problems, kind);
    bool found = p != nullptr && spt_problem_is_current(p, now);
    if (found && out != nullptr) buf_put(out, buf_str(&p->text));
    unlock_changed(&problems, false);
    return found;
}

void spt_problems_current(struct spt_problems *out, struct allocator *a) {
    problems_current(&problems, out, a);
}

uint64_t spt_problems_version(void) {
    lock(&problems);
    uint64_t v = problems.version;
    unlock_changed(&problems, false);
    return v;
}

void spt_problems_finish(void) {
    problems_drop(&problems);
}

// --- The session's

void spt_session_problem_set(enum spt_problem_kind kind, str text) {
    put(&session, kind, text, false, 0);
}

void spt_session_problem_wait(enum spt_problem_kind kind, str text, uint64_t duration_ms) {
    problem_wait(&session, kind, text, duration_ms);
}

void spt_session_problem_clear(enum spt_problem_kind kind) {
    problem_clear(&session, kind);
}

void spt_session_problems_current(struct spt_problems *out, struct allocator *a) {
    problems_current(&session, out, a);
}

void spt_session_problems_watch(void (*told)(void *ctx), void *ctx) {
    lock(&session);
    session.told = told;
    session.ctx = ctx;
    unlock_changed(&session, false);
}

void spt_session_problems_finish(void) {
    problems_drop(&session);
}

// What's wrong right now (problem.rs).
#include "problem.h"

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

// The process's list (a watch channel in the Rust): every thread reports to it.
static struct {
    struct platform_mutex lock;
    bool ready;
    struct platform_cond changed;
    uint64_t version;
    struct spt_problems list;
} problems = {.lock = PLATFORM_MUTEX_INIT};

static void lock(void) {
    platform_mutex_lock(&problems.lock);
    if (!problems.ready) {
        platform_cond_init(&problems.changed);
        problems.ready = true;
    }
}

static void unlock_changed(bool changed) {
    if (changed) {
        problems.version++;
        platform_cond_broadcast(&problems.changed);
    }
    platform_mutex_unlock(&problems.lock);
}

static struct spt_problem *find_kind(enum spt_problem_kind kind) {
    for (size_t i = 0; i < problems.list.items.len; i++) {
        if (problems.list.items.items[i].kind.kind == kind) return &problems.list.items.items[i];
    }
    return nullptr;
}

static void put(enum spt_problem_kind kind, str text, bool has_until, int64_t until_ms) {
    int64_t now = spt_problem_now_ms();
    lock();
    struct spt_problem *existing = find_kind(kind);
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
        struct spt_problem *p = DECL_PUSH(problems.list.items, alloc_heap());
        p->kind.kind = kind;
        buf_init(&p->text, alloc_heap());
        buf_put(&p->text, text);
        p->since_ms = now;
        p->until_ms.some = has_until;
        p->until_ms.value = has_until ? until_ms : 0;
        // kept sorted by kind: the new one moves back past every more urgent one
        size_t at = problems.list.items.len - 1;
        while (at > 0 && problems.list.items.items[at - 1].kind.kind > kind) {
            struct spt_problem t = problems.list.items.items[at - 1];
            problems.list.items.items[at - 1] = problems.list.items.items[at];
            problems.list.items.items[at] = t;
            at--;
        }
    }
    unlock_changed(changed);
}

static int64_t millis(uint64_t duration_ms) {
    return duration_ms > INT64_MAX / 2 ? INT64_MAX / 2 : (int64_t)duration_ms;
}

void spt_problem_set(enum spt_problem_kind kind, str text) {
    put(kind, text, false, 0);
}

void spt_problem_show_for(enum spt_problem_kind kind, str text, uint64_t duration_ms) {
    put(kind, text, true, spt_problem_now_ms() + millis(duration_ms));
}

void spt_problem_wait(enum spt_problem_kind kind, str text, uint64_t duration_ms) {
    int64_t until = spt_problem_now_ms() + millis(duration_ms);
    lock();
    const struct spt_problem *existing = find_kind(kind);
    bool longer = existing != nullptr && existing->until_ms.some && existing->until_ms.value > until;
    unlock_changed(false);
    if (!longer) put(kind, text, true, until);
}

void spt_problem_clear(enum spt_problem_kind kind) {
    lock();
    size_t kept = 0;
    size_t before = problems.list.items.len;
    for (size_t i = 0; i < before; i++) {
        struct spt_problem *p = &problems.list.items.items[i];
        if (p->kind.kind == kind) {
            decl_drop(&spt_problem_decl, p);
        } else {
            problems.list.items.items[kept++] = *p;
        }
    }
    problems.list.items.len = kept;
    unlock_changed(kept != before);
}

bool spt_problem_get(enum spt_problem_kind kind, struct buf *out) {
    int64_t now = spt_problem_now_ms();
    lock();
    const struct spt_problem *p = find_kind(kind);
    bool found = p != nullptr && spt_problem_is_current(p, now);
    if (found) buf_put(out, buf_str(&p->text));
    unlock_changed(false);
    return found;
}

void spt_problems_current(struct spt_problems *out, struct allocator *a) {
    int64_t now = spt_problem_now_ms();
    lock();
    for (size_t i = 0; i < problems.list.items.len; i++) {
        const struct spt_problem *p = &problems.list.items.items[i];
        if (!spt_problem_is_current(p, now)) continue;
        struct spt_problem *copy = DECL_PUSH(out->items, a);
        copy->kind = p->kind;
        buf_init(&copy->text, a);
        buf_put(&copy->text, buf_str(&p->text));
        copy->since_ms = p->since_ms;
        copy->until_ms = p->until_ms;
    }
    unlock_changed(false);
}

uint64_t spt_problems_version(void) {
    lock();
    uint64_t v = problems.version;
    unlock_changed(false);
    return v;
}

uint64_t spt_problems_wait_change(uint64_t seen, uint64_t timeout_ms) {
    lock();
    uint64_t deadline = platform_timer_ms() + timeout_ms;
    while (problems.version == seen) {
        uint64_t now = platform_timer_ms();
        if (now >= deadline) break;
        (void)platform_cond_wait_ms(&problems.changed, &problems.lock, deadline - now);
    }
    uint64_t v = problems.version;
    unlock_changed(false);
    return v;
}

void spt_problems_finish(void) {
    lock();
    decl_drop(&spt_problems_decl, &problems.list);
    problems.list = (struct spt_problems){0};
    unlock_changed(true);
}

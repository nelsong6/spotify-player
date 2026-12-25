// What he asked for that isn't done (changes.h).
#include "changes.h"

#include "platform/core.h"
#include "relay.h"

DECL_DESCRIBE(spt_change, SPT_CHANGE_FIELDS);
DECL_DESCRIBE(spt_change_list, SPT_CHANGE_LIST_FIELDS);

void spt_changes_init(struct spt_changes *c, struct allocator *a) {
    *c = (struct spt_changes){.a = a};
    platform_mutex_init(&c->lock);
}

void spt_changes_drop(struct spt_changes *c) {
    decl_drop(&spt_change_list_decl, &c->open);
    platform_mutex_finish(&c->lock);
    *c = (struct spt_changes){0};
}

void spt_changes_asked(struct spt_changes *c, str name) {
    platform_mutex_lock(&c->lock);
    struct spt_change *one = DECL_PUSH(c->open.items, c->a);
    buf_init(&one->name, c->a);
    buf_put(&one->name, name);
    buf_init(&one->words, c->a);
    one->at_ms = platform_unix_ms();
    platform_mutex_unlock(&c->lock);
}

// The index of the oldest of that name, or the count when there is none.
static size_t changes_find(const struct spt_changes *c, str name) {
    size_t at = 0;
    while (at < c->open.items.len && !str_eq(buf_str(&c->open.items.items[at].name), name)) at++;
    return at;
}

void spt_changes_words(struct spt_changes *c, str name, str words) {
    platform_mutex_lock(&c->lock);
    const size_t at = changes_find(c, name);
    if (at < c->open.items.len) {
        buf_clear(&c->open.items.items[at].words);
        buf_put(&c->open.items.items[at].words, words);
    }
    platform_mutex_unlock(&c->lock);
}

void spt_changes_over(struct spt_changes *c, str name) {
    platform_mutex_lock(&c->lock);
    const size_t at = changes_find(c, name);
    if (at < c->open.items.len) {
        decl_drop(&spt_change_decl, &c->open.items.items[at]);
        for (size_t i = at + 1; i < c->open.items.len; i++) c->open.items.items[i - 1] = c->open.items.items[i];
        c->open.items.len--;
    }
    platform_mutex_unlock(&c->lock);
}

void spt_changes_text(struct spt_changes *c, struct buf *undone, struct buf *again) {
    platform_mutex_lock(&c->lock);
    for (size_t i = 0; i < c->open.items.len; i++) {
        const struct spt_change *one = &c->open.items.items[i];
        if (one->words.len > 0) {
            buf_format(again, "%lld %.*s\n", (long long)one->at_ms, (int)one->words.len, one->words.ptr);
        } else {
            if (undone->len > 0) buf_put(undone, STR(", "));
            buf_put(undone, buf_str(&one->name));
        }
    }
    platform_mutex_unlock(&c->lock);
}

str spt_changes_named(str words) {
    const str word = str_slice(words, 0, str_find(words, STR("/")));
    if (str_eq(word, STR("next"))) return STR("skip to the next song");
    if (str_eq(word, STR("previous"))) return STR("go back a song");
    if (str_eq(word, STR("pause"))) return STR("pause");
    if (str_eq(word, STR("seek"))) return STR("seek");
    if (str_eq(word, STR("repeat"))) return STR("change repeat");
    if (str_eq(word, STR("shuffle"))) return STR("change shuffle");
    if (str_eq(word, STR("volume"))) return STR("change the volume");
    return STR("play");
}

bool spt_changes_twice(str words) {
    return !str_eq(words, STR("next")) && !str_eq(words, STR("previous")) &&
           !str_starts_with(words, STR(SPT_STEER_START));
}

bool spt_changes_next(str *again, int64_t *at_ms, str *words) {
    const size_t end = str_find(*again, STR("\n"));
    const str line = str_slice(*again, 0, end);
    const size_t space = str_find(line, STR(" "));
    if (end >= again->len || space == 0 || space > 18 || space + 1 >= line.len) return false;
    *at_ms = 0;
    for (size_t i = 0; i < space; i++) {
        if (line.ptr[i] < '0' || line.ptr[i] > '9') return false;
        *at_ms = *at_ms * 10 + (line.ptr[i] - '0');
    }
    *words = str_slice(line, space + 1, line.len - space - 1);
    *again = str_slice(*again, end + 1, again->len - end - 1);
    return true;
}

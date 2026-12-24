// What he asked for that isn't done (changes.h).
#include "changes.h"

void spt_changes_init(struct spt_changes *c, struct allocator *a) {
    *c = (struct spt_changes){0};
    platform_mutex_init(&c->lock);
    strs_init(&c->names, a);
}

void spt_changes_drop(struct spt_changes *c) {
    strs_drop(&c->names);
    platform_mutex_finish(&c->lock);
    *c = (struct spt_changes){0};
}

void spt_changes_asked(struct spt_changes *c, str name) {
    platform_mutex_lock(&c->lock);
    strs_push(&c->names, name);
    platform_mutex_unlock(&c->lock);
}

void spt_changes_over(struct spt_changes *c, str name) {
    platform_mutex_lock(&c->lock);
    size_t at = 0;
    while (at < c->names.len && !str_eq(c->names.items[at], name)) at++;
    for (size_t i = at + 1; i < c->names.len; i++) c->names.items[i - 1] = c->names.items[i];
    if (at < c->names.len) c->names.len--;
    platform_mutex_unlock(&c->lock);
}

void spt_changes_text(struct spt_changes *c, struct buf *out) {
    platform_mutex_lock(&c->lock);
    for (size_t i = 0; i < c->names.len; i++) {
        if (i > 0) buf_put(out, STR(", "));
        buf_put(out, c->names.items[i]);
    }
    platform_mutex_unlock(&c->lock);
}

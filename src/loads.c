// What the pages ask the session for (loads.h).
#include "loads.h"

void spt_loads_init(struct spt_loads *l, struct allocator *a) {
    *l = (struct spt_loads){.a = a};
    platform_mutex_init(&l->lock);
}

static void loads_remove(struct spt_loads *l, size_t at) {
    buf_drop(&l->items[at].key);
    buf_drop(&l->items[at].why);
    for (size_t i = at + 1; i < l->len; i++) l->items[i - 1] = l->items[i];
    l->len--;
}

void spt_loads_drop(struct spt_loads *l) {
    while (l->len > 0) loads_remove(l, l->len - 1);
    platform_mutex_finish(&l->lock);
    *l = (struct spt_loads){0};
}

// The place of key taken out, when it has one.
static void loads_forget(struct spt_loads *l, str key) {
    for (size_t i = 0; i < l->len; i++) {
        if (str_eq(buf_str(&l->items[i].key), key)) {
            loads_remove(l, i);
            return;
        }
    }
}

static struct spt_load *loads_find(struct spt_loads *l, str key) {
    for (size_t i = 0; i < l->len; i++) {
        if (str_eq(buf_str(&l->items[i].key), key)) return &l->items[i];
    }
    return nullptr;
}

// key's place, made when there is none; nullptr when every place is still awaited.
static struct spt_load *loads_place(struct spt_loads *l, str key) {
    struct spt_load *found = loads_find(l, key);
    if (found != nullptr) return found;
    if (l->len == SPT_LOADS_MAX) {
        size_t oldest = 0;
        while (oldest < l->len && l->items[oldest].asked > 0) oldest++;
        if (oldest == l->len) return nullptr;
        loads_remove(l, oldest);
    }
    struct spt_load *item = &l->items[l->len++];
    *item = (struct spt_load){0};
    buf_init(&item->key, l->a);
    buf_put(&item->key, key);
    buf_init(&item->why, l->a);
    return item;
}

void spt_loads_asked(struct spt_loads *l, str key) {
    platform_mutex_lock(&l->lock);
    struct spt_load *item = loads_place(l, key);
    if (item != nullptr) item->asked++;
    platform_mutex_unlock(&l->lock);
}

void spt_loads_answered(struct spt_loads *l, str key, str why, uint64_t now_ms) {
    platform_mutex_lock(&l->lock);
    struct spt_load *item = why.len > 0 ? loads_place(l, key) : loads_find(l, key);
    if (item != nullptr) {
        if (item->asked > 0) item->asked--;
        item->failed = why.len > 0;
        item->at_ms = now_ms;
        buf_clear(&item->why);
        buf_put(&item->why, why);
        if (!item->failed && item->asked == 0) loads_forget(l, key);
    }
    platform_mutex_unlock(&l->lock);
}

bool spt_loads_awaited(struct spt_loads *l, str key) {
    platform_mutex_lock(&l->lock);
    const struct spt_load *item = loads_find(l, key);
    bool awaited = item != nullptr && item->asked > 0;
    platform_mutex_unlock(&l->lock);
    return awaited;
}

bool spt_loads_failed(struct spt_loads *l, str key, struct buf *why) {
    platform_mutex_lock(&l->lock);
    const struct spt_load *item = loads_find(l, key);
    bool failed = item != nullptr && item->failed;
    if (failed && why != nullptr) buf_put(why, buf_str(&item->why));
    platform_mutex_unlock(&l->lock);
    return failed;
}

bool spt_loads_due(struct spt_loads *l, str key, uint64_t now_ms) {
    platform_mutex_lock(&l->lock);
    const struct spt_load *item = loads_find(l, key);
    bool due = false;
    if (item != nullptr) {
        due = item->asked == 0 && (!item->failed || now_ms - item->at_ms >= SPT_LOAD_AGAIN_MS);
    } else { // one more than the places couldn't be noted, and would be asked for over and over
        due = l->len < SPT_LOADS_MAX;
        for (size_t i = 0; i < l->len && !due; i++) due = l->items[i].asked == 0;
    }
    platform_mutex_unlock(&l->lock);
    return due;
}

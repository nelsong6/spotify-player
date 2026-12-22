// spotify-player's database (spt_database.h): the play history and the last session, and the named calls that read and
// change them (gen/history/calls.proto), answered on the database's thread. Nothing here plays or reaches Spotify.
#include "spt_database.h"

#include "last_session.h"

#include "history/records.h"
#include "history/records.inc"

enum status spt_database_init(struct lang_backend *kept, struct error *err) {
    return lang_backend_init(kept, &spt_rec_records_tables, err);
}

enum status spt_database_open(struct house_host *host, struct lang_backend *kept, struct lang_db **out,
                              struct error *err) {
    const struct lang_db_options options = {.tables = &spt_rec_records_tables, .backend = kept};
    if (lang_db_open(host, &options, out, err) != status_ok) {
        return status_failed;
    }
    if (spt_rec_records_declare(host, err) == status_ok) {
        return status_ok;
    }
    struct error closing;
    (void)lang_db_close(*out, &closing); // what stopped it is said in err
    *out = nullptr;
    return status_failed;
}

// --- The last session

enum status spt_rec_read_last_on(struct house_node *node, struct allocator *a, const struct spt_rec_read_last_ask *in,
                                 struct spt_rec_read_last_answer *out, struct error *err) {
    (void)in;
    struct spt_rec_last_session *s = lang_new(a, &spt_rec_last_session_desc);
    uint64_t version = 0;
    if (spt_rec_last_session_get_on(node, a, STR(SPT_LAST_SESSION_KEY), s, &version, err) != status_ok) {
        return status_failed;
    }
    out->session = version != 0 ? s : nullptr;
    return status_ok;
}

enum status spt_rec_start_last_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                  const struct spt_rec_start_last_ask *in, struct spt_rec_last_kept *out,
                                  struct error *err) {
    (void)out;
    struct spt_rec_last_session s = {};
    uint64_t version = 0;
    if (spt_rec_last_session_get_on(node, a, STR(SPT_LAST_SESSION_KEY), &s, &version, err) != status_ok) {
        return status_failed;
    }
    const struct spt_last_start start = {.is_tracks = !in->has_context_uri,
                                         .context_uri = in->context_uri,
                                         .uris = in->uris.items,
                                         .uri_count = in->uris.len};
    return !spt_last_session_edit_start(&s, &start)
               ? status_ok
               : spt_rec_last_session_put_in(w, STR(SPT_LAST_SESSION_KEY), &s, &version, err);
}

enum status spt_rec_place_last_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                  const struct spt_rec_place_last_ask *in, struct spt_rec_last_kept *out,
                                  struct error *err) {
    (void)out;
    struct spt_rec_last_session s = {};
    uint64_t version = 0;
    if (spt_rec_last_session_get_on(node, a, STR(SPT_LAST_SESSION_KEY), &s, &version, err) != status_ok) {
        return status_failed;
    }
    const struct spt_last_place place = {
        .current_uri = in->current_uri, .progress_ms = in->progress_ms, .state = in->state};
    return !spt_last_session_edit_place(&s, version != 0, &place)
               ? status_ok
               : spt_rec_last_session_put_in(w, STR(SPT_LAST_SESSION_KEY), &s, &version, err);
}

// --- The plays

struct be_last_play {
    struct allocator *a;
    str key; // empty: there is none
    uint64_t version;
    struct spt_rec_play *play;
};

static bool be_last_play_is(void *ctx, str key, uint64_t version, const struct spt_rec_play *play) {
    struct be_last_play *l = ctx;
    l->key = lang_str_copy(l->a, key);
    l->version = version;
    l->play = lang_copy(l->a, &spt_rec_play_desc, play);
    return false;
}

// Whether both are one play: a play never changes when it started, or what.
static bool be_same_play(const struct spt_rec_play *x, const struct spt_rec_play *y) {
    return x->started_at_ms == y->started_at_ms && str_eq(x->track_uri, y->track_uri);
}

// The play after key (none: the first): twelve digits.
static str be_next_key(struct allocator *a, str key) {
    unsigned long long id = 0;
    for (size_t i = 0; i < key.len && key.ptr[i] >= '0' && key.ptr[i] <= '9'; i++) {
        id = id * 10 + (unsigned long long)(key.ptr[i] - '0');
    }
    struct buf b;
    buf_init(&b, a);
    buf_format(&b, "%012llu", id + 1);
    return buf_str(&b);
}

enum status spt_rec_keep_play_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                 const struct spt_rec_keep_play_ask *in, struct spt_rec_keep_play_answer *out,
                                 struct error *err) {
    if (in->play == nullptr) {
        error_set(err, "no play to keep");
        return status_failed;
    }
    uint64_t version = 0;
    if (in->key.len > 0) {
        struct spt_rec_play there = {};
        if (spt_rec_play_get_on(node, a, in->key, &there, &version, err) != status_ok) {
            return status_failed;
        }
        if (version == 0 || !be_same_play(&there, in->play)) {
            error_set(err, "%.*s is no such play", (int)in->key.len, in->key.ptr);
            return status_failed;
        }
        out->key = in->key;
        return spt_rec_play_put_in(w, in->key, in->play, &version, err);
    }
    struct be_last_play last = {.a = a};
    const struct lang_keys keys = {.descending = true, .limit = 1};
    if (spt_rec_play_list_keys_on(node, a, &keys, be_last_play_is, &last, err) != status_ok) {
        return status_failed;
    }
    if (last.key.len > 0 && be_same_play(last.play, in->play)) { // asked again: it was put, and its answer was lost
        out->key = last.key;
        version = last.version;
    } else {
        if (last.key.len > 0 && !last.play->has_end_reason) {
            last.play->has_end_reason = true;
            last.play->end_reason = STR("cut_off");
            if (spt_rec_play_put_in(w, last.key, last.play, &last.version, err) != status_ok) {
                return status_failed;
            }
        }
        out->key = be_next_key(a, last.key);
    }
    return spt_rec_play_put_in(w, out->key, in->play, &version, err);
}

// --- Bring

enum status spt_rec_bring_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                             const struct spt_rec_bring_ask *in, struct spt_rec_brought *out, struct error *err) {
    for (size_t i = 0; i < in->plays.len; i++) {
        const struct spt_rec_play_at *p = &in->plays.items[i];
        struct spt_rec_play there = {};
        uint64_t version = 0;
        if (p->play == nullptr || p->key.len == 0) {
            error_set(err, "a play without its key can't be brought");
            return status_failed;
        }
        if (spt_rec_play_get_on(node, a, p->key, &there, &version, err) != status_ok) {
            return status_failed;
        }
        if (version == 0) {
            if (spt_rec_play_put_in(w, p->key, p->play, &version, err) != status_ok) {
                return status_failed;
            }
            out->count++;
        }
    }
    if (in->last.len > 0) {
        struct spt_rec_last_session there = {};
        uint64_t version = 0;
        if (spt_rec_last_session_get_on(node, a, STR(SPT_LAST_SESSION_KEY), &there, &version, err) != status_ok) {
            return status_failed;
        }
        if (version == 0) {
            if (spt_rec_last_session_put_in(w, STR(SPT_LAST_SESSION_KEY), &in->last.items[0], &version, err) !=
                status_ok) {
                return status_failed;
            }
            out->count++;
        }
    }
    return status_ok;
}

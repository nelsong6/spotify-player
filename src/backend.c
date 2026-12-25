// spotify-player's database (spt_database.h): the play history, the last session, the shared screen and the kept
// playlists' marks, and the named calls that read and change them (gen/history/calls.proto), answered on the database's
// thread. Nothing here plays or reaches Spotify.
#include "spt_database.h"

#include "last_session.h"

#include <language/lists.h>
#include <house_backend_pc.h>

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
                                         .uri_count = in->uris.len,
                                         .radio = in->radio};
    return !spt_last_session_edit_start(&s, &start)
               ? status_ok
               : spt_rec_last_session_put_in(w, STR(SPT_LAST_SESSION_KEY), &s, &version, err);
}

enum status spt_rec_place_last_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                  const struct spt_rec_place_last_ask *in, struct spt_rec_last_kept *out,
                                  struct error *err) {
    (void)out;
    // asked at the PC that leads the backend, whose own word who has the job is the newest
    if (spt_last_place_gone(in->pc, house_backend_pc_holder(STR(HOUSE_BACKEND_JOB_SPOTIFY)))) {
        return status_ok;
    }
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

// The last session changed as edit says, and put when it was.
STATUS static enum status be_last_edited(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                         struct spt_rec_saved_radio *radio, str continue_mode, struct error *err) {
    struct spt_rec_last_session s = {};
    uint64_t version = 0;
    if (spt_rec_last_session_get_on(node, a, STR(SPT_LAST_SESSION_KEY), &s, &version, err) != status_ok) {
        return status_failed;
    }
    const bool changed = radio != nullptr ? spt_last_session_edit_radio(&s, version != 0, radio)
                                          : spt_last_session_edit_mode(&s, spt_last_continue_mode(continue_mode));
    return !changed ? status_ok : spt_rec_last_session_put_in(w, STR(SPT_LAST_SESSION_KEY), &s, &version, err);
}

enum status spt_rec_radio_last_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                  const struct spt_rec_radio_last_ask *in, struct spt_rec_last_kept *out,
                                  struct error *err) {
    (void)out;
    if (in->radio == nullptr) {
        error_set(err, "no radio to keep");
        return status_failed;
    }
    return be_last_edited(node, w, a, in->radio, STR(""), err);
}

enum status spt_rec_mode_last_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                 const struct spt_rec_mode_last_ask *in, struct spt_rec_last_kept *out,
                                 struct error *err) {
    (void)out;
    return be_last_edited(node, w, a, nullptr, in->continue_mode, err);
}

// --- The shared screen: one

#define BE_SCREEN_KEY "shared"

enum status spt_rec_read_screen_on(struct house_node *node, struct allocator *a, const struct spt_rec_read_screen_ask *in,
                                   struct spt_rec_read_screen_answer *out, struct error *err) {
    (void)in;
    struct spt_rec_screen *s = lang_new(a, &spt_rec_screen_desc);
    uint64_t version = 0;
    if (spt_rec_screen_get_on(node, a, STR(BE_SCREEN_KEY), s, &version, err) != status_ok) {
        return status_failed;
    }
    out->screen = version != 0 ? s : nullptr;
    return status_ok;
}

enum status spt_rec_keep_screen_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                   const struct spt_rec_keep_screen_ask *in, struct spt_rec_screen_kept *out,
                                   struct error *err) {
    (void)out;
    struct spt_rec_screen s = {};
    uint64_t version = 0;
    if (spt_rec_screen_get_on(node, a, STR(BE_SCREEN_KEY), &s, &version, err) != status_ok) {
        return status_failed;
    }
    if (version != 0 && str_eq(s.screen_json, in->screen_json) && str_eq(s.controller, in->controller)) {
        return status_ok;
    }
    s.screen_json = in->screen_json;
    s.controller = in->controller;
    return spt_rec_screen_put_in(w, STR(BE_SCREEN_KEY), &s, &version, err);
}

// --- What the session takes along: one

#define BE_CARRIED_KEY "shared"

enum status spt_rec_read_carried_on(struct house_node *node, struct allocator *a, const struct spt_rec_read_carried_ask *in,
                                    struct spt_rec_read_carried_answer *out, struct error *err) {
    (void)in;
    struct spt_rec_carried *c = lang_new(a, &spt_rec_carried_desc);
    uint64_t version = 0;
    if (spt_rec_carried_get_on(node, a, STR(BE_CARRIED_KEY), c, &version, err) != status_ok) {
        return status_failed;
    }
    out->carried = version != 0 ? c : nullptr;
    return status_ok;
}

enum status spt_rec_keep_carried_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                    const struct spt_rec_keep_carried_ask *in, struct spt_rec_carried_kept *out,
                                    struct error *err) {
    (void)out;
    if (in->carried == nullptr || spt_last_place_gone(in->pc, house_backend_pc_holder(STR(HOUSE_BACKEND_JOB_SPOTIFY)))) {
        return status_ok;
    }
    struct spt_rec_carried there = {};
    uint64_t version = 0;
    if (spt_rec_carried_get_on(node, a, STR(BE_CARRIED_KEY), &there, &version, err) != status_ok) {
        return status_failed;
    }
    return spt_rec_carried_put_in(w, STR(BE_CARRIED_KEY), in->carried, &version, err);
}

// --- The kept playlists

enum status spt_rec_read_playlist_on(struct house_node *node, struct allocator *a,
                                     const struct spt_rec_read_playlist_ask *in, struct spt_rec_read_playlist_answer *out,
                                     struct error *err) {
    struct spt_rec_kept_playlist *p = lang_new(a, &spt_rec_kept_playlist_desc);
    uint64_t version = 0;
    if (spt_rec_kept_playlist_get_on(node, a, in->id, p, &version, err) != status_ok) {
        return status_failed;
    }
    out->kept = version != 0 ? p : nullptr;
    return status_ok;
}

enum status spt_rec_keep_playlist_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                     const struct spt_rec_keep_playlist_ask *in, struct spt_rec_playlist_kept *out,
                                     struct error *err) {
    (void)out;
    if (in->id.len == 0 || in->kept == nullptr) {
        error_set(err, "no playlist to keep");
        return status_failed;
    }
    struct spt_rec_kept_playlist p = {};
    uint64_t version = 0;
    if (spt_rec_kept_playlist_get_on(node, a, in->id, &p, &version, err) != status_ok) {
        return status_failed;
    }
    const struct spt_rec_kept_playlist *now = in->kept;
    if (now->has_history_after_ms && (!p.has_history_after_ms || p.history_after_ms < now->history_after_ms)) {
        p.has_history_after_ms = true;
        p.history_after_ms = now->history_after_ms;
    }
    if (now->has_last_kept_ms) {
        p.has_last_kept_ms = true;
        p.last_kept_ms = now->last_kept_ms;
    }
    if (now->has_kept_at) {
        p.has_kept_at = true;
        p.kept_at = now->kept_at;
    }
    return spt_rec_kept_playlist_put_in(w, in->id, &p, &version, err);
}

// --- Where it plays

enum status spt_rec_where_plays_on(struct house_node *node, struct allocator *a, const struct spt_rec_where_plays_ask *in,
                                   struct spt_rec_where_plays_answer *out, struct error *err) {
    (void)node, (void)in, (void)err;
    out->pc = lang_str_copy(a, house_backend_pc_holder(STR(HOUSE_BACKEND_JOB_SPOTIFY)));
    return status_ok;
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

// ix's own plays are numbered from here, and history.db's, which a release brings at any time (BringOutside), are below
// it: they come first, as they were played first, and none ever takes another's number.
enum : uint64_t { BE_OWN_FROM = 1'000'000 };

// A play's number, of its key's twelve digits; 0: it isn't one.
static uint64_t be_number(str key) {
    uint64_t id = 0;
    for (size_t i = 0; i < key.len; i++) {
        if (key.len != 12 || key.ptr[i] < '0' || key.ptr[i] > '9') {
            return 0;
        }
        id = id * 10 + (uint64_t)(key.ptr[i] - '0');
    }
    return id;
}

// ix's play after key (none: the first).
static str be_next_key(struct allocator *a, str key) {
    const uint64_t last = be_number(key);
    struct buf b;
    buf_init(&b, a);
    buf_format(&b, "%012llu", (unsigned long long)(last < BE_OWN_FROM ? BE_OWN_FROM : last + 1));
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
        out->number = be_number(in->key);
        if (version == 0) {
            return status_ok; // he deleted it as it played: nothing of it is kept again
        }
        if (!be_same_play(&there, in->play)) {
            error_set(err, "%.*s is no such play", (int)in->key.len, in->key.ptr);
            return status_failed;
        }
        return spt_rec_play_put_in(w, in->key, in->play, &version, err);
    }
    struct be_last_play last = {.a = a};
    const struct lang_keys keys = {.descending = true, .limit = 1};
    if (spt_rec_play_list_keys_on(node, a, &keys, be_last_play_is, &last, err) != status_ok) {
        return status_failed;
    }
    str key = last.key;
    if (last.key.len > 0 && be_same_play(last.play, in->play)) { // asked again: it was put, and its answer was lost
        version = last.version;
    } else {
        if (last.key.len > 0 && !last.play->has_end_reason) {
            last.play->has_end_reason = true;
            last.play->end_reason = STR("cut_off");
            if (spt_rec_play_put_in(w, last.key, last.play, &last.version, err) != status_ok) {
                return status_failed;
            }
        }
        key = be_next_key(a, last.key);
    }
    out->number = be_number(key);
    return spt_rec_play_put_in(w, key, in->play, &version, err);
}

// --- Plays, and one deleted

enum : size_t { BE_PAGE = 500 };

struct be_page {
    struct allocator *a;
    struct spt_rec_plays_answer *out;
};

static bool be_page_one(void *ctx, str key, uint64_t version, const struct spt_rec_play *play) {
    (void)version;
    struct be_page *p = ctx;
    if (p->out->rows.len == BE_PAGE) {
        p->out->more = true;
        return false;
    }
    struct spt_rec_play_row *row = &p->out->rows.items[p->out->rows.len++];
    *row = (struct spt_rec_play_row){.key = lang_str_copy(p->a, key),
                                     .started_at_ms = play->started_at_ms,
                                     .track_uri = lang_str_copy(p->a, play->track_uri),
                                     .name = lang_str_copy(p->a, play->has_name ? play->name : STR(""))};
    row->artists.items = play->artists.len > 0 ? ALLOC(p->a, str, play->artists.len) : nullptr;
    for (; row->artists.len < play->artists.len; row->artists.len++) {
        row->artists.items[row->artists.len] = lang_str_copy(p->a, play->artists.items[row->artists.len].name);
    }
    return true;
}

enum status spt_rec_plays_on(struct house_node *node, struct allocator *a, const struct spt_rec_plays_ask *in,
                             struct spt_rec_plays_answer *out, struct error *err) {
    struct be_page p = {.a = a, .out = out};
    out->rows.items = ALLOC(a, struct spt_rec_play_row, BE_PAGE);
    const struct lang_keys keys = {.after = in->after, .descending = true};
    return spt_rec_play_list_keys_on(node, a, &keys, be_page_one, &p, err);
}

struct be_song {
    struct allocator *a;
    struct be_song_play {
        str key;
        uint64_t version;
    } *items;
    size_t len, cap;
};

static bool be_song_one(void *ctx, str key, uint64_t version, const struct spt_rec_play *play) {
    (void)play;
    struct be_song *s = ctx;
    if (s->len == s->cap) {
        const size_t cap = s->cap == 0 ? 16 : s->cap * 2;
        s->items = s->cap == 0 ? ALLOC(s->a, struct be_song_play, cap) : ALLOC_RESIZE(s->a, s->items, s->cap, cap);
        s->cap = cap;
    }
    s->items[s->len++] = (struct be_song_play){.key = lang_str_copy(s->a, key), .version = version};
    return true;
}

enum status spt_rec_forget_play_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                   const struct spt_rec_forget_play_ask *in, struct spt_rec_forgot *out,
                                   struct error *err) {
    struct spt_rec_play play = {};
    uint64_t version = 0;
    if (spt_rec_play_get_on(node, a, in->key, &play, &version, err) != status_ok) {
        return status_failed;
    }
    if (version == 0) {
        return status_ok;
    }
    struct be_song song = {.a = a};
    if (!in->song) {
        (void)be_song_one(&song, in->key, version, &play);
    } else if (spt_rec_play_list_by_track_on(node, a, &play.track_uri, &play.track_uri, nullptr, be_song_one, &song,
                                             err) != status_ok) {
        return status_failed;
    }
    for (size_t i = 0; i < song.len; i++) {
        const struct be_song_play *gone = &song.items[i];
        struct spt_rec_play_gone mark = {.play = gone->key};
        struct spt_rec_play_gone there = {};
        uint64_t marked = 0; // one of its number can have been deleted before
        if (spt_rec_play_remove_in(w, gone->key, gone->version, err) != status_ok ||
            spt_rec_play_gone_get_on(node, a, gone->key, &there, &marked, err) != status_ok ||
            (marked == 0 && spt_rec_play_gone_put_in(w, &mark, &marked, err) != status_ok)) {
            return status_failed;
        }
    }
    out->plays = song.len;
    return status_ok;
}

// Whether he deleted the play at key: what is brought doesn't put it again.
STATUS static enum status be_is_gone(struct house_node *node, struct allocator *a, str key, bool *gone, struct error *err) {
    struct spt_rec_play_gone mark = {};
    uint64_t version = 0;
    const enum status s = spt_rec_play_gone_get_on(node, a, key, &mark, &version, err);
    *gone = s == status_ok && version != 0;
    return s;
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
        bool gone = false;
        if (version == 0 && be_is_gone(node, a, p->key, &gone, err) != status_ok) {
            return status_failed;
        }
        if (version == 0 && !gone) {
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

// --- BringOutside

#define BE_SCREEN_KEY "shared"

// One that is there: the same as the one brought, or ix's own, kept and named by its place in the ask.
static void be_there(bool same, size_t place, struct spt_rec_brought_outside *out) {
    if (same) {
        out->same++;
        return;
    }
    out->kept.items[out->kept.len++] = (uint32_t)place;
}

// history.db's play, its row's number the key. One still playing in the copy brought was cut off, once ix has played
// since: only the last play there is can be playing.
STATUS static enum status be_play_outside(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                          const struct spt_rec_play_at *p, size_t place, bool ix_played,
                                          struct spt_rec_brought_outside *out, struct error *err) {
    const uint64_t number = be_number(p->key);
    if (p->play == nullptr || number == 0 || number >= BE_OWN_FROM) {
        error_set(err, "the play %.*s can't be brought: its number isn't one of 1 to %llu", (int)p->key.len, p->key.ptr,
                  (unsigned long long)(BE_OWN_FROM - 1));
        return status_failed;
    }
    struct spt_rec_play play = *p->play;
    if (ix_played && !play.has_end_reason) {
        play.has_end_reason = true;
        play.end_reason = STR("cut_off");
    }
    struct spt_rec_play there = {};
    uint64_t version = 0;
    if (spt_rec_play_get_on(node, a, p->key, &there, &version, err) != status_ok) {
        return status_failed;
    }
    bool gone = false;
    if (version == 0 && be_is_gone(node, a, p->key, &gone, err) != status_ok) {
        return status_failed;
    }
    if (gone) {
        out->same++; // as he left it
        return status_ok;
    }
    if (version != 0 && !be_same_play(&there, &play)) { // neither of the two may be lost
        error_set(err, "the play %.*s in ix is another than the one brought", (int)p->key.len, p->key.ptr);
        return status_failed;
    }
    if (version != 0 && (there.has_ended_at_ms || !play.has_ended_at_ms)) {
        be_there(lang_same(a, &spt_rec_play_desc, &there, &play), place, out);
        return status_ok;
    }
    out->put++;
    return spt_rec_play_put_in(w, p->key, &play, &version, err);
}

STATUS static enum status be_last_outside(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                          const struct spt_rec_last_session *last, size_t place,
                                          struct spt_rec_brought_outside *out, struct error *err) {
    struct spt_rec_last_session there = {};
    uint64_t version = 0;
    if (spt_rec_last_session_get_on(node, a, STR(SPT_LAST_SESSION_KEY), &there, &version, err) != status_ok) {
        return status_failed;
    }
    if (version != 0) {
        be_there(lang_same(a, &spt_rec_last_session_desc, &there, last), place, out);
        return status_ok;
    }
    out->put++;
    return spt_rec_last_session_put_in(w, STR(SPT_LAST_SESSION_KEY), last, &version, err);
}

STATUS static enum status be_screen_outside(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                            const struct spt_rec_screen *screen, size_t place,
                                            struct spt_rec_brought_outside *out, struct error *err) {
    struct spt_rec_screen there = {};
    uint64_t version = 0;
    if (spt_rec_screen_get_on(node, a, STR(BE_SCREEN_KEY), &there, &version, err) != status_ok) {
        return status_failed;
    }
    if (version != 0) {
        be_there(lang_same(a, &spt_rec_screen_desc, &there, screen), place, out);
        return status_ok;
    }
    out->put++;
    return spt_rec_screen_put_in(w, STR(BE_SCREEN_KEY), screen, &version, err);
}

STATUS static enum status be_playlist_outside(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                              const struct spt_rec_kept_at *k, size_t place,
                                              struct spt_rec_brought_outside *out, struct error *err) {
    if (k->id.len == 0 || k->kept == nullptr) {
        error_set(err, "a kept playlist without its id can't be brought");
        return status_failed;
    }
    struct spt_rec_kept_playlist there = {};
    uint64_t version = 0;
    if (spt_rec_kept_playlist_get_on(node, a, k->id, &there, &version, err) != status_ok) {
        return status_failed;
    }
    if (version != 0) {
        be_there(lang_same(a, &spt_rec_kept_playlist_desc, &there, k->kept), place, out);
        return status_ok;
    }
    out->put++;
    return spt_rec_kept_playlist_put_in(w, k->id, k->kept, &version, err);
}

enum status spt_rec_bring_outside_on(struct house_node *node, struct lang_writing *w, struct allocator *a,
                                     const struct spt_rec_bring_outside_ask *in, struct spt_rec_brought_outside *out,
                                     struct error *err) {
    const size_t count = in->plays.len + in->last.len + in->screen.len + in->kept.len;
    out->kept.items = count > 0 ? ALLOC(a, uint32_t, count) : nullptr; // each is named at most once
    size_t place = 0;
    struct be_last_play last = {.a = a};
    const struct lang_keys keys = {.descending = true, .limit = 1};
    enum status s = in->plays.len > 0 ? spt_rec_play_list_keys_on(node, a, &keys, be_last_play_is, &last, err) : status_ok;
    const bool ix_played = be_number(last.key) >= BE_OWN_FROM;
    for (size_t i = 0; i < in->plays.len && s == status_ok; i++) {
        s = be_play_outside(node, w, a, &in->plays.items[i], place++, ix_played, out, err);
    }
    for (size_t i = 0; i < in->last.len && s == status_ok; i++) {
        s = be_last_outside(node, w, a, &in->last.items[i], place++, out, err);
    }
    for (size_t i = 0; i < in->screen.len && s == status_ok; i++) {
        s = be_screen_outside(node, w, a, &in->screen.items[i], place++, out, err);
    }
    for (size_t i = 0; i < in->kept.len && s == status_ok; i++) {
        s = be_playlist_outside(node, w, a, &in->kept.items[i], place++, out, err);
    }
    return s;
}

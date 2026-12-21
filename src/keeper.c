// The kept playlists. See keeper.h.
//
// Where it departs from the Rust: how far the listening history was acted on is recorded once the songs it shows have
// left the playlist, not before they are asked to, so a removal Spotify refused is made by a later pass.
#include "keeper.h"

#include "utils.h"

#include "base/dates.h"
#include "platform/core.h"

#include <yyjson.h>

// The most radios one pass fetches to fill a radio playlist, the most items one playlist request takes, and a page's.
#define KEEPER_RADIOS 10
#define KEEPER_CHUNK ((size_t)100)
#define KEEPER_PAGE ((size_t)50)

const struct spt_kept_playlist spt_kept_playlists[2] = {
    {.id = {"7surudSXNGQsQLp3Fh7DtY", 22}, .radio_from = {"0vg39Xm6TsRJNoie3g1JtP", 22}, .buffer = 200}, // spt radio
    {.id = {"44kbHrTDEDUHAtPn5OolDW", 22}},                                                              // Bike
};

void spt_keeper_played(const str *items, size_t count, const struct spt_keeper_play *plays, size_t play_count,
                       const int64_t *after_ms, str current, bool *played) {
    size_t before = 0; // the items before the radio's song
    for (size_t i = 0; i < count && current.len > 0; i++) {
        if (str_eq(items[i], current)) {
            before = i;
            break;
        }
    }
    for (size_t i = 0; i < count; i++) {
        played[i] = i < before;
        for (size_t p = 0; p < play_count && !played[i]; p++) {
            played[i] = (after_ms == nullptr || plays[p].at_ms > *after_ms) && str_eq(plays[p].uri, items[i]);
        }
        if (current.len > 0 && str_eq(items[i], current)) played[i] = false;
    }
}

// One pass's memory, let go of as it ends: uris, plays, texts.
struct keeper_pass {
    const struct spt_keeper_from *f;
    struct allocator *a;
    yyjson_doc *history; // the last 50 plays, asked for once a pass, when a playlist has moved on
};

static str keeper_text(yyjson_val *v, const char *key) {
    yyjson_val *t = yyjson_obj_get(v, key);
    return yyjson_is_str(t) ? (str){yyjson_get_str(t), yyjson_get_len(t)} : (str){0};
}

STATUS static enum status keeper_get(const struct keeper_pass *k, str endpoint, yyjson_doc **out, struct error *err) {
    struct buf answer;
    buf_init(&answer, k->f->a);
    enum status st = k->f->web(k->f->ctx, STR("GET"), endpoint, false, STR(""), &answer, err);
    *out = st == status_ok ? yyjson_read(answer.ptr, answer.len, 0) : nullptr;
    if (st == status_ok && *out == nullptr) {
        error_set(err, "Spotify's answer to %.*s doesn't read", (int)endpoint.len, endpoint.ptr);
        st = status_failed;
    }
    buf_drop(&answer);
    return st;
}

STATUS static enum status keeper_web_get(void *ctx, str endpoint, struct buf *out, struct error *err) {
    const struct spt_keeper_from *f = ctx;
    return f->web(f->ctx, STR("GET"), endpoint, false, STR(""), out, err);
}

// playlist_item_uris: every song and episode of the playlist, in its order.
STATUS static enum status keeper_items(const struct keeper_pass *k, str id, struct strs *out, struct error *err) {
    struct buf endpoint;
    buf_init(&endpoint, k->a);
    for (size_t offset = 0;; offset += KEEPER_PAGE) {
        buf_clear(&endpoint);
        buf_format(&endpoint, "playlists/%.*s/items?market=from_token&limit=%zu&offset=%zu", (int)id.len, id.ptr,
                   KEEPER_PAGE, offset);
        yyjson_doc *doc = nullptr;
        if (keeper_get(k, buf_str(&endpoint), &doc, err) != status_ok) return status_failed;
        yyjson_val *items = yyjson_obj_get(yyjson_doc_get_root(doc), "items"), *item = nullptr;
        const bool page = yyjson_is_arr(items);
        const size_t n = yyjson_arr_size(items);
        size_t at = 0, max = 0;
        yyjson_arr_foreach(items, at, max, item) {
            yyjson_val *song = yyjson_obj_get(item, "item");
            if (!yyjson_is_obj(song)) song = yyjson_obj_get(item, "track");
            const str uri = keeper_text(song, "uri");
            // a local file has no id, and stays
            if (str_starts_with(uri, STR("spotify:track:")) || str_starts_with(uri, STR("spotify:episode:"))) {
                strs_push(out, alloc_str(k->a, uri));
            }
        }
        yyjson_doc_free(doc);
        if (!page) {
            error_set(err, "the playlist's songs don't read"); // never taken for an empty playlist
            return status_failed;
        }
        if (n < KEEPER_PAGE) return status_ok;
    }
}

// The songs the history shows were played from the playlist.
static struct spt_keeper_play *keeper_plays(const struct keeper_pass *k, str playlist_uri, size_t *count) {
    yyjson_val *items = yyjson_obj_get(yyjson_doc_get_root(k->history), "items"), *item = nullptr;
    struct spt_keeper_play *plays = ALLOC_ZEROED(k->a, struct spt_keeper_play, yyjson_arr_size(items) + 1);
    size_t at = 0, max = 0;
    yyjson_arr_foreach(items, at, max, item) {
        const str uri = keeper_text(yyjson_obj_get(item, "track"), "uri");
        struct date_moment when;
        if (str_eq(keeper_text(yyjson_obj_get(item, "context"), "uri"), playlist_uri) && uri.len > 0 &&
            date_rfc3339_parse(keeper_text(item, "played_at"), &when)) {
            plays[(*count)++] = (struct spt_keeper_play){.at_ms = when.unix * 1000 + when.nanos / 1'000'000, .uri = uri};
        }
    }
    return plays;
}

// The songs added to the playlist's end, or every occurrence of them removed, KEEPER_CHUNK a request.
STATUS static enum status keeper_change(const struct keeper_pass *k, bool add, str id, const struct strs *uris,
                                        struct error *err) {
    struct buf endpoint, body, answer;
    buf_init(&endpoint, k->a);
    buf_init(&body, k->a);
    buf_init(&answer, k->a);
    buf_format(&endpoint, "playlists/%.*s/items", (int)id.len, id.ptr);
    for (size_t from = 0; from < uris->len; from += KEEPER_CHUNK) {
        buf_clear(&body);
        struct decl_json_writer w;
        decl_json_writer_init(&w, &body, decl_json_compact);
        decl_json_object_begin(&w);
        decl_json_key(&w, add ? STR("uris") : STR("items"));
        decl_json_array_begin(&w);
        for (size_t i = from; i < uris->len && i < from + KEEPER_CHUNK; i++) {
            if (add) {
                decl_json_string(&w, uris->items[i]);
                continue;
            }
            decl_json_object_begin(&w);
            decl_json_key(&w, STR("uri"));
            decl_json_string(&w, uris->items[i]);
            decl_json_object_end(&w);
        }
        decl_json_array_end(&w);
        decl_json_object_end(&w);
        struct error why;
        if (k->f->web(k->f->ctx, add ? STR("POST") : STR("DELETE"), buf_str(&endpoint), true, buf_str(&body), &answer,
                      &why) != status_ok) {
            error_set(err, "%s: %s", add ? "add radio songs" : "remove played songs", why.text);
            return status_failed;
        }
    }
    return status_ok;
}

static bool keeper_has(const struct strs *set, str uri) {
    for (size_t i = 0; i < set->len; i++) {
        if (str_eq(set->items[i], uri)) return true;
    }
    return false;
}

// The radio playlist refilled until it has buffer songs ahead; have is what it has now.
STATUS static enum status keeper_refill(const struct keeper_pass *k, const struct spt_kept_playlist *p,
                                        struct strs *have, struct error *err) {
    for (int radios = 0; radios < KEEPER_RADIOS && have->len < p->buffer && !k->f->over(k->f->ctx); radios++) {
        struct spt_track seed;
        if (spt_random_playlist_track(k->a, keeper_web_get, (void *)k->f, p->radio_from, &seed, err) != status_ok) {
            return status_failed;
        }
        struct buf seed_uri, ids, uri;
        buf_init(&seed_uri, k->a);
        buf_init(&ids, k->a);
        buf_init(&uri, k->a);
        spt_id_uri(&seed_uri, spt_id_track, buf_str(&seed.id.id));
        if (k->f->radio(k->f->ctx, buf_str(&seed_uri), &ids, err) != status_ok) return status_failed;
        // songs already in the playlist, played or ahead, aren't added again
        struct strs new;
        strs_init(&new, k->a);
        if (!keeper_has(have, buf_str(&seed_uri))) strs_push(&new, buf_str(&seed_uri));
        yyjson_doc *doc = yyjson_read(ids.ptr, ids.len, 0);
        size_t at = 0, max = 0;
        yyjson_val *id = nullptr;
        yyjson_arr_foreach(yyjson_doc_get_root(doc), at, max, id) {
            buf_clear(&uri);
            spt_id_uri(&uri, spt_id_track, (str){yyjson_get_str(id), yyjson_get_len(id)});
            if (!keeper_has(have, buf_str(&uri)) && !keeper_has(&new, buf_str(&uri))) {
                strs_push(&new, alloc_str(k->a, buf_str(&uri)));
            }
        }
        yyjson_doc_free(doc);
        if (keeper_change(k, true, p->id, &new, err) != status_ok) return status_failed;
        for (size_t i = 0; i < new.len; i++) {
            strs_push(have, new.items[i]);
        }
        spt_log(spt_log_info, "Added %zu songs to spotify:playlist:%.*s from a radio of %.*s", new.len, (int)p->id.len,
                p->id.ptr, (int)seed.name.len, seed.name.ptr);
    }
    return status_ok;
}

// What a pass found, for the playlist's record.
struct keeper_kept {
    bool has_history_after, done;
    int64_t history_after_ms, now_ms;
    str song;
};

static bool keeper_record_edit(void *ctx, struct spt_rec_kept_playlist *record, bool found) {
    (void)found;
    const struct keeper_kept *k = ctx;
    if (k->has_history_after &&
        (!record->has_history_after_ms || record->history_after_ms < k->history_after_ms)) {
        record->has_history_after_ms = true;
        record->history_after_ms = k->history_after_ms;
    }
    if (k->done) {
        record->has_last_kept_ms = true;
        record->last_kept_ms = k->now_ms;
        record->has_kept_at = true;
        record->kept_at = k->song;
    }
    return true;
}

// Keeps one playlist. song is what plays from it, and is where the radio is when the radio is on it.
STATUS static enum status keeper_keep(const struct keeper_pass *k, const struct spt_kept_playlist *p, str playlist_uri,
                                      str song, bool radio_here, const struct spt_rec_kept_playlist *record,
                                      struct error *err) {
    struct strs items, remove, have;
    strs_init(&items, k->a);
    strs_init(&remove, k->a);
    strs_init(&have, k->a);
    if (keeper_items(k, p->id, &items, err) != status_ok) return status_failed;
    size_t play_count = 0;
    const struct spt_keeper_play *plays = keeper_plays(k, playlist_uri, &play_count);
    bool *played = ALLOC_ZEROED(k->a, bool, items.len + 1);
    spt_keeper_played(items.items, items.len, plays, play_count,
                      record->has_history_after_ms ? &record->history_after_ms : nullptr,
                      radio_here ? song : STR(""), played);
    for (size_t i = 0; i < items.len; i++) {
        struct strs *to = played[i] ? &remove : &have;
        if (!keeper_has(to, items.items[i])) strs_push(to, items.items[i]);
    }
    if (keeper_change(k, false, p->id, &remove, err) != status_ok) return status_failed;
    if (remove.len > 0) {
        spt_log(spt_log_info, "Removed %zu played songs from %.*s", remove.len, (int)playlist_uri.len, playlist_uri.ptr);
    }
    struct keeper_kept kept = {.now_ms = platform_unix_ms(), .song = song};
    for (size_t i = 0; i < play_count; i++) {
        if (!kept.has_history_after || plays[i].at_ms > kept.history_after_ms) {
            kept.has_history_after = true;
            kept.history_after_ms = plays[i].at_ms;
        }
    }
    if (spt_rec_kept_playlist_update(k->f->host, k->a, p->id, keeper_record_edit, &kept, err) != status_ok ||
        (p->radio_from.len > 0 && keeper_refill(k, p, &have, err) != status_ok) || k->f->over(k->f->ctx)) {
        return status_failed;
    }
    kept.done = true;
    return spt_rec_kept_playlist_update(k->f->host, k->a, p->id, keeper_record_edit, &kept, err);
}

STATUS enum status spt_keeper_pass(const struct spt_keeper_from *f, const struct spt_kept_playlist *kept, size_t count,
                                   struct error *err) {
    struct alloc_arena arena;
    alloc_arena_init(&arena, f->a);
    struct keeper_pass k = {.f = f, .a = &arena.allocator};
    // where the radio is, from the session that owns it, and what Spotify plays elsewhere when the session follows it
    struct spt_rec_last_session saved;
    struct buf followed_context, followed_song, failed, uri;
    buf_init(&followed_context, k.a);
    buf_init(&followed_song, k.a);
    buf_init(&failed, k.a);
    buf_init(&uri, k.a);
    uint64_t version = 0;
    enum status st = spt_rec_last_session_get(f->host, k.a, STR(SPT_LAST_SESSION_KEY), &saved, &version, err);
    const bool follows = f->followed(f->ctx, &followed_context, &followed_song);
    for (size_t i = 0; i < count && st == status_ok && !f->over(f->ctx); i++) {
        buf_clear(&uri);
        spt_id_uri(&uri, spt_id_playlist, kept[i].id);
        const bool radio_here = saved.has_context_uri && str_eq(saved.context_uri, buf_str(&uri));
        str song = {0};
        if (radio_here) {
            song = saved.has_current_uri ? saved.current_uri : (str){0};
        } else if (follows && str_eq(buf_str(&followed_context), buf_str(&uri))) {
            song = buf_str(&followed_song);
        }
        struct spt_rec_kept_playlist record;
        st = spt_rec_kept_playlist_get(f->host, k.a, kept[i].id, &record, &version, err);
        // a playlist is kept again once what plays from it has moved on
        if (st != status_ok || song.len == 0 || (record.has_kept_at && str_eq(record.kept_at, song))) continue;
        if (k.history == nullptr) {
            st = keeper_get(&k, STR("me/player/recently-played?limit=50"), &k.history, err);
            if (st != status_ok) break;
        }
        struct error why = {};
        if (keeper_keep(&k, &kept[i], buf_str(&uri), song, radio_here, &record, &why) != status_ok &&
            !f->over(f->ctx)) {
            spt_log(spt_log_error, "Failed to keep playlist %.*s: %s", (int)uri.len, uri.ptr, why.text);
            buf_format(&failed, "%s%.*s (%s)", failed.len > 0 ? "; " : "", (int)uri.len, uri.ptr, why.text);
        }
    }
    if (st == status_ok && failed.len > 0) {
        error_set(err, "%.*s", (int)failed.len, failed.ptr);
        st = status_failed;
    }
    yyjson_doc_free(k.history);
    alloc_arena_finish(&arena);
    return st;
}

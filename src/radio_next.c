// The next radio when the playback runs out. See radio_next.h.
//
// Where it departs from the Rust:
// - Each of the radio's songs is asked of the player's own metadata, not of the Web API: fifty requests there are more
//   than the budget lets out in two minutes, and the music would have stopped for as long.
// - The radio is loaded into the session's own player, not started through the Web API on the session's device, and
//   its page and its playback are recorded in one change, before it plays.
#include "radio_next.h"

#include "asks.h"
#include "utils.h"

#include <yyjson.h>

STATUS static enum status next_song(const struct spt_next_from *f, str uri, struct spt_track *out, struct error *err) {
    struct librespot_spotify_uri id;
    if (librespot_spotify_uri_read(uri, &id, err) != status_ok) return status_failed;
    if (id.kind != librespot_uri_track) {
        error_set(err, "%.*s isn't a track", (int)uri.len, uri.ptr);
        return status_failed;
    }
    struct buf json;
    buf_init(&json, f->a);
    enum status st = f->song(f->ctx, &id, &json, err);
    if (st == status_ok) {
        yyjson_doc *doc = yyjson_read(json.ptr, json.len, 0);
        if (doc == nullptr || !spt_track_from_api(yyjson_doc_get_root(doc), 0, out, f->a)) {
            error_set(err, "%.*s's details don't read", (int)uri.len, uri.ptr);
            st = status_failed;
        }
        yyjson_doc_free(doc);
    }
    buf_drop(&json);
    return st;
}

// radio_tracks: the radio's songs in its order, those whose details fail left out, the seed first.
STATUS static enum status next_tracks(const struct spt_next_from *f, str seed_uri, struct spt_track *seed,
                                      struct spt_track_list *out, struct error *err) {
    struct buf ids;
    buf_init(&ids, f->a);
    enum status st = f->radio(f->ctx, seed_uri, &ids, err);
    yyjson_doc *doc = st == status_ok ? yyjson_read(ids.ptr, ids.len, 0) : nullptr;
    if (st == status_ok && !yyjson_is_arr(yyjson_doc_get_root(doc))) {
        error_set(err, "the radio's songs don't read");
        st = status_failed;
    }
    size_t at = 0, max = 0;
    yyjson_val *id = nullptr;
    struct buf uri;
    buf_init(&uri, f->a);
    yyjson_arr_foreach(yyjson_doc_get_root(doc), at, max, id) {
        if (st != status_ok || f->now(f->ctx) != spt_next_silent) break;
        buf_clear(&uri);
        spt_id_uri(&uri, spt_id_track, (str){yyjson_get_str(id), yyjson_get_len(id)});
        struct spt_track track;
        struct error why;
        if (next_song(f, buf_str(&uri), &track, &why) != status_ok) {
            spt_log(spt_log_warn, "Failed to fetch radio track %.*s: %s", (int)uri.len, uri.ptr, why.text);
            continue;
        }
        *DECL_PUSH(out->items, f->a) = track;
    }
    buf_drop(&uri);
    yyjson_doc_free(doc);
    buf_drop(&ids);
    if (st == status_ok) spt_move_seed_track_to_front(out, seed);
    return st;
}

// start_track_radio: recorded, then loaded.
STATUS static enum status next_start(const struct spt_next_from *f, struct spt_track *seed, str source,
                                     struct error *err) {
    struct spt_saved_radio radio = {.source_playlist.some = source.len > 0};
    struct buf seed_uri;
    buf_init(&seed_uri, f->a);
    spt_id_uri(&seed_uri, spt_id_track, buf_str(&seed->id.id));
    spt_radio_id(&radio.uri, &radio.kind, buf_str(&seed_uri), buf_str(&seed->name), f->a);
    if (source.len > 0) {
        buf_init(&radio.source_playlist.value, f->a);
        buf_put(&radio.source_playlist.value, source);
    }
    struct spt_track_list tracks = {0};
    enum status st = next_tracks(f, buf_str(&seed_uri), seed, &tracks, err);
    // somebody started something meanwhile, or the session goes: neither is to be taken over
    if (st == status_ok && f->now(f->ctx) == spt_next_silent) {
        for (size_t i = 0; i < tracks.items.len; i++) {
            *DECL_PUSH(radio.tracks, f->a) = tracks.items.items[i]; // moved
        }
        tracks.items.len = 0;
        struct alloc_arena arena;
        alloc_arena_init(&arena, f->a);
        struct buf *texts = ALLOC_ZEROED(&arena.allocator, struct buf, radio.tracks.len + 1);
        str *uris = ALLOC_ZEROED(&arena.allocator, str, radio.tracks.len + 1);
        for (size_t i = 0; i < radio.tracks.len; i++) {
            buf_init(&texts[i], &arena.allocator);
            spt_id_uri(&texts[i], spt_id_track, buf_str(&radio.tracks.items[i].id.id));
            uris[i] = buf_str(&texts[i]);
        }
        const struct spt_last_start start = {.is_tracks = true,
                                             .uris = uris,
                                             .uri_count = radio.tracks.len,
                                             .radio = spt_last_radio_of(&radio, &arena.allocator)};
        st = spt_last_session_record_start(&start, f->stop, err);
        if (st == status_ok) {
            spt_log(spt_log_info, "The next radio: %.*s, %zu songs", (int)radio.kind.len, radio.kind.ptr,
                    radio.tracks.len);
            const struct librespot_load_request load = {
                .is_tracks = true, .tracks = uris, .track_count = radio.tracks.len, .start_playing = true};
            st = f->load(f->ctx, &load, err);
        }
        alloc_arena_finish(&arena);
    }
    decl_drop(&spt_track_list_decl, &tracks);
    decl_drop(&spt_saved_radio_decl, &radio);
    buf_drop(&seed_uri);
    return st;
}

STATUS enum status spt_next_radio(const struct spt_next_from *f, str ended_uri, struct error *err) {
    if (f->now(f->ctx) != spt_next_silent) return status_ok;
    struct spt_rec_last_session saved;
    bool found = false; // none is one from no playlist
    if (spt_last_session_read(f->a, &saved, &found, f->stop, err) != status_ok) {
        return status_failed;
    }
    const enum spt_continue_mode mode = spt_last_continue_mode(saved.continue_mode);
    const str source = spt_last_session_source(&saved), label = spt_continue_label(mode);
    spt_log(spt_log_info, "Playback ran out after %.*s: %.*s, from %.*s", (int)ended_uri.len, ended_uri.ptr,
            (int)label.len, label.ptr, source.len > 0 ? (int)source.len : 11,
            source.len > 0 ? source.ptr : "no playlist");
    enum status st = status_ok;
    if (mode != spt_continue_stop) {
        struct spt_track seed = {0};
        const size_t prefix = sizeof "spotify:playlist:" - 1;
        if (mode == spt_continue_playlist_radio && source.len > prefix) {
            st = spt_random_playlist_track(f->a, f->web, f->ctx, str_slice(source, prefix, source.len - prefix), &seed,
                                           err);
        } else {
            st = next_song(f, ended_uri, &seed, err);
        }
        if (st == status_ok) st = next_start(f, &seed, source, err);
        decl_drop(&spt_track_decl, &seed);
    }
    lang_clear(f->a, &spt_rec_last_session_desc, &saved);
    return st;
}

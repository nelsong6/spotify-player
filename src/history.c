// The radio's play history (spotify-player 0.25.8's history.rs, SES-1020's P12), as records on the house's log.
//
// Where it departs from history.rs:
// - history.db's row id is the record's key, twelve digits, numbered on from the last play there is.
// - The sweep that marks plays cut_off looks at the last play alone: one PC holds the session's lease at a time
//   and ends its play before another starts, so only the last can have been left playing.
// - A playing song's progress is written as it pauses and as it ends, not on history.rs's 10 s timer (kb
//   timer-where-event-exists): a song cut off keeps what it had played at its last pause.
#include "history.h"

#include "house.h"
#include "platform/core.h"
#include "utils.h"

#include "history/records.inc"

#include <string.h>

void spt_history_init(struct spt_history *h, struct allocator *a, struct house_host *host, str release) {
    *h = (struct spt_history){.a = a,
                              .host = host,
                              .has_release = release.len > 0,
                              .unix_ms = platform_unix_ms,
                              .now_ms = platform_timer_ms};
    buf_init(&h->release, a);
    buf_put(&h->release, release);
    buf_init(&h->key, a);
    alloc_arena_init(&h->item_arena, a);
    alloc_arena_init(&h->play_arena, a);
}

void spt_history_drop(struct spt_history *h) {
    alloc_arena_finish(&h->play_arena);
    alloc_arena_finish(&h->item_arena);
    buf_drop(&h->key);
    buf_drop(&h->release);
}

STATUS enum status spt_history_declare(struct house_host *host, struct error *err) {
    return spt_rec_records_declare(host, err);
}

static bool history_same_track(const struct librespot_spotify_uri *a, const struct librespot_spotify_uri *b) {
    return a->kind == b->kind && memcmp(a->id, b->id, sizeof a->id) == 0;
}

static void history_failed(const char *what, const struct error *err) {
    spt_log(spt_log_warn, "The play history: %s failed: %s", what, error_text(err).ptr);
}

// --- The last play: its id, and whether it was left playing

struct history_last {
    struct buf key;
    bool found, open;
};

static bool history_last_each(void *ctx, str key, uint64_t version, const struct spt_rec_play *record) {
    (void)version;
    struct history_last *l = ctx;
    l->found = true;
    l->open = !record->has_end_reason;
    buf_put(&l->key, key);
    return false;
}

static bool history_cut_off(void *ctx, struct spt_rec_play *record, bool found) {
    (void)ctx;
    if (!found || record->has_end_reason) {
        return false;
    }
    record->has_end_reason = true;
    record->end_reason = STR("cut_off");
    return true;
}

// Store::start's sweep, and the next id.
static void history_begin(struct spt_history *h) {
    h->begun = true;
    h->next_id = 1;
    struct history_last last = {};
    buf_init(&last.key, h->a);
    const struct spt_rec_records_keys keys = {.descending = true, .limit = 1};
    struct error err;
    if (spt_rec_play_list_keys(h->host, h->a, &keys, history_last_each, &last, &err) != status_ok) {
        history_failed("reading the last play", &err);
    } else if (last.found) {
        uint64_t id = 0;
        str key = buf_str(&last.key);
        for (size_t i = 0; i < key.len && key.ptr[i] >= '0' && key.ptr[i] <= '9'; i++) {
            id = id * 10 + (uint64_t)(key.ptr[i] - '0');
        }
        h->next_id = id + 1;
        if (last.open && spt_rec_play_update(h->host, h->a, key, history_cut_off, nullptr, &err) != status_ok) {
            history_failed("marking the last play cut off", &err);
        }
    }
    buf_drop(&last.key);
}

static uint64_t history_played_ms(const struct spt_history *h) {
    return h->played_ms + (h->playing ? h->now_ms() - h->playing_since : 0);
}

static void history_put(struct spt_history *h, const char *what) {
    bool stale = false;
    struct error err;
    if (spt_rec_play_put(h->host, buf_str(&h->key), &h->play, &h->version, &stale, &err) != status_ok) {
        history_failed(what, &err);
    }
}

// --- The item loaded (TrackChanged), kept until the next

static str history_copy(struct spt_history *h, str s) {
    return alloc_str(&h->item_arena.allocator, s);
}

static void history_load(struct spt_history *h, const struct librespot_audio_item *item) {
    alloc_arena_finish(&h->item_arena);
    h->loaded = true;
    h->loaded_track = (struct librespot_spotify_uri){.kind = item->track_id.kind};
    memcpy(h->loaded_track.id, item->track_id.id, sizeof h->loaded_track.id);
    h->item.name = history_copy(h, item->name);
    h->item.duration_ms = item->duration_ms;
    h->item.is_explicit = item->is_explicit;
    h->item.is_track = item->kind == librespot_audio_item_track;
    h->item.album = history_copy(h, item->album);
    h->item.popularity = item->popularity;
    struct allocator *arena = &h->item_arena.allocator;
    h->item.artist_count = h->item.is_track ? item->artist_count : 0;
    h->item.artist_uris = ALLOC_ZEROED(arena, str, h->item.artist_count + 1);
    h->item.artist_names = ALLOC_ZEROED(arena, str, h->item.artist_count + 1);
    struct buf uri;
    buf_init(&uri, h->a);
    for (size_t i = 0; i < h->item.artist_count; i++) {
        struct librespot_spotify_uri artist = {.kind = librespot_uri_artist};
        memcpy(artist.id, item->artists[i].id, sizeof artist.id);
        buf_clear(&uri);
        librespot_spotify_uri_write(&artist, &uri);
        h->item.artist_uris[i] = history_copy(h, buf_str(&uri));
        h->item.artist_names[i] = history_copy(h, item->artists[i].name);
    }
    buf_drop(&uri);
    h->item.album_artist_count = h->item.is_track ? item->album_artist_count : 0;
    h->item.album_artists = ALLOC_ZEROED(arena, str, h->item.album_artist_count + 1);
    for (size_t i = 0; i < h->item.album_artist_count; i++) {
        h->item.album_artists[i] = history_copy(h, item->album_artists[i]);
    }
}

// --- A play

static str history_keep(struct spt_history *h, str s) {
    return alloc_str(&h->play_arena.allocator, s);
}

// Store::start with Recorder::describe's record.
static void history_start(struct spt_history *h, const struct librespot_player_event *e,
                          const struct spt_history_describe *d) {
    if (!h->begun) {
        history_begin(h);
    }
    alloc_arena_finish(&h->play_arena);
    struct allocator *arena = &h->play_arena.allocator;
    struct buf uri;
    buf_init(&uri, h->a);
    librespot_spotify_uri_write(&e->track_id, &uri);
    struct spt_rec_play *p = &h->play;
    *p = (struct spt_rec_play){
        .started_at_ms = h->unix_ms(),
        .start_position_ms = e->position_ms,
        .track_uri = history_keep(h, buf_str(&uri)),
        .following = d->following,
    };
    buf_drop(&uri);
    if (d->context_uri.len > 0) {
        p->has_context_uri = true;
        p->context_uri = history_keep(h, d->context_uri);
    }
    p->heard_by.items = ALLOC_ZEROED(arena, str, d->heard_count + 1);
    p->heard_by.len = d->heard_count;
    for (size_t i = 0; i < d->heard_count; i++) {
        p->heard_by.items[i] = history_keep(h, d->heard_by[i]);
    }
    if (d->has_continue_mode) {
        p->has_continue_mode = true;
        p->continue_mode = history_keep(h, d->continue_mode);
    }
    if (d->has_radio) {
        p->has_radio_uri = p->has_radio_kind = true;
        p->radio_uri = history_keep(h, d->radio_uri);
        p->radio_kind = history_keep(h, d->radio_kind);
        p->has_radio_position = d->has_radio_position;
        p->radio_position = d->radio_position;
    }
    if (h->has_release) {
        p->has_release = true;
        p->release = buf_str(&h->release);
    }
    if (h->loaded && history_same_track(&h->loaded_track, &e->track_id)) {
        p->has_name = p->has_duration_ms = p->has_explicit = true;
        p->name = history_keep(h, h->item.name);
        p->duration_ms = h->item.duration_ms;
        p->explicit = h->item.is_explicit;
        if (h->item.is_track) {
            p->artists.items = ALLOC_ZEROED(arena, struct spt_rec_artist, h->item.artist_count + 1);
            p->artists.len = h->item.artist_count;
            for (size_t i = 0; i < h->item.artist_count; i++) {
                p->artists.items[i] = (struct spt_rec_artist){.uri = history_keep(h, h->item.artist_uris[i]),
                                                              .name = history_keep(h, h->item.artist_names[i])};
            }
            p->has_album = p->has_popularity = true;
            p->album = history_keep(h, h->item.album);
            p->popularity = h->item.popularity;
            p->album_artists.items = ALLOC_ZEROED(arena, str, h->item.album_artist_count + 1);
            p->album_artists.len = h->item.album_artist_count;
            for (size_t i = 0; i < h->item.album_artist_count; i++) {
                p->album_artists.items[i] = history_keep(h, h->item.album_artists[i]);
            }
        }
    }
    buf_clear(&h->key);
    buf_format(&h->key, "%012llu", (unsigned long long)h->next_id);
    h->next_id++;
    h->version = 0;
    h->current = true;
    h->track = (struct librespot_spotify_uri){.kind = e->track_id.kind};
    memcpy(h->track.id, e->track_id.id, sizeof h->track.id);
    h->played_ms = 0;
    h->playing = false;
    history_put(h, "putting a play as it starts");
}

// Store::end.
static void history_end(struct spt_history *h, str reason) {
    if (!h->current) {
        return;
    }
    h->current = false;
    h->play.played_ms = (int64_t)history_played_ms(h);
    h->playing = false;
    h->play.has_ended_at_ms = true;
    h->play.ended_at_ms = h->unix_ms();
    h->play.has_end_reason = true;
    h->play.end_reason = reason;
    history_put(h, "ending a play");
}

void spt_history_stop(struct spt_history *h) {
    history_end(h, STR("stopped"));
}

void spt_history_handle(struct spt_history *h, const struct librespot_player_event *e,
                        const struct spt_history_describe *describe) {
    switch (e->kind) {
    case librespot_player_track_changed:
        if (e->audio_item != nullptr) {
            history_load(h, e->audio_item);
        }
        break;
    case librespot_player_playing:
        if (h->current && !history_same_track(&h->track, &e->track_id)) {
            history_end(h, STR("skipped"));
        }
        if (!h->current) {
            history_start(h, e, describe);
        }
        if (h->current && !h->playing) {
            h->playing = true;
            h->playing_since = h->now_ms();
        }
        break;
    case librespot_player_paused:
        if (h->current) {
            h->played_ms = history_played_ms(h);
            h->playing = false;
            h->play.played_ms = (int64_t)h->played_ms;
            history_put(h, "keeping a play's progress");
        }
        break;
    case librespot_player_end_of_track:
        history_end(h, STR("finished"));
        break;
    case librespot_player_stopped:
    case librespot_player_session_disconnected:
        history_end(h, STR("stopped"));
        break;
    case librespot_player_play_request_id_changed:
    case librespot_player_loading:
    case librespot_player_preloading:
    case librespot_player_time_to_preload_next_track:
    case librespot_player_unavailable:
    case librespot_player_volume_changed:
    case librespot_player_position_correction:
    case librespot_player_seeked:
    case librespot_player_session_connected:
    case librespot_player_session_client_changed:
    case librespot_player_shuffle_changed:
    case librespot_player_repeat_changed:
    case librespot_player_auto_play_changed:
    case librespot_player_filter_explicit_content_changed:
        break;
    }
}

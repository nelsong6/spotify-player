// What the PCs are shown of the session's playback (screen/session.rs). See session_shown.h.
#include "session_shown.h"

#include "decl.h"

void spt_shown_init(struct spt_shown *s, struct allocator *a) {
    *s = (struct spt_shown){0};
    buf_init(&s->track_uri, a);
}

void spt_shown_drop(struct spt_shown *s) {
    buf_drop(&s->track_uri);
    *s = (struct spt_shown){0};
}

bool spt_shown_told(struct spt_shown *s, const struct librespot_player_event *e, int64_t now) {
    switch (e->kind) {
    case librespot_player_playing:
    case librespot_player_paused:
        buf_clear(&s->track_uri);
        librespot_spotify_uri_write(&e->track_id, &s->track_uri);
        s->is_playing = e->kind == librespot_player_playing;
        break;
    case librespot_player_position_correction:
    case librespot_player_seeked: break;
    case librespot_player_unavailable:
        if (!e->track) return false; // the song after the one playing
        [[fallthrough]];
    case librespot_player_stopped:
        buf_clear(&s->track_uri);
        s->is_playing = false;
        break;
    case librespot_player_shuffle_changed: s->shuffle = e->value; return true;
    case librespot_player_repeat_changed:
        s->repeat_context = e->context;
        s->repeat_track = e->track;
        return true;
    case librespot_player_volume_changed: return true;
    case librespot_player_play_request_id_changed:
    case librespot_player_loading:
    case librespot_player_preloading:
    case librespot_player_time_to_preload_next_track:
    case librespot_player_end_of_track:
    case librespot_player_track_changed:
    case librespot_player_session_connected:
    case librespot_player_session_disconnected:
    case librespot_player_session_client_changed:
    case librespot_player_auto_play_changed:
    case librespot_player_filter_explicit_content_changed: return false;
    }
    s->position_ms = e->position_ms;
    s->at_ms = now;
    return true;
}

uint32_t spt_shown_volume_percent(uint16_t volume) {
    return ((uint32_t)volume * 100U + LIBRESPOT_MAX_VOLUME / 2U) / LIBRESPOT_MAX_VOLUME;
}

// A Spotify URI's kind and id: "spotify:track:<id>".
static bool shown_uri(str uri, str *kind, str *id) {
    const str spotify = STR("spotify:");
    if (!str_starts_with(uri, spotify)) return false;
    str rest = str_slice(uri, spotify.len, uri.len - spotify.len);
    size_t colon = str_find(rest, STR(":"));
    if (colon == 0 || colon + 1 >= rest.len) return false;
    *kind = str_slice(rest, 0, colon);
    *id = str_slice(rest, colon + 1, rest.len - colon - 1);
    return true;
}

bool spt_shown_endpoint(str uri, struct buf *out) {
    str kind, id;
    if (!shown_uri(uri, &kind, &id)) return false;
    if (str_eq(kind, STR("track"))) {
        buf_put(out, STR("tracks/"));
    } else if (str_eq(kind, STR("episode"))) {
        buf_put(out, STR("episodes/"));
    } else {
        return false;
    }
    buf_put(out, id);
    return true;
}

static void shown_key_string(struct decl_json_writer *w, const char *key, str value) {
    decl_json_key(w, str_from(key));
    decl_json_string(w, value);
}

static void shown_key_bool(struct decl_json_writer *w, const char *key, bool value) {
    decl_json_key(w, str_from(key));
    decl_json_bool(w, value);
}

static void shown_empty(struct decl_json_writer *w, const char *key) {
    decl_json_key(w, str_from(key));
    decl_json_object_begin(w);
    decl_json_object_end(w);
}

void spt_shown_playback_write(const struct spt_shown_playback *p, int64_t now, struct buf *out) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("device"));
    decl_json_object_begin(&w);
    if (p->device_id.len > 0) {
        shown_key_string(&w, "id", p->device_id);
    } else {
        decl_json_key(&w, STR("id"));
        decl_json_null(&w);
    }
    shown_key_bool(&w, "is_active", p->is_playing);
    shown_key_bool(&w, "is_private_session", false);
    shown_key_bool(&w, "is_restricted", false);
    shown_key_string(&w, "name", p->device_name);
    shown_key_string(&w, "type", STR("Speaker"));
    if (p->has_volume) {
        decl_json_key(&w, STR("volume_percent"));
        decl_json_i64(&w, p->volume_percent);
    } else {
        decl_json_key(&w, STR("volume_percent"));
        decl_json_null(&w);
    }
    decl_json_object_end(&w);
    const str repeat = p->repeat_track ? STR("track") : p->repeat_context ? STR("context") : STR("off");
    shown_key_string(&w, "repeat_state", repeat);
    shown_key_bool(&w, "shuffle_state", p->shuffle);
    str kind, id;
    if (shown_uri(p->context_uri, &kind, &id)) {
        decl_json_key(&w, STR("context"));
        decl_json_object_begin(&w);
        shown_key_string(&w, "uri", p->context_uri);
        shown_key_string(&w, "href", STR(""));
        shown_empty(&w, "external_urls");
        shown_key_string(&w, "type", kind);
        decl_json_object_end(&w);
    } else {
        decl_json_key(&w, STR("context"));
        decl_json_null(&w);
    }
    decl_json_key(&w, STR("timestamp"));
    decl_json_i64(&w, now);
    decl_json_key(&w, STR("progress_ms"));
    decl_json_i64(&w, p->progress_ms);
    shown_key_bool(&w, "is_playing", p->is_playing);
    decl_json_key(&w, STR("item"));
    decl_json_raw(&w, p->item_json);
    shown_key_string(&w, "currently_playing_type", STR("track"));
    shown_empty(&w, "actions");
    decl_json_object_end(&w);
}

// v written, but for each available_markets in it.
static void shown_no_markets(struct decl_json_writer *w, struct decl_json v) {
    const enum decl_json_kind kind = decl_json_kind_of(v);
    if (kind != decl_json_kind_object && kind != decl_json_kind_array) {
        decl_json_put(w, v);
        return;
    }
    const bool object = kind == decl_json_kind_object;
    object ? decl_json_object_begin(w) : decl_json_array_begin(w);
    struct decl_json_items it = decl_json_items(v);
    str key;
    struct decl_json item;
    while (decl_json_next(&it, &key, &item)) {
        if (object && str_eq(key, STR("available_markets"))) continue;
        if (object) decl_json_key(w, key);
        shown_no_markets(w, item);
    }
    object ? decl_json_object_end(w) : decl_json_array_end(w);
}

STATUS enum status spt_shown_compact(str json, struct buf *out, struct allocator *a, struct error *err) {
    struct decl_json_doc doc;
    if (decl_json_parse(json, &doc, a, err) != status_ok) return status_failed;
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    shown_no_markets(&w, decl_json_root(&doc));
    decl_json_doc_drop(&doc);
    return status_ok;
}

// The playback (state/player.rs).
#include "player.h"

#include "utils.h"
#include "yyjson.h"

DECL_DESCRIBE_CHOICE(spt_repeat_state, SPT_REPEAT_STATES);

static str val_str(yyjson_val *v) {
    return yyjson_is_str(v) ? (str){yyjson_get_str(v), yyjson_get_len(v)} : (str){0};
}

static void put_text(struct buf *b, struct allocator *a, str s) {
    buf_init(b, a);
    buf_put(b, s);
}

void spt_playable_from_json(yyjson_val *item, struct spt_playable *out, struct allocator *a) {
    *out = (struct spt_playable){.kind = spt_playable_unknown};
    buf_init(&out->name, a);
    buf_init(&out->uri, a);
    buf_init(&out->publisher, a);
    buf_put(&out->name, val_str(yyjson_obj_get(item, "name")));
    yyjson_val *number = yyjson_obj_get(item, "track_number");
    if (yyjson_is_uint(number) && yyjson_get_uint(number) <= UINT32_MAX) {
        out->track_number = (uint32_t)yyjson_get_uint(number);
    }
    out->episode_explicit = yyjson_get_bool(yyjson_obj_get(item, "explicit"));
    buf_put(&out->publisher, val_str(yyjson_obj_get(yyjson_obj_get(item, "show"), "publisher")));
    str type = val_str(yyjson_obj_get(item, "type"));
    if (str_eq(type, STR("track")) && spt_track_from_api(item, 0, &out->track, a)) {
        out->kind = spt_playable_track;
        spt_id_uri(&out->uri, spt_id_track, buf_str(&out->track.id.id));
    } else if (str_eq(type, STR("episode")) && spt_episode_from_api(item, &out->episode, a)) {
        out->kind = spt_playable_episode;
        spt_id_uri(&out->uri, spt_id_episode, buf_str(&out->episode.id.id));
    }
}

void spt_playable_drop(struct spt_playable *p) {
    if (p->kind == spt_playable_track) decl_drop(&spt_track_decl, &p->track);
    if (p->kind == spt_playable_episode) decl_drop(&spt_episode_decl, &p->episode);
    buf_drop(&p->name);
    buf_drop(&p->uri);
    buf_drop(&p->publisher);
    *p = (struct spt_playable){0};
}

static bool repeat_from(str s, enum spt_repeat_state *out) {
    for (size_t i = 0; i < spt_repeat_state_decl.word_count; i++) {
        if (str_eq(spt_repeat_state_decl.words[i], s)) {
            *out = (enum spt_repeat_state)i;
            return true;
        }
    }
    return false;
}

STATUS enum status spt_playback_read(str json, struct spt_playback *out, struct allocator *a, struct error *err) {
    *out = (struct spt_playback){0};
    yyjson_doc *doc = yyjson_read(json.ptr, json.len, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *device = yyjson_obj_get(root, "device");
    if (!yyjson_is_obj(root) || !yyjson_is_obj(device) || !yyjson_is_bool(yyjson_obj_get(root, "is_playing")) ||
        !repeat_from(val_str(yyjson_obj_get(root, "repeat_state")), &out->repeat_state)) {
        error_set(err, "not a playback: %s", doc == nullptr ? "it isn't JSON" : "it lacks its device or state");
        yyjson_doc_free(doc);
        return status_failed;
    }
    put_text(&out->json, a, json);
    yyjson_val *id = yyjson_obj_get(device, "id");
    out->device.has_id = yyjson_is_str(id);
    put_text(&out->device.id, a, val_str(id));
    put_text(&out->device.name, a, val_str(yyjson_obj_get(device, "name")));
    yyjson_val *volume = yyjson_obj_get(device, "volume_percent");
    out->device.has_volume = yyjson_is_uint(volume);
    out->device.volume_percent = out->device.has_volume ? (uint32_t)yyjson_get_uint(volume) : 0;
    out->device.is_active = yyjson_get_bool(yyjson_obj_get(device, "is_active"));
    out->shuffle_state = yyjson_get_bool(yyjson_obj_get(root, "shuffle_state"));
    yyjson_val *context = yyjson_obj_get(root, "context");
    out->has_context = yyjson_is_obj(context);
    put_text(&out->context_uri, a, val_str(yyjson_obj_get(context, "uri")));
    put_text(&out->context_type, a, val_str(yyjson_obj_get(context, "type")));
    out->timestamp_ms = yyjson_get_sint(yyjson_obj_get(root, "timestamp"));
    yyjson_val *progress = yyjson_obj_get(root, "progress_ms");
    out->has_progress = yyjson_is_int(progress);
    out->progress_ms = out->has_progress ? yyjson_get_sint(progress) : 0;
    out->is_playing = yyjson_get_bool(yyjson_obj_get(root, "is_playing"));
    yyjson_val *item = yyjson_obj_get(root, "item");
    out->has_item = yyjson_is_obj(item);
    if (out->has_item) spt_playable_from_json(item, &out->item, a);
    yyjson_doc_free(doc);
    return status_ok;
}

void spt_playback_drop(struct spt_playback *p) {
    buf_drop(&p->json);
    buf_drop(&p->device.id);
    buf_drop(&p->device.name);
    buf_drop(&p->context_uri);
    buf_drop(&p->context_type);
    if (p->has_item) spt_playable_drop(&p->item);
    *p = (struct spt_playback){0};
}

STATUS enum status spt_queue_read(str json, struct spt_queue *out, struct allocator *a, struct error *err) {
    *out = (struct spt_queue){.a = a};
    yyjson_doc *doc = yyjson_read(json.ptr, json.len, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *queue = yyjson_obj_get(root, "queue");
    if (!yyjson_is_arr(queue)) {
        error_set(err, "not a queue: %s", doc == nullptr ? "it isn't JSON" : "it has no list");
        yyjson_doc_free(doc);
        return status_failed;
    }
    yyjson_val *current = yyjson_obj_get(root, "currently_playing");
    out->has_current = yyjson_is_obj(current);
    if (out->has_current) spt_playable_from_json(current, &out->current, a);
    out->len = yyjson_arr_size(queue);
    out->items = out->len > 0 ? ALLOC_ZEROED(a, struct spt_playable, out->len) : nullptr;
    size_t i = 0, max = 0;
    yyjson_val *item = nullptr;
    yyjson_arr_foreach(queue, i, max, item) {
        spt_playable_from_json(item, &out->items[i], a);
    }
    yyjson_doc_free(doc);
    return status_ok;
}

void spt_queue_drop(struct spt_queue *q) {
    if (q->has_current) spt_playable_drop(&q->current);
    for (size_t i = 0; i < q->len; i++) spt_playable_drop(&q->items[i]);
    if (q->items != nullptr) ALLOC_DROP(q->a, q->items, q->len);
    *q = (struct spt_queue){0};
}

void spt_playback_metadata_of(const struct spt_playback *p, struct spt_playback_metadata *out, struct allocator *a) {
    *out = (struct spt_playback_metadata){
        .has_device_id = p->device.has_id,
        .has_volume = p->device.has_volume,
        .volume = p->device.volume_percent,
        .is_playing = p->is_playing,
        .repeat_state = p->repeat_state,
        .shuffle_state = p->shuffle_state,
    };
    put_text(&out->device_name, a, buf_str(&p->device.name));
    put_text(&out->device_id, a, buf_str(&p->device.id));
}

void spt_playback_metadata_drop(struct spt_playback_metadata *m) {
    buf_drop(&m->device_name);
    buf_drop(&m->device_id);
    *m = (struct spt_playback_metadata){0};
}

void spt_player_state_init(struct spt_player_state *p, struct allocator *a) {
    *p = (struct spt_player_state){.a = a};
}

void spt_player_state_drop(struct spt_player_state *p) {
    if (p->has_playback) spt_playback_drop(&p->playback);
    if (p->has_buffered) spt_playback_metadata_drop(&p->buffered);
    if (p->has_queue) spt_queue_drop(&p->queue);
    if (p->has_tracks_id) decl_drop(&spt_tracks_id_decl, &p->tracks_id);
    *p = (struct spt_player_state){0};
}

// The id of the song or episode a playback is at; empty: none.
static str player_item(const struct spt_playback *p) {
    if (!p->has_item || p->item.kind == spt_playable_unknown) return STR("");
    return buf_str(p->item.kind == spt_playable_track ? &p->item.track.id.id : &p->item.episode.id.id);
}

void spt_player_set_playback(struct spt_player_state *p, bool has, struct spt_playback *playback, uint64_t now_ms) {
    // a seek in the next song doesn't count from the last one's place
    if (has && p->has_playback && !str_eq(player_item(&p->playback), player_item(playback))) {
        p->seek = (struct spt_player_wish){0};
    }
    if (p->has_playback) spt_playback_drop(&p->playback);
    p->has_playback = has;
    p->playback_fetched = true;
    p->playback_updated_ms = now_ms;
    if (has) {
        p->playback = *playback;
        *playback = (struct spt_playback){0};
    }
}

void spt_player_set_queue(struct spt_player_state *p, bool has, struct spt_queue *queue) {
    if (p->has_queue) spt_queue_drop(&p->queue);
    p->has_queue = has;
    if (has) {
        p->queue = *queue;
        *queue = (struct spt_queue){0};
    }
}

bool spt_player_is_playing(const struct spt_player_state *p) {
    if (!p->has_playback) return false;
    return p->has_buffered ? p->buffered.is_playing : p->playback.is_playing;
}

bool spt_player_progress_ms(const struct spt_player_state *p, uint64_t now_ms, int64_t *ms) {
    if (!p->has_playback) return false;
    // the Rust unwraps the progress: a playback without one has none to show
    if (!p->playback.has_progress) return false;
    *ms = p->playback.progress_ms;
    if (p->playback.is_playing && now_ms >= p->playback_updated_ms) *ms += (int64_t)(now_ms - p->playback_updated_ms);
    return true;
}

int64_t spt_player_wish_take(struct spt_player_wish *w, int64_t asked) {
    if (!w->waiting) return asked;
    w->waiting = false;
    return w->value;
}

void spt_player_wish_over(struct spt_player_wish *w, uint64_t now_ms) {
    if (!w->waiting) w->over_ms = now_ms;
}

bool spt_player_wish_holds(const struct spt_player_wish *w, uint64_t now_ms) {
    return w->some && (w->over_ms == 0 || now_ms < w->over_ms + SPT_WISH_KEPT_MS);
}

void spt_player_sought(struct spt_player_state *p, int64_t position_ms, uint64_t now_ms) {
    if (!p->has_playback || !p->playback.has_progress) return;
    p->playback.progress_ms = position_ms;
    p->playback_updated_ms = now_ms;
}

const struct spt_playable *spt_player_currently_playing(const struct spt_player_state *p) {
    return p->has_playback && p->playback.has_item ? &p->playback.item : nullptr;
}

bool spt_player_metadata(const struct spt_player_state *p, struct spt_playback_metadata *out, struct allocator *a) {
    if (!p->has_playback) return false;
    if (!p->has_buffered) {
        spt_playback_metadata_of(&p->playback, out, a);
        return true;
    }
    const struct spt_playback_metadata *b = &p->buffered;
    *out = *b;
    put_text(&out->device_name, a, buf_str(&b->device_name));
    put_text(&out->device_id, a, buf_str(&b->device_id));
    return true;
}

bool spt_player_playing_context(const struct spt_player_state *p, struct spt_context_id *out, struct allocator *a) {
    *out = (struct spt_context_id){0};
    if (!p->has_playback) return false;
    if (!p->playback.has_context) {
        if (!p->has_tracks_id) return false;
        spt_context_id_set_tracks(out, buf_str(&p->tracks_id.uri), buf_str(&p->tracks_id.kind), a);
        return true;
    }
    struct buf uri;
    buf_init(&uri, alloc_heap());
    spt_parse_uri(&uri, buf_str(&p->playback.context_uri));
    str type = buf_str(&p->playback.context_type);
    static const struct {
        const char *type;
        enum spt_id_type id;
        enum spt_context_kind kind;
    } kinds[] = {
        {"playlist", spt_id_playlist, spt_context_playlist},
        {"album", spt_id_album, spt_context_album},
        {"artist", spt_id_artist, spt_context_artist},
        {"show", spt_id_show, spt_context_show},
    };
    bool found = false;
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0] && !found; i++) {
        if (!str_eq(type, str_from(kinds[i].type))) continue;
        // from_uri: only a URI of the type
        str id = {0};
        if (str_starts_with(buf_str(&uri), STR("spotify:")) && spt_id_parse(kinds[i].id, buf_str(&uri), &id)) {
            spt_context_id_set(out, kinds[i].kind, id, a);
            found = true;
        }
        break;
    }
    buf_drop(&uri);
    return found;
}

bool spt_playback_cover_url(const struct spt_playback *p, struct buf *url) {
    yyjson_doc *doc = yyjson_read(p->json.ptr, p->json.len, 0);
    yyjson_val *item = yyjson_obj_get(yyjson_doc_get_root(doc), "item");
    yyjson_val *owner = yyjson_obj_get(item, p->item.kind == spt_playable_episode ? "show" : "album");
    yyjson_val *image_url = yyjson_obj_get(yyjson_arr_get(yyjson_obj_get(owner, "images"), 0), "url");
    bool found = p->has_item && p->item.kind != spt_playable_unknown && yyjson_is_str(image_url);
    if (found) buf_put(url, (str){yyjson_get_str(image_url), yyjson_get_len(image_url)});
    yyjson_doc_free(doc);
    return found;
}

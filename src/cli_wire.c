// The CLI's wire (cli/mod.rs's Request and Response, as serde_json writes them): what a subcommand
// sends the open spt's socket and what comes back. A Rust spt and a C one answer each other.
#include "cli.h"

#include "model.h"
#include "yyjson.h"

static const char *const cliw_keys[] = {
    "Playback",        "Devices",       "UserPlaylists", "UserLikedTracks", "UserSavedAlbums",
    "UserFollowedArtists", "UserTopTracks", "Queue",     "App",
};
static const char *const cliw_item_types[] = {"Playlist", "Album", "Artist", "Track"};
static const char *const cliw_playback_words[] = {
    "StartContext", "StartTrack", "StartLikedTracks", "StartRadio", "PlayPause", "Play", "Pause",
    "Next",         "Previous",   "Shuffle",          "Repeat",     "Volume",    "Seek",
};
static const char *const cliw_playlist_words[] = {"New", "Delete", "List", "Import", "Fork", "Sync", "Edit"};

void spt_cli_request_init(struct spt_cli_request *r, struct allocator *a) {
    *r = (struct spt_cli_request){0};
    buf_init(&r->target.text, a);
    buf_init(&r->text, a);
    buf_init(&r->desc, a);
    buf_init(&r->id, a);
    buf_init(&r->to, a);
    buf_init(&r->track, a);
    buf_init(&r->album, a);
}

void spt_cli_request_drop(struct spt_cli_request *r) {
    buf_drop(&r->target.text);
    buf_drop(&r->text);
    buf_drop(&r->desc);
    buf_drop(&r->id);
    buf_drop(&r->to);
    buf_drop(&r->track);
    buf_drop(&r->album);
    *r = (struct spt_cli_request){0};
}

// --- Written -----------------------------------------------------------------------------------------

static void cliw_target(struct decl_json_writer *w, const struct spt_cli_target *t) {
    decl_json_object_begin(w);
    decl_json_key(w, t->is_name ? STR("Name") : STR("Id"));
    decl_json_string(w, buf_str(&t->text));
    decl_json_object_end(w);
}

static void cliw_opt_string(struct decl_json_writer *w, bool has, const struct buf *s) {
    if (has) decl_json_string(w, buf_str(s));
    else decl_json_null(w);
}

static void cliw_playback(struct decl_json_writer *w, const struct spt_cli_request *r) {
    str word = str_from(cliw_playback_words[r->playback]);
    switch (r->playback) {
    case spt_cli_play_pause:
    case spt_cli_play:
    case spt_cli_pause:
    case spt_cli_next:
    case spt_cli_previous:
    case spt_cli_shuffle:
    case spt_cli_repeat: decl_json_string(w, word); return;
    case spt_cli_start_context:
    case spt_cli_start_track:
    case spt_cli_start_liked_tracks:
    case spt_cli_start_radio:
    case spt_cli_volume:
    case spt_cli_seek: break;
    }
    decl_json_object_begin(w);
    decl_json_key(w, word);
    switch (r->playback) {
    case spt_cli_start_context:
        decl_json_object_begin(w);
        decl_json_key(w, STR("context_type"));
        decl_json_string(w, str_from(cliw_item_types[r->item_type]));
        decl_json_key(w, STR("id_or_name"));
        cliw_target(w, &r->target);
        decl_json_key(w, STR("shuffle"));
        decl_json_bool(w, r->flag);
        decl_json_object_end(w);
        break;
    case spt_cli_start_track: cliw_target(w, &r->target); break;
    case spt_cli_start_liked_tracks:
        decl_json_object_begin(w);
        decl_json_key(w, STR("limit"));
        decl_json_i64(w, r->number);
        decl_json_key(w, STR("random"));
        decl_json_bool(w, r->flag);
        decl_json_object_end(w);
        break;
    case spt_cli_start_radio:
        decl_json_array_begin(w);
        decl_json_string(w, str_from(cliw_item_types[r->item_type]));
        cliw_target(w, &r->target);
        decl_json_bool(w, r->flag);
        decl_json_array_end(w);
        break;
    case spt_cli_volume:
        decl_json_object_begin(w);
        decl_json_key(w, STR("percent"));
        decl_json_i64(w, r->number);
        decl_json_key(w, STR("is_offset"));
        decl_json_bool(w, r->flag);
        decl_json_object_end(w);
        break;
    case spt_cli_seek: decl_json_i64(w, r->number); break;
    case spt_cli_play_pause:
    case spt_cli_play:
    case spt_cli_pause:
    case spt_cli_next:
    case spt_cli_previous:
    case spt_cli_shuffle:
    case spt_cli_repeat: break;
    }
    decl_json_object_end(w);
}

static void cliw_playlist(struct decl_json_writer *w, const struct spt_cli_request *r) {
    str word = str_from(cliw_playlist_words[r->playlist]);
    if (r->playlist == spt_cli_playlist_list) {
        decl_json_string(w, word);
        return;
    }
    decl_json_object_begin(w);
    decl_json_key(w, word);
    decl_json_object_begin(w);
    switch (r->playlist) {
    case spt_cli_playlist_new:
        decl_json_key(w, STR("name"));
        decl_json_string(w, buf_str(&r->text));
        decl_json_key(w, STR("public"));
        decl_json_bool(w, r->flag);
        decl_json_key(w, STR("collab"));
        decl_json_bool(w, r->collab);
        decl_json_key(w, STR("description"));
        decl_json_string(w, buf_str(&r->desc));
        break;
    case spt_cli_playlist_delete:
    case spt_cli_playlist_fork:
        decl_json_key(w, STR("id"));
        decl_json_string(w, buf_str(&r->id));
        break;
    case spt_cli_playlist_import:
        decl_json_key(w, STR("from"));
        decl_json_string(w, buf_str(&r->id));
        decl_json_key(w, STR("to"));
        decl_json_string(w, buf_str(&r->to));
        decl_json_key(w, STR("delete"));
        decl_json_bool(w, r->flag);
        break;
    case spt_cli_playlist_sync:
        decl_json_key(w, STR("id"));
        cliw_opt_string(w, r->has_id, &r->id);
        decl_json_key(w, STR("delete"));
        decl_json_bool(w, r->flag);
        break;
    case spt_cli_playlist_edit:
        decl_json_key(w, STR("action"));
        decl_json_string(w, r->is_delete ? STR("Delete") : STR("Add"));
        decl_json_key(w, STR("playlist_id"));
        decl_json_string(w, buf_str(&r->id));
        decl_json_key(w, STR("track_id"));
        cliw_opt_string(w, r->has_track, &r->track);
        decl_json_key(w, STR("album_id"));
        cliw_opt_string(w, r->has_album, &r->album);
        break;
    case spt_cli_playlist_list: break;
    }
    decl_json_object_end(w);
    decl_json_object_end(w);
}

void spt_cli_request_write(const struct spt_cli_request *r, struct buf *out) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    if (r->kind == spt_cli_quit) {
        decl_json_string(&w, STR("Quit"));
        return;
    }
    decl_json_object_begin(&w);
    switch (r->kind) {
    case spt_cli_get_key:
        decl_json_key(&w, STR("Get"));
        decl_json_object_begin(&w);
        decl_json_key(&w, STR("Key"));
        decl_json_string(&w, str_from(cliw_keys[r->key]));
        decl_json_object_end(&w);
        break;
    case spt_cli_get_item:
        decl_json_key(&w, STR("Get"));
        decl_json_object_begin(&w);
        decl_json_key(&w, STR("Item"));
        decl_json_array_begin(&w);
        decl_json_string(&w, str_from(cliw_item_types[r->item_type]));
        cliw_target(&w, &r->target);
        decl_json_array_end(&w);
        decl_json_object_end(&w);
        break;
    case spt_cli_playback:
        decl_json_key(&w, STR("Playback"));
        cliw_playback(&w, r);
        break;
    case spt_cli_like:
        decl_json_key(&w, STR("Like"));
        decl_json_object_begin(&w);
        decl_json_key(&w, STR("unlike"));
        decl_json_bool(&w, r->flag);
        decl_json_object_end(&w);
        break;
    case spt_cli_playlist:
        decl_json_key(&w, STR("Playlist"));
        cliw_playlist(&w, r);
        break;
    case spt_cli_search:
        decl_json_key(&w, STR("Search"));
        decl_json_object_begin(&w);
        decl_json_key(&w, STR("query"));
        decl_json_string(&w, buf_str(&r->text));
        decl_json_object_end(&w);
        break;
    case spt_cli_lyrics:
        decl_json_key(&w, STR("Lyrics"));
        decl_json_object_begin(&w);
        decl_json_key(&w, STR("id_or_name"));
        if (r->has_target) cliw_target(&w, &r->target);
        else decl_json_null(&w);
        decl_json_object_end(&w);
        break;
    case spt_cli_quit: break;
    }
    decl_json_object_end(&w);
}

void spt_cli_response_write(bool ok, str data, struct buf *out) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, ok ? STR("Ok") : STR("Err"));
    decl_json_array_begin(&w);
    for (size_t i = 0; i < data.len; i++) decl_json_u64(&w, (uint8_t)data.ptr[i]);
    decl_json_array_end(&w);
    decl_json_object_end(&w);
}

// --- Read --------------------------------------------------------------------------------------------

static bool cliw_word(yyjson_val *v, const char *const *words, size_t count, size_t *index) {
    if (!yyjson_is_str(v)) return false;
    str s = {yyjson_get_str(v), yyjson_get_len(v)};
    for (size_t i = 0; i < count; i++) {
        if (str_eq(s, str_from(words[i]))) {
            *index = i;
            return true;
        }
    }
    return false;
}

// An externally tagged variant: {"Word": value}, its one key and value.
static bool cliw_variant(yyjson_val *v, str *word, yyjson_val **value) {
    if (!yyjson_is_obj(v) || yyjson_obj_size(v) != 1) return false;
    yyjson_obj_iter it = yyjson_obj_iter_with(v);
    yyjson_val *key = yyjson_obj_iter_next(&it);
    *word = (str){yyjson_get_str(key), yyjson_get_len(key)};
    *value = yyjson_obj_iter_get_val(key);
    return true;
}

static bool cliw_string(yyjson_val *v, struct buf *out) {
    if (!yyjson_is_str(v)) return false;
    buf_put(out, (str){yyjson_get_str(v), yyjson_get_len(v)});
    return true;
}

// An id field: rspotify reads an id or a URI of its type, and keeps the id.
static bool cliw_id(yyjson_val *v, enum spt_id_type type, struct buf *out) {
    if (!yyjson_is_str(v)) return false;
    str id;
    if (!spt_id_parse(type, (str){yyjson_get_str(v), yyjson_get_len(v)}, &id)) return false;
    buf_put(out, id);
    return true;
}

static bool cliw_bool(yyjson_val *v, bool *out) {
    if (!yyjson_is_bool(v)) return false;
    *out = yyjson_get_bool(v);
    return true;
}

static bool cliw_target_read(yyjson_val *v, struct spt_cli_target *t) {
    str word;
    yyjson_val *value;
    if (!cliw_variant(v, &word, &value)) return false;
    if (str_eq(word, STR("Id"))) t->is_name = false;
    else if (str_eq(word, STR("Name"))) t->is_name = true;
    else return false;
    return cliw_string(value, &t->text);
}

static bool cliw_item_type(yyjson_val *v, size_t count, enum spt_cli_item_type *out) {
    size_t i;
    if (!cliw_word(v, cliw_item_types, count, &i)) return false;
    *out = (enum spt_cli_item_type)i;
    return true;
}

static bool cliw_get(yyjson_val *v, struct spt_cli_request *r) {
    str word;
    yyjson_val *value;
    if (!cliw_variant(v, &word, &value)) return false;
    if (str_eq(word, STR("Key"))) {
        size_t i;
        if (!cliw_word(value, cliw_keys, sizeof cliw_keys / sizeof cliw_keys[0], &i)) return false;
        r->kind = spt_cli_get_key;
        r->key = (enum spt_cli_key)i;
        return true;
    }
    if (!str_eq(word, STR("Item")) || !yyjson_is_arr(value) || yyjson_arr_size(value) != 2) return false;
    r->kind = spt_cli_get_item;
    r->has_target = true;
    return cliw_item_type(yyjson_arr_get(value, 0), 4, &r->item_type) &&
           cliw_target_read(yyjson_arr_get(value, 1), &r->target);
}

static bool cliw_i64(yyjson_val *v, int64_t min, int64_t max, int64_t *out) {
    if (!yyjson_is_int(v)) return false;
    int64_t n;
    if (yyjson_is_sint(v)) {
        n = yyjson_get_sint(v);
    } else {
        uint64_t u = yyjson_get_uint(v);
        if (u > (uint64_t)INT64_MAX) return false;
        n = (int64_t)u;
    }
    if (n < min || n > max) return false;
    *out = n;
    return true;
}

static bool cliw_playback_read(yyjson_val *v, struct spt_cli_request *r) {
    r->kind = spt_cli_playback;
    size_t i;
    size_t words = sizeof cliw_playback_words / sizeof cliw_playback_words[0];
    if (cliw_word(v, cliw_playback_words, words, &i)) {
        r->playback = (enum spt_cli_playback_kind)i;
        return r->playback >= spt_cli_play_pause && r->playback <= spt_cli_repeat;
    }
    str word;
    yyjson_val *value;
    if (!cliw_variant(v, &word, &value)) return false;
    bool found = false;
    for (i = 0; i < words && !found; i++) found = str_eq(word, str_from(cliw_playback_words[i]));
    if (!found) return false;
    r->playback = (enum spt_cli_playback_kind)(i - 1);
    switch (r->playback) {
    case spt_cli_start_context:
        r->has_target = true;
        return cliw_item_type(yyjson_obj_get(value, "context_type"), 3, &r->item_type) &&
               cliw_target_read(yyjson_obj_get(value, "id_or_name"), &r->target) &&
               cliw_bool(yyjson_obj_get(value, "shuffle"), &r->flag);
    case spt_cli_start_track: r->has_target = true; return cliw_target_read(value, &r->target);
    case spt_cli_start_liked_tracks:
        return cliw_i64(yyjson_obj_get(value, "limit"), 0, INT64_MAX, &r->number) &&
               cliw_bool(yyjson_obj_get(value, "random"), &r->flag);
    case spt_cli_start_radio:
        r->has_target = true;
        return yyjson_is_arr(value) && yyjson_arr_size(value) == 3 &&
               cliw_item_type(yyjson_arr_get(value, 0), 4, &r->item_type) &&
               cliw_target_read(yyjson_arr_get(value, 1), &r->target) &&
               cliw_bool(yyjson_arr_get(value, 2), &r->flag);
    case spt_cli_volume:
        return cliw_i64(yyjson_obj_get(value, "percent"), INT8_MIN, INT8_MAX, &r->number) &&
               cliw_bool(yyjson_obj_get(value, "is_offset"), &r->flag);
    case spt_cli_seek: return cliw_i64(value, INT64_MIN, INT64_MAX, &r->number);
    case spt_cli_play_pause:
    case spt_cli_play:
    case spt_cli_pause:
    case spt_cli_next:
    case spt_cli_previous:
    case spt_cli_shuffle:
    case spt_cli_repeat: return false;
    }
    return false;
}

static bool cliw_opt_id(yyjson_val *v, enum spt_id_type type, bool *has, struct buf *out) {
    *has = v != nullptr && !yyjson_is_null(v);
    return !*has || cliw_id(v, type, out);
}

static bool cliw_playlist_read(yyjson_val *v, struct spt_cli_request *r) {
    r->kind = spt_cli_playlist;
    size_t i;
    if (cliw_word(v, cliw_playlist_words, sizeof cliw_playlist_words / sizeof cliw_playlist_words[0], &i)) {
        r->playlist = (enum spt_cli_playlist_kind)i;
        return r->playlist == spt_cli_playlist_list;
    }
    str word;
    yyjson_val *value;
    if (!cliw_variant(v, &word, &value) || !yyjson_is_obj(value)) return false;
    bool found = false;
    for (i = 0; i < sizeof cliw_playlist_words / sizeof cliw_playlist_words[0] && !found; i++) {
        found = str_eq(word, str_from(cliw_playlist_words[i]));
    }
    if (!found) return false;
    r->playlist = (enum spt_cli_playlist_kind)(i - 1);
    switch (r->playlist) {
    case spt_cli_playlist_new:
        return cliw_string(yyjson_obj_get(value, "name"), &r->text) &&
               cliw_bool(yyjson_obj_get(value, "public"), &r->flag) &&
               cliw_bool(yyjson_obj_get(value, "collab"), &r->collab) &&
               cliw_string(yyjson_obj_get(value, "description"), &r->desc);
    case spt_cli_playlist_delete:
    case spt_cli_playlist_fork: r->has_id = true; return cliw_id(yyjson_obj_get(value, "id"), spt_id_playlist, &r->id);
    case spt_cli_playlist_import:
        r->has_id = true;
        return cliw_id(yyjson_obj_get(value, "from"), spt_id_playlist, &r->id) &&
               cliw_id(yyjson_obj_get(value, "to"), spt_id_playlist, &r->to) &&
               cliw_bool(yyjson_obj_get(value, "delete"), &r->flag);
    case spt_cli_playlist_sync:
        return yyjson_obj_get(value, "id") != nullptr &&
               cliw_opt_id(yyjson_obj_get(value, "id"), spt_id_playlist, &r->has_id, &r->id) &&
               cliw_bool(yyjson_obj_get(value, "delete"), &r->flag);
    case spt_cli_playlist_edit: {
        size_t action;
        static const char *const actions[] = {"Add", "Delete"};
        if (!cliw_word(yyjson_obj_get(value, "action"), actions, 2, &action)) return false;
        r->is_delete = action == 1;
        r->has_id = true;
        return cliw_id(yyjson_obj_get(value, "playlist_id"), spt_id_playlist, &r->id) &&
               cliw_opt_id(yyjson_obj_get(value, "track_id"), spt_id_track, &r->has_track, &r->track) &&
               cliw_opt_id(yyjson_obj_get(value, "album_id"), spt_id_album, &r->has_album, &r->album);
    }
    case spt_cli_playlist_list: return false;
    }
    return false;
}

static bool cliw_request(yyjson_val *root, struct spt_cli_request *r) {
    if (yyjson_is_str(root)) {
        r->kind = spt_cli_quit;
        return yyjson_equals_str(root, "Quit");
    }
    str word;
    yyjson_val *value;
    if (!cliw_variant(root, &word, &value)) return false;
    if (str_eq(word, STR("Get"))) return cliw_get(value, r);
    if (str_eq(word, STR("Playback"))) return cliw_playback_read(value, r);
    if (str_eq(word, STR("Like"))) {
        r->kind = spt_cli_like;
        return cliw_bool(yyjson_obj_get(value, "unlike"), &r->flag);
    }
    if (str_eq(word, STR("Playlist"))) return cliw_playlist_read(value, r);
    if (str_eq(word, STR("Search"))) {
        r->kind = spt_cli_search;
        return cliw_string(yyjson_obj_get(value, "query"), &r->text);
    }
    if (str_eq(word, STR("Lyrics"))) {
        r->kind = spt_cli_lyrics;
        yyjson_val *target = yyjson_obj_get(value, "id_or_name");
        if (target == nullptr) return false;
        r->has_target = !yyjson_is_null(target);
        return !r->has_target || cliw_target_read(target, &r->target);
    }
    if (str_eq(word, STR("Quit"))) {
        r->kind = spt_cli_quit;
        return yyjson_is_null(value);
    }
    return false;
}

// yyjson's reading with its reason for a failure, from a copy (yyjson_read_opts takes its text
// mutable, which only an in-place read uses).
static yyjson_doc *cliw_parse(str json, yyjson_read_err *why) {
    struct buf copy;
    buf_init(&copy, alloc_heap());
    buf_put(&copy, json);
    buf_put_byte(&copy, '\0');
    yyjson_doc *doc = yyjson_read_opts(copy.ptr, json.len, 0, nullptr, why);
    buf_drop(&copy);
    return doc;
}

STATUS enum status spt_cli_request_read(str json, struct spt_cli_request *r, struct error *err) {
    yyjson_read_err why;
    yyjson_doc *doc = cliw_parse(json, &why);
    if (doc == nullptr) {
        error_set(err, "%s at byte %zu", why.msg, why.pos);
        return status_failed;
    }
    bool read = cliw_request(yyjson_doc_get_root(doc), r);
    yyjson_doc_free(doc);
    if (!read) {
        error_set(err, "not a request: %.*s", (int)(json.len > 200 ? 200 : json.len), json.ptr);
        return status_failed;
    }
    return status_ok;
}

STATUS enum status spt_cli_response_read(str json, bool *ok, struct buf *data, struct error *err) {
    yyjson_read_err why;
    yyjson_doc *doc = cliw_parse(json, &why);
    if (doc == nullptr) {
        error_set(err, "%s at line 1 column %zu", why.msg, why.pos + 1);
        return status_failed;
    }
    str word;
    yyjson_val *value;
    bool read = cliw_variant(yyjson_doc_get_root(doc), &word, &value) && yyjson_is_arr(value) &&
                (str_eq(word, STR("Ok")) || str_eq(word, STR("Err")));
    if (read) {
        *ok = str_eq(word, STR("Ok"));
        size_t i, max;
        yyjson_val *byte;
        yyjson_arr_foreach(value, i, max, byte) {
            if (!yyjson_is_uint(byte) || yyjson_get_uint(byte) > 255) {
                read = false;
                break;
            }
            buf_put_byte(data, (char)(uint8_t)yyjson_get_uint(byte));
        }
    }
    yyjson_doc_free(doc);
    if (!read) {
        error_set(err, "not a response");
        return status_failed;
    }
    return status_ok;
}

// The socket that answers the command line's requests (cli/client.rs): start_socket's loop and
// handle_socket_request's handlers, against the open app's state when there is one, else against
// Spotify through the relay.
#include "cli.h"

#include "library.h"
#include "model.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/system.h"
#include "player.h"
#include "problem.h"
#include "requests.h"
#include "ui_state.h"
#include "utils.h"
#include "web_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

// Tracks added or removed in one request by an import (TRACK_BUFFER_CAP).
#define CLIS_TRACK_BATCH 100
// The log lines get key app shows.
#define CLIS_RECENT_LOGS 40

// --- JSON --------------------------------------------------------------------------------------------

// yyjson's memory hooks over an allocator (kb c-world-memory-model).
static void *clis_alc_malloc(void *ctx, size_t size) {
    return alloc_c_malloc(ctx, size, ALLOC_SITE);
}
static void *clis_alc_realloc(void *ctx, void *ptr, size_t old_size, size_t size) {
    (void)old_size;
    return alloc_c_realloc(ctx, ptr, size, ALLOC_SITE);
}
static void clis_alc_free(void *ctx, void *ptr) {
    alloc_c_free(ctx, ptr, ALLOC_SITE);
}

// A yyjson value's text, appended to out.
static void clis_json_text(yyjson_val *v, struct buf *out) {
    yyjson_alc alc = {.malloc = clis_alc_malloc, .realloc = clis_alc_realloc, .free = clis_alc_free,
                      .ctx = alloc_heap()};
    size_t len = 0;
    char *text = yyjson_val_write_opts(v, 0, &alc, &len, nullptr);
    if (text == nullptr) fault("a JSON value couldn't be written");
    buf_put(out, (str){text, len});
    alc.free(alc.ctx, text);
}

static str clis_json_str(yyjson_val *v) {
    if (!yyjson_is_str(v)) return (str){0};
    return (str){yyjson_get_str(v), yyjson_get_len(v)};
}

// A Web API answer's JSON; err as serde_json's when it isn't JSON.
STATUS static enum status clis_web_json(struct spt_cli_server *s, str endpoint, yyjson_doc **doc, struct error *err) {
    struct buf body;
    buf_init(&body, s->a);
    enum status result = spt_web_get(&s->client->web, endpoint, &body, err);
    if (result == status_ok) {
        *doc = yyjson_read(body.ptr, body.len, 0);
        if (*doc == nullptr) {
            error_set(err, "json parse error: the answer to %.*s isn't JSON", (int)endpoint.len, endpoint.ptr);
            result = status_failed;
        }
    }
    buf_drop(&body);
    return result;
}

// --- Ids ---------------------------------------------------------------------------------------------

static enum spt_id_type clis_id_type(enum spt_cli_item_type type) {
    switch (type) {
    case spt_cli_item_playlist: return spt_id_playlist;
    case spt_cli_item_album: return spt_id_album;
    case spt_cli_item_artist: return spt_id_artist;
    case spt_cli_item_track: return spt_id_track;
    }
    return spt_id_track;
}

// rspotify's from_id: the id when it is one, else IdError's Display.
STATUS static enum status clis_from_id(enum spt_id_type type, str id, struct buf *out, struct error *err) {
    if (!spt_id_is_valid(type, id)) {
        error_set(err, "InvalidId");
        return status_failed;
    }
    buf_put(out, id);
    return status_ok;
}

// get_spotify_id: an id as given, or the first search result's for a name.
STATUS static enum status clis_spotify_id(struct spt_cli_server *s, enum spt_cli_item_type type,
                                          const struct spt_cli_target *target, struct buf *id, struct error *err) {
    enum spt_id_type id_type = clis_id_type(type);
    str text = buf_str(&target->text);
    if (!target->is_name) return clis_from_id(id_type, text, id, err);
    str word = spt_id_type_word(id_type);
    struct buf endpoint;
    buf_init(&endpoint, s->a);
    buf_put(&endpoint, STR("search?q="));
    spt_form_encode(&endpoint, text);
    buf_format(&endpoint, "&type=%.*s", (int)word.len, word.ptr);
    yyjson_doc *doc = nullptr;
    enum status result = clis_web_json(s, buf_str(&endpoint), &doc, err);
    buf_drop(&endpoint);
    if (result != status_ok) return result;
    char section[16];
    (void)snprintf(section, sizeof section, "%.*ss", (int)word.len, word.ptr);
    yyjson_val *items = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), section), "items");
    str found = clis_json_str(yyjson_obj_get(yyjson_arr_get_first(items), "id"));
    if (found.ptr == nullptr) {
        error_set(err, "Cannot find %.*s with name='%.*s'", (int)word.len, word.ptr, (int)text.len, text.ptr);
        result = status_failed;
    } else {
        buf_put(id, found);
    }
    yyjson_doc_free(doc);
    return result;
}

// An item's name (radio_seed_name), or its URI when it can't be read.
static void clis_seed_name(struct spt_cli_server *s, enum spt_cli_item_type type, str id, struct buf *out) {
    enum spt_id_type id_type = clis_id_type(type);
    struct error err;
    if (type == spt_cli_item_track) {
        struct spt_track track;
        if (spt_web_track(&s->client->web, id, &track, &err) == status_ok) {
            buf_put(out, buf_str(&track.name));
            decl_drop(&spt_track_decl, &track);
            return;
        }
    } else {
        str word = spt_id_type_word(id_type);
        struct buf endpoint;
        buf_init(&endpoint, s->a);
        buf_format(&endpoint, "%.*ss/%.*s", (int)word.len, word.ptr, (int)id.len, id.ptr);
        yyjson_doc *doc = nullptr;
        enum status result = clis_web_json(s, buf_str(&endpoint), &doc, &err);
        buf_drop(&endpoint);
        if (result == status_ok) {
            str name = clis_json_str(yyjson_obj_get(yyjson_doc_get_root(doc), "name"));
            if (name.ptr != nullptr) buf_put(out, name);
            yyjson_doc_free(doc);
            if (name.ptr != nullptr) return;
        }
    }
    spt_id_uri(out, id_type, id);
}

// --- The playback ------------------------------------------------------------------------------------

// current_playback2: Spotify's playback as JSON, json left empty when there is none.
STATUS static enum status clis_web_playback(struct spt_cli_server *s, struct buf *json, struct error *err) {
    return spt_web_get(&s->client->web, STR("me/player?additional_types=track,episode"), json, err);
}

// current_playback: the app's when it is open, else Spotify's.
STATUS static enum status clis_current_playback(struct spt_cli_server *s, struct buf *json, struct error *err) {
    if (s->app != nullptr) {
        struct spt_state *state = &s->app->state;
        spt_state_lock(state);
        if (state->player.has_playback) buf_put(json, buf_str(&state->player.playback.json));
        spt_state_unlock(state);
        return status_ok;
    }
    if (clis_web_playback(s, json, err) == status_ok) return status_ok;
    struct error cause = *err;
    error_set(err, "get current playback: %s", cause.text);
    return status_failed;
}

// The playing track's id from a playback's JSON: false with why when there is none.
static bool clis_playing_track(struct spt_cli_server *s, str json, struct buf *id, const char **why) {
    if (json.len == 0) {
        *why = "No active playback";
        return false;
    }
    struct spt_playback playback;
    struct error err;
    if (spt_playback_read(json, &playback, s->a, &err) != status_ok) {
        *why = "No active playback";
        return false;
    }
    bool found = false;
    if (!playback.has_item || playback.item.kind != spt_playable_track) {
        *why = "No track currently playing";
    } else {
        str type_word, track_id;
        if (playback.item.uri.len > 0 && spt_uri_split(buf_str(&playback.item.uri), &type_word, &track_id)) {
            buf_put(id, track_id);
            found = true;
        } else {
            *why = "Track has no ID";
        }
    }
    spt_playback_drop(&playback);
    return found;
}

// The URIs a playback of tracks starts with.
static void clis_push_track_uri(struct spt_playback_start *start, str id, struct allocator *a) {
    struct buf *uri = DECL_PUSH(start->uris, a);
    buf_init(uri, a);
    spt_id_uri(uri, spt_id_track, id);
}

// A random track of the playlist: from the app's cached context when it has one.
STATUS static enum status clis_random_track(struct spt_cli_server *s, str playlist_id, struct buf *id,
                                            struct buf *name, struct error *err) {
    if (s->app != nullptr) {
        struct spt_state *state = &s->app->state;
        struct spt_context_id context = {0};
        spt_context_id_set(&context, spt_context_playlist, playlist_id, s->a);
        bool cached = false;
        spt_state_lock(state);
        size_t len = 0;
        struct spt_track *tracks = spt_app_data_context_tracks(&state->data, &context, &len, platform_timer_ms());
        if (tracks != nullptr) {
            cached = true;
            if (len > 0) {
                uint64_t pick = 0;
                if (platform_random(&pick, sizeof pick, err) != status_ok) pick = platform_timer_ms();
                const struct spt_track *t = &tracks[pick % len];
                buf_put(id, buf_str(&t->id.id));
                buf_put(name, buf_str(&t->name));
            }
        }
        spt_state_unlock(state);
        decl_drop(&spt_context_id_decl, &context);
        if (cached && id->len == 0) {
            error_set(err, "playlist spotify:playlist:%.*s has no tracks", (int)playlist_id.len, playlist_id.ptr);
            return status_failed;
        }
        if (cached) return status_ok;
    }
    struct spt_track track;
    if (spt_web_random_playlist_track(&s->client->web, playlist_id, &track, err) != status_ok) return status_failed;
    buf_put(id, buf_str(&track.id.id));
    buf_put(name, buf_str(&track.name));
    decl_drop(&spt_track_decl, &track);
    return status_ok;
}

// Command::StartRadio's player request.
STATUS static enum status clis_start_radio(struct spt_cli_server *s, const struct spt_cli_request *r,
                                           struct spt_player_request *p, struct error *err) {
    struct buf id, seed_uri, seed_name;
    buf_init(&id, s->a);
    buf_init(&seed_uri, s->a);
    buf_init(&seed_name, s->a);
    bool has_seed_name = false;
    enum status result = clis_spotify_id(s, r->item_type, &r->target, &id, err);
    if (result == status_ok && r->flag) {
        if (r->item_type != spt_cli_item_playlist) {
            error_set(err, "--random-song needs a playlist");
            result = status_failed;
        } else {
            struct buf track_id;
            buf_init(&track_id, s->a);
            result = clis_random_track(s, buf_str(&id), &track_id, &seed_name, err);
            if (result == status_ok) {
                spt_id_uri(&seed_uri, spt_id_track, buf_str(&track_id));
                has_seed_name = true;
            }
            buf_drop(&track_id);
        }
    } else if (result == status_ok) {
        spt_id_uri(&seed_uri, clis_id_type(r->item_type), buf_str(&id));
    }
    struct spt_track_list tracks = {0};
    if (result == status_ok) result = spt_web_radio_tracks(&s->client->web, buf_str(&seed_uri), &tracks, err);
    if (result == status_ok) {
        if (s->app != nullptr) {
            if (!has_seed_name) clis_seed_name(s, r->item_type, buf_str(&id), &seed_name);
            struct buf source;
            buf_init(&source, s->a);
            bool has_source = r->item_type == spt_cli_item_playlist;
            if (has_source) spt_id_uri(&source, spt_id_playlist, buf_str(&id));
            spt_state_lock(&s->app->state);
            spt_show_radio_page(&s->app->state, buf_str(&seed_uri), buf_str(&seed_name), tracks.items.items,
                                tracks.items.len, has_source, buf_str(&source));
            spt_state_unlock(&s->app->state);
            buf_drop(&source);
        }
        p->kind = spt_player_start_playback;
        p->start.some = true;
        p->start.value.is_uris = true;
        for (size_t i = 0; i < tracks.items.len; i++) {
            clis_push_track_uri(&p->start.value, buf_str(&tracks.items.items[i].id.id), s->a);
        }
    }
    decl_drop(&spt_track_list_decl, &tracks);
    buf_drop(&id);
    buf_drop(&seed_uri);
    buf_drop(&seed_name);
    return result;
}

// Command::StartLikedTracks' player request: the liked tracks, shuffled when random, up to limit.
STATUS static enum status clis_start_liked(struct spt_cli_server *s, const struct spt_cli_request *r,
                                           struct spt_player_request *p, struct error *err) {
    p->kind = spt_player_start_playback;
    p->start.some = true;
    p->start.value.is_uris = true;
    struct spt_playback_start *start = &p->start.value;
    if (s->app != nullptr) {
        struct spt_state *state = &s->app->state;
        spt_state_lock(state);
        const struct spt_saved_tracks *saved = &state->data.user_data.saved_tracks;
        for (size_t i = 0; i < saved->tracks.len; i++) {
            clis_push_track_uri(start, buf_str(&saved->tracks.items[i].value.id.id), s->a);
        }
        spt_state_unlock(state);
    } else {
        struct spt_track_list tracks;
        if (spt_web_saved_tracks(&s->client->web, &tracks, err) != status_ok) return status_failed;
        for (size_t i = 0; i < tracks.items.len; i++) {
            clis_push_track_uri(start, buf_str(&tracks.items.items[i].id.id), s->a);
        }
        decl_drop(&spt_track_list_decl, &tracks);
    }
    if (r->flag) {
        for (size_t i = start->uris.len; i > 1; i--) {
            uint64_t pick = 0;
            struct error rng_err;
            if (platform_random(&pick, sizeof pick, &rng_err) != status_ok) pick = platform_timer_ms() + i;
            size_t j = (size_t)(pick % i);
            struct buf swap = start->uris.items[i - 1];
            start->uris.items[i - 1] = start->uris.items[j];
            start->uris.items[j] = swap;
        }
    }
    size_t limit = r->number < 0 ? 0 : (size_t)r->number;
    while (start->uris.len > limit) buf_drop(&start->uris.items[--start->uris.len]);
    return status_ok;
}

// The playback the request changes: the app's buffered one, or Spotify's.
struct clis_playback {
    bool has;
    struct spt_playback_metadata metadata;
};

STATUS static enum status clis_playback_metadata(struct spt_cli_server *s, struct clis_playback *out,
                                                 struct error *err) {
    *out = (struct clis_playback){0};
    if (s->app != nullptr) {
        struct spt_state *state = &s->app->state;
        spt_state_lock(state);
        out->has = state->player.has_buffered;
        if (out->has) {
            // only the volume is read: the app's own path handles the request
            out->metadata.has_volume = state->player.buffered.has_volume;
            out->metadata.volume = state->player.buffered.volume;
        }
        spt_state_unlock(state);
        return status_ok;
    }
    struct buf json;
    buf_init(&json, s->a);
    enum status result = clis_web_playback(s, &json, err);
    if (result == status_ok && json.len > 0) {
        struct spt_playback playback;
        result = spt_playback_read(buf_str(&json), &playback, s->a, err);
        if (result == status_ok) {
            spt_playback_metadata_of(&playback, &out->metadata, s->a);
            out->has = true;
            spt_playback_drop(&playback);
        }
    }
    buf_drop(&json);
    return result;
}

// Command::Volume's percent: an offset is added to the volume as the Rust's i8 sum did (wrapping, as
// a release build does), and no less than 0.
STATUS static enum status clis_volume(const struct clis_playback *playback, const struct spt_cli_request *r,
                                      uint8_t *out, struct error *err) {
    if (!playback->has) {
        error_set(err, "no active playback found!");
        return status_failed;
    }
    if (!playback->metadata.has_volume) {
        error_set(err, "playback has no volume!");
        return status_failed;
    }
    int64_t percent = r->number;
    if (r->flag) {
        uint8_t sum = (uint8_t)((uint8_t)playback->metadata.volume + (uint8_t)(int8_t)r->number);
        int8_t wrapped = (int8_t)sum;
        percent = wrapped < 0 ? 0 : wrapped;
    }
    if (percent < 0 || percent > UINT8_MAX) {
        error_set(err, "out of range integral type conversion attempted");
        return status_failed;
    }
    *out = (uint8_t)percent;
    return status_ok;
}

// Command::Seek's position: Spotify's progress now, plus the offset.
STATUS static enum status clis_seek(struct spt_cli_server *s, int64_t offset_ms, int64_t *out, struct error *err) {
    struct buf json;
    buf_init(&json, s->a);
    enum status result = clis_web_playback(s, &json, err);
    if (result == status_ok && json.len == 0) {
        error_set(err, "no active playback found!");
        result = status_failed;
    }
    if (result == status_ok) {
        struct spt_playback playback;
        result = spt_playback_read(buf_str(&json), &playback, s->a, err);
        if (result == status_ok) {
            if (!playback.has_progress) {
                error_set(err, "playback has no progress!");
                result = status_failed;
            } else {
                *out = playback.progress_ms + offset_ms;
            }
            spt_playback_drop(&playback);
        }
    }
    buf_drop(&json);
    return result;
}

// handle_playback_request: the player request, sent to the open app's client or handled here.
STATUS static enum status clis_playback(struct spt_cli_server *s, const struct spt_cli_request *r, struct error *err) {
    struct clis_playback playback;
    if (clis_playback_metadata(s, &playback, err) != status_ok) return status_failed;
    struct spt_player_request p = {0};
    enum status result = status_ok;
    switch (r->playback) {
    case spt_cli_start_radio: result = clis_start_radio(s, r, &p, err); break;
    case spt_cli_start_liked_tracks: result = clis_start_liked(s, r, &p, err); break;
    case spt_cli_start_context: {
        struct buf id;
        buf_init(&id, s->a);
        result = clis_spotify_id(s, r->item_type, &r->target, &id, err);
        if (result == status_ok) {
            static const enum spt_context_kind kinds[] = {spt_context_playlist, spt_context_album,
                                                          spt_context_artist, spt_context_playlist};
            p.kind = spt_player_start_playback;
            p.start.some = true;
            spt_context_id_set(&p.start.value.context, kinds[r->item_type], buf_str(&id), s->a);
            p.shuffle.some = true;
            p.shuffle.value = r->flag;
        }
        buf_drop(&id);
        break;
    }
    case spt_cli_start_track: {
        struct buf id;
        buf_init(&id, s->a);
        result = clis_spotify_id(s, spt_cli_item_track, &r->target, &id, err);
        struct spt_track track;
        if (result == status_ok) result = spt_web_track(&s->client->web, buf_str(&id), &track, err);
        if (result == status_ok) {
            p.kind = spt_player_start_playback;
            p.start.some = true;
            p.start.value.is_uris = true;
            clis_push_track_uri(&p.start.value, buf_str(&track.id.id), s->a);
            decl_drop(&spt_track_decl, &track);
        }
        buf_drop(&id);
        break;
    }
    case spt_cli_play_pause: p.kind = spt_player_resume_pause; break;
    case spt_cli_play: p.kind = spt_player_resume; break;
    case spt_cli_pause: p.kind = spt_player_pause; break;
    case spt_cli_next: p.kind = spt_player_next; break;
    case spt_cli_previous: p.kind = spt_player_previous; break;
    case spt_cli_shuffle: p.kind = spt_player_shuffle; break;
    case spt_cli_repeat: p.kind = spt_player_repeat; break;
    case spt_cli_volume:
        p.kind = spt_player_volume;
        result = clis_volume(&playback, r, &p.volume, err);
        break;
    case spt_cli_seek:
        p.kind = spt_player_seek;
        result = clis_seek(s, r->number, &p.seek_ms, err);
        break;
    }
    if (result == status_ok && s->app != nullptr) {
        // the app's own path, without waiting for it (play resumes the radio as the screen's does)
        struct spt_client_request request = {.kind = spt_request_player, .player = {true, p}};
        p = (struct spt_player_request){0};
        spt_client_send(&s->app->client, &request);
    } else if (result == status_ok) {
        result = spt_client_handle_player(s->client, &p, &playback.has, &playback.metadata, err);
    }
    decl_drop(&spt_player_request_decl, &p);
    if (s->app == nullptr && playback.has) spt_playback_metadata_drop(&playback.metadata);
    return result;
}

// --- Get ---------------------------------------------------------------------------------------------

static void clis_write_list(struct buf *out, const struct decl_type *type, const void *items, size_t size,
                            size_t len) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_array_begin(&w);
    for (size_t i = 0; i < len; i++) decl_json_value(&w, type, &((const char *)items)[i * size]);
    decl_json_array_end(&w);
}

#define CLIS_WRITE_LIST(out, type, list) clis_write_list((out), (type), (list).items, sizeof *(list).items, (list).len)

// Spotify's answer at endpoint, or the field of it, as it came.
STATUS static enum status clis_web_raw(struct spt_cli_server *s, str endpoint, const char *field, struct buf *data,
                                       struct error *err) {
    yyjson_doc *doc = nullptr;
    if (clis_web_json(s, endpoint, &doc, err) != status_ok) return status_failed;
    yyjson_val *v = yyjson_doc_get_root(doc);
    if (field != nullptr) v = yyjson_obj_get(v, field);
    if (v == nullptr) buf_put(data, STR("null"));
    else clis_json_text(v, data);
    yyjson_doc_free(doc);
    return status_ok;
}

static void clis_write_problems(struct decl_json_writer *w, const struct spt_problems *problems) {
    decl_json_array_begin(w);
    for (size_t i = 0; i < problems->items.len; i++) decl_json_value(w, &spt_problem_decl, &problems->items.items[i]);
    decl_json_array_end(w);
}

static void clis_write_lines(struct decl_json_writer *w, const struct platform_buf_list *lines, size_t from) {
    decl_json_array_begin(w);
    for (size_t i = from; i < lines->len; i++) decl_json_string(w, buf_str(&lines->items[i]));
    decl_json_array_end(w);
}

// Key::App: what the open app shows and does, for a person or an agent checking on it.
STATUS static enum status clis_app_state(struct spt_cli_server *s, struct buf *data, struct error *err) {
    struct spt_app *app = s->app;
    if (app == nullptr) {
        error_set(err, "no running app to read the state of");
        return status_failed;
    }
    struct platform_buf_list screen, logs;
    platform_buf_list_init(&screen, s->a);
    platform_buf_list_init(&logs, s->a);
    spt_app_screen(app, &screen);
    spt_log_lines_copy(&app->logs, &logs);
    struct spt_problems problems = {0}, session_problems = {0};
    spt_problems_current(&problems, s->a);
    if (app->has_screen) spt_screen_session_problems(&app->screen, &session_problems, s->a);

    struct decl_json_writer w;
    decl_json_writer_init(&w, data, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("screen"));
    clis_write_lines(&w, &screen, 0);
    spt_state_lock(&app->state);
    // the page and popup as JSON (the Rust's were their Debug text)
    decl_json_key(&w, STR("page"));
    decl_json_value(&w, &spt_page_decl, spt_ui_current_page(&app->state.ui));
    decl_json_key(&w, STR("popup"));
    if (app->state.ui.screen.popup.some) decl_json_value(&w, &spt_popup_decl, &app->state.ui.screen.popup.value);
    else decl_json_null(&w);
    decl_json_key(&w, STR("requests_in_flight"));
    spt_request_write_in_flight(&app->state.requests, &w);
    decl_json_key(&w, STR("recent_request_failures"));
    spt_request_write_failures(&app->state.requests, &w);
    spt_state_unlock(&app->state);
    decl_json_key(&w, STR("problems"));
    clis_write_problems(&w, &problems);
    decl_json_key(&w, STR("session_problems"));
    clis_write_problems(&w, &session_problems);
    decl_json_key(&w, STR("recent_logs"));
    clis_write_lines(&w, &logs, logs.len > CLIS_RECENT_LOGS ? logs.len - CLIS_RECENT_LOGS : 0);
    decl_json_object_end(&w);

    decl_drop(&spt_problems_decl, &problems);
    decl_drop(&spt_problems_decl, &session_problems);
    platform_buf_list_drop(&screen);
    platform_buf_list_drop(&logs);
    return status_ok;
}

// handle_get_key_request. The playback, devices and queue are Spotify's JSON as it came (the Rust
// wrote rspotify's reading of it).
STATUS static enum status clis_get_key(struct spt_cli_server *s, enum spt_cli_key key, struct buf *data,
                                       struct error *err) {
    struct spt_web *web = &s->client->web;
    switch (key) {
    case spt_cli_key_playback: {
        struct buf json;
        buf_init(&json, s->a);
        enum status result = clis_current_playback(s, &json, err);
        if (result == status_ok) buf_put(data, json.len > 0 ? buf_str(&json) : STR("null"));
        buf_drop(&json);
        return result;
    }
    case spt_cli_key_devices: return clis_web_raw(s, STR("me/player/devices"), "devices", data, err);
    case spt_cli_key_user_playlists: {
        struct spt_playlist_list list;
        if (spt_web_playlists(web, &list, err) != status_ok) return status_failed;
        CLIS_WRITE_LIST(data, &spt_playlist_decl, list.items);
        decl_drop(&spt_playlist_list_decl, &list);
        return status_ok;
    }
    case spt_cli_key_user_liked_tracks:
    case spt_cli_key_user_top_tracks: {
        struct spt_track_list list;
        enum status result = key == spt_cli_key_user_top_tracks
                                 ? spt_web_top_tracks(web, s->configs->app.top_tracks_limit, &list, err)
                                 : spt_web_saved_tracks(web, &list, err);
        if (result != status_ok) return status_failed;
        CLIS_WRITE_LIST(data, &spt_track_decl, list.items);
        decl_drop(&spt_track_list_decl, &list);
        return status_ok;
    }
    case spt_cli_key_user_saved_albums: {
        struct spt_album_list list;
        if (spt_web_saved_albums(web, &list, err) != status_ok) return status_failed;
        CLIS_WRITE_LIST(data, &spt_album_decl, list.items);
        decl_drop(&spt_album_list_decl, &list);
        return status_ok;
    }
    case spt_cli_key_user_followed_artists: {
        struct spt_artist_list list;
        if (spt_web_followed_artists(web, &list, err) != status_ok) return status_failed;
        CLIS_WRITE_LIST(data, &spt_artist_decl, list.items);
        decl_drop(&spt_artist_list_decl, &list);
        return status_ok;
    }
    case spt_cli_key_queue: return clis_web_raw(s, STR("me/player/queue"), nullptr, data, err);
    case spt_cli_key_app: return clis_app_state(s, data, err);
    }
    error_set(err, "invalid key");
    return status_failed;
}

// handle_get_item_request: a playlist's, album's or artist's context, or a track.
STATUS static enum status clis_get_item(struct spt_cli_server *s, const struct spt_cli_request *r, struct buf *data,
                                        struct error *err) {
    struct buf id;
    buf_init(&id, s->a);
    enum status result = clis_spotify_id(s, r->item_type, &r->target, &id, err);
    struct spt_web *web = &s->client->web;
    if (result == status_ok && r->item_type == spt_cli_item_track) {
        struct spt_track track;
        result = spt_web_track(web, buf_str(&id), &track, err);
        if (result == status_ok) {
            decl_json_write(&spt_track_decl, &track, decl_json_compact, data);
            decl_drop(&spt_track_decl, &track);
        }
    } else if (result == status_ok) {
        struct spt_context context;
        switch (r->item_type) {
        case spt_cli_item_album: result = spt_web_album_context(web, buf_str(&id), &context, err); break;
        case spt_cli_item_artist:
            result = spt_web_artist_context(web, buf_str(&id), s->configs->app.sort_artist_albums_by_type, &context,
                                            err);
            break;
        case spt_cli_item_playlist:
        case spt_cli_item_track: result = spt_web_playlist_context(web, buf_str(&id), &context, err); break;
        }
        if (result == status_ok) {
            struct decl_json_writer w;
            decl_json_writer_init(&w, data, decl_json_compact);
            spt_context_write_json(&context, &w);
            decl_drop(&spt_context_decl, &context);
        }
    }
    buf_drop(&id);
    return result;
}

// --- Like, search and lyrics -------------------------------------------------------------------------

STATUS static enum status clis_like(struct spt_cli_server *s, bool unlike, struct error *err) {
    struct buf json, id, uri;
    buf_init(&json, s->a);
    buf_init(&id, s->a);
    buf_init(&uri, s->a);
    enum status result = clis_current_playback(s, &json, err);
    const char *why = nullptr;
    if (result == status_ok && clis_playing_track(s, buf_str(&json), &id, &why)) {
        spt_id_uri(&uri, spt_id_track, buf_str(&id));
        result = unlike ? spt_web_library_remove(&s->client->web, buf_str(&uri), err)
                        : spt_web_library_add(&s->client->web, buf_str(&uri), err);
    }
    buf_drop(&json);
    buf_drop(&id);
    buf_drop(&uri);
    return result;
}

STATUS static enum status clis_search(struct spt_cli_server *s, str query, struct buf *data, struct error *err) {
    struct spt_search_results results;
    if (spt_web_search(&s->client->web, query, &results, err) != status_ok) return status_failed;
    decl_json_write(&spt_search_results_decl, &results, decl_json_compact, data);
    decl_drop(&spt_search_results_decl, &results);
    return status_ok;
}

// handle_lyrics_request: "<name> - <artists>", a blank line, then the lyrics a line each.
STATUS static enum status clis_lyrics(struct spt_cli_server *s, const struct spt_cli_request *r, struct buf *data,
                                      struct error *err) {
    struct buf id;
    buf_init(&id, s->a);
    enum status result = status_ok;
    if (r->has_target) {
        result = clis_spotify_id(s, spt_cli_item_track, &r->target, &id, err);
    } else {
        struct buf json;
        buf_init(&json, s->a);
        result = clis_current_playback(s, &json, err);
        const char *why = nullptr;
        if (result == status_ok && !clis_playing_track(s, buf_str(&json), &id, &why)) {
            error_set(err, "%s", why);
            result = status_failed;
        }
        buf_drop(&json);
    }
    struct spt_track track;
    if (result == status_ok) result = spt_web_track(&s->client->web, buf_str(&id), &track, err);
    if (result == status_ok) {
        struct spt_lyrics lyrics = {0};
        result = spt_relay_lyrics(&s->client->relay, buf_str(&id), &lyrics, err);
        if (result == status_ok) {
            buf_put(data, buf_str(&track.name));
            buf_put(data, STR(" - "));
            for (size_t i = 0; i < track.artists.len; i++) {
                if (i > 0) buf_put(data, STR(", "));
                buf_put(data, buf_str(&track.artists.items[i].name));
            }
            buf_put(data, STR("\n\n"));
            if (lyrics.none) {
                buf_put(data, STR("Lyrics not found"));
            } else {
                for (size_t i = 0; i < lyrics.lines.len; i++) {
                    buf_put(data, buf_str(&lyrics.lines.items[i].words));
                    buf_put_byte(data, '\n');
                }
            }
            decl_drop(&spt_lyrics_decl, &lyrics);
        }
        decl_drop(&spt_track_decl, &track);
    }
    buf_drop(&id);
    return result;
}

// --- Playlists ---------------------------------------------------------------------------------------

// Adds (POST) or removes every copy of (DELETE) count tracks, by id, in one request.
STATUS static enum status clis_playlist_items(struct spt_cli_server *s, bool add, str playlist_id, const str *ids,
                                              size_t count, struct error *err) {
    struct buf body, endpoint, uri;
    buf_init(&body, s->a);
    buf_init(&endpoint, s->a);
    buf_init(&uri, s->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &body, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, add ? STR("uris") : STR("items"));
    decl_json_array_begin(&w);
    for (size_t i = 0; i < count; i++) {
        buf_clear(&uri);
        spt_id_uri(&uri, spt_id_track, ids[i]);
        if (add) {
            decl_json_string(&w, buf_str(&uri));
        } else {
            decl_json_object_begin(&w);
            decl_json_key(&w, STR("uri"));
            decl_json_string(&w, buf_str(&uri));
            decl_json_object_end(&w);
        }
    }
    decl_json_array_end(&w);
    decl_json_object_end(&w);
    buf_format(&endpoint, "playlists/%.*s/items", (int)playlist_id.len, playlist_id.ptr);
    str json = buf_str(&body);
    struct buf answer;
    buf_init(&answer, s->a);
    enum status result = spt_web_call(&s->client->web, add ? STR("POST") : STR("DELETE"), buf_str(&endpoint), &json,
                                      &answer, err);
    buf_drop(&answer);
    buf_drop(&body);
    buf_drop(&endpoint);
    buf_drop(&uri);
    return result;
}

// An import's track: its id and name (TrackData), equal when both are.
struct clis_track {
    str id;
    str name;
};

struct clis_tracks {
    struct allocator *a;
    struct clis_track *items;
    size_t len;
    size_t cap;
};

static bool clis_tracks_has(const struct clis_tracks *set, struct clis_track t) {
    for (size_t i = 0; i < set->len; i++) {
        if (str_eq(set->items[i].id, t.id) && str_eq(set->items[i].name, t.name)) return true;
    }
    return false;
}

// Adds t once (a HashSet's insert).
static void clis_tracks_add(struct clis_tracks *set, struct clis_track t) {
    if (!clis_tracks_has(set, t)) *DECL_PUSH(*set, set->a) = t;
}

static void clis_tracks_drop(struct clis_tracks *set) {
    if (set->items != nullptr) ALLOC_DROP(set->a, set->items, set->cap);
    *set = (struct clis_tracks){.a = set->a};
}

// A playlist's tracks and name, by its context.
static void clis_context_tracks(const struct spt_context *context, struct clis_tracks *out) {
    for (size_t i = 0; i < context->tracks.len; i++) {
        const struct spt_track *t = &context->tracks.items[i];
        clis_tracks_add(out, (struct clis_track){buf_str(&t->id.id), buf_str(&t->name)});
    }
}

// Adds or removes tracks in batches of CLIS_TRACK_BATCH.
STATUS static enum status clis_playlist_batches(struct spt_cli_server *s, bool add, str playlist_id,
                                                const struct clis_tracks *tracks, struct error *err) {
    str ids[CLIS_TRACK_BATCH];
    size_t n = 0;
    for (size_t i = 0; i < tracks->len; i++) {
        ids[n++] = tracks->items[i].id;
        if (n == CLIS_TRACK_BATCH) {
            if (clis_playlist_items(s, add, playlist_id, ids, n, err) != status_ok) return status_failed;
            n = 0;
        }
    }
    if (n > 0) return clis_playlist_items(s, add, playlist_id, ids, n, err);
    return status_ok;
}

static void clis_track_lines(struct buf *out, const struct clis_tracks *tracks) {
    for (size_t i = 0; i < tracks->len; i++) {
        buf_format(out, "    %.*s: %.*s\n", (int)tracks->items[i].id.len, tracks->items[i].id.ptr,
                   (int)tracks->items[i].name.len, tracks->items[i].name.ptr);
    }
}

// <default cache folder>/imports[/<to>[/<from>]]: the Rust's get_cache_folder_path, not -C's.
STATUS static enum status clis_imports_path(struct buf *out, str to, str from, struct error *err) {
    struct buf cache;
    buf_init(&cache, out->a);
    if (spt_cli_default_cache_folder(&cache, err) != status_ok) {
        buf_drop(&cache);
        return status_failed;
    }
    platform_path_join(out, buf_str(&cache), STR("imports"));
    buf_drop(&cache);
    struct buf part;
    buf_init(&part, out->a);
    if (to.len > 0) {
        buf_put(&part, buf_str(out));
        buf_clear(out);
        platform_path_join(out, buf_str(&part), to);
    }
    if (from.len > 0) {
        buf_clear(&part);
        buf_put(&part, buf_str(out));
        buf_clear(out);
        platform_path_join(out, buf_str(&part), from);
    }
    buf_drop(&part);
    return status_ok;
}

// The last import's tracks from the file (an array of {"id","name"}), into old, whose strings
// point into doc.
STATUS static enum status clis_read_import(str path, struct buf *text, yyjson_doc **doc, struct clis_tracks *old,
                                           struct error *err) {
    if (platform_file_read(path, text, err) != status_ok) {
        struct error cause = *err;
        error_set(err, "Read cached playlist import data from %.*s: %s", (int)path.len, path.ptr, cause.text);
        return status_failed;
    }
    if (platform_file_remove(path, err) != status_ok) return status_failed;
    *doc = yyjson_read(text->ptr, text->len, 0);
    yyjson_val *root = *doc == nullptr ? nullptr : yyjson_doc_get_root(*doc);
    if (!yyjson_is_arr(root)) {
        error_set(err, "Deserialize playlist import data: not a list of tracks");
        return status_failed;
    }
    size_t i, max;
    yyjson_val *item;
    yyjson_arr_foreach(root, i, max, item) {
        str id = clis_json_str(yyjson_obj_get(item, "id"));
        str name = clis_json_str(yyjson_obj_get(item, "name"));
        str bare;
        if (id.ptr == nullptr || name.ptr == nullptr || !spt_id_parse(spt_id_track, id, &bare)) {
            error_set(err, "Deserialize playlist import data: a track that isn't {\"id\", \"name\"}");
            return status_failed;
        }
        clis_tracks_add(old, (struct clis_track){bare, name});
    }
    return status_ok;
}

// playlist_import: from's tracks that aren't in to, and weren't in the last import, added to to;
// with delete, the tracks gone from from since the last import removed from to. The import's file
// keeps from's tracks for the next.
STATUS static enum status clis_import(struct spt_cli_server *s, str from, str to, bool delete_, struct buf *out,
                                      struct error *err) {
    struct spt_web *web = &s->client->web;
    struct spt_context from_context, to_context;
    if (spt_web_playlist_context(web, from, &from_context, err) != status_ok) return status_failed;
    if (spt_web_playlist_context(web, to, &to_context, err) != status_ok) {
        decl_drop(&spt_context_decl, &from_context);
        return status_failed;
    }
    str from_name = buf_str(&from_context.playlist.name);
    str to_name = buf_str(&to_context.playlist.name);
    struct clis_tracks from_set = {.a = s->a}, to_set = {.a = s->a}, old = {.a = s->a}, fresh = {.a = s->a},
                       gone = {.a = s->a};
    clis_context_tracks(&from_context, &from_set);
    clis_context_tracks(&to_context, &to_set);
    for (size_t i = 0; i < from_set.len; i++) {
        if (!clis_tracks_has(&to_set, from_set.items[i])) clis_tracks_add(&fresh, from_set.items[i]);
    }

    struct buf to_dir, from_file, text, json;
    buf_init(&to_dir, s->a);
    buf_init(&from_file, s->a);
    buf_init(&text, s->a);
    buf_init(&json, s->a);
    yyjson_doc *doc = nullptr;
    enum status result = clis_imports_path(&to_dir, to, STR(""), err);
    if (result == status_ok) result = clis_imports_path(&from_file, to, from, err);
    if (result == status_ok && !platform_file_exists(buf_str(&to_dir))) {
        result = platform_dir_create_all(buf_str(&to_dir), err);
    }
    if (result == status_ok) {
        buf_format(out, "Importing from %.*s:%.*s to %.*s:%.*s...\n", (int)from.len, from.ptr, (int)from_name.len,
                   from_name.ptr, (int)to.len, to.ptr, (int)to_name.len, to_name.ptr);
    }
    if (result == status_ok && platform_file_exists(buf_str(&from_file))) {
        result = clis_read_import(buf_str(&from_file), &text, &doc, &old, err);
        if (result == status_ok) {
            // only tracks the last import didn't see are new
            size_t kept = 0;
            for (size_t i = 0; i < fresh.len; i++) {
                if (!clis_tracks_has(&old, fresh.items[i])) fresh.items[kept++] = fresh.items[i];
            }
            fresh.len = kept;
            for (size_t i = 0; i < old.len; i++) {
                if (!clis_tracks_has(&from_set, old.items[i])) clis_tracks_add(&gone, old.items[i]);
            }
            if (delete_) {
                result = clis_playlist_batches(s, false, to, &gone, err);
                if (result == status_ok) {
                    buf_format(out, "Tracks deleted from %.*s: \n\n", (int)from_name.len, from_name.ptr);
                }
            } else {
                buf_format(out, "Tracks that are no longer in %.*s since last import: \n", (int)from_name.len,
                           from_name.ptr);
            }
            if (result == status_ok) clis_track_lines(out, &gone);
        }
    }
    if (result == status_ok) {
        buf_format(out, "New tracks imported to %.*s: \n", (int)to_name.len, to_name.ptr);
        result = clis_playlist_batches(s, true, to, &fresh, err);
        if (result == status_ok) clis_track_lines(out, &fresh);
    }
    if (result == status_ok) {
        struct decl_json_writer w;
        decl_json_writer_init(&w, &json, decl_json_compact);
        decl_json_array_begin(&w);
        for (size_t i = 0; i < from_set.len; i++) {
            decl_json_object_begin(&w);
            decl_json_key(&w, STR("id"));
            decl_json_string(&w, from_set.items[i].id);
            decl_json_key(&w, STR("name"));
            decl_json_string(&w, from_set.items[i].name);
            decl_json_object_end(&w);
        }
        decl_json_array_end(&w);
        if (platform_file_write(buf_str(&from_file), buf_str(&json), err) != status_ok) {
            struct error cause = *err;
            error_set(err, "Save new playlist import data into a cache file %.*s: %s", (int)from_file.len,
                      from_file.ptr, cause.text);
            result = status_failed;
        }
    }
    if (doc != nullptr) yyjson_doc_free(doc);
    clis_tracks_drop(&from_set);
    clis_tracks_drop(&to_set);
    clis_tracks_drop(&old);
    clis_tracks_drop(&fresh);
    clis_tracks_drop(&gone);
    buf_drop(&to_dir);
    buf_drop(&from_file);
    buf_drop(&text);
    buf_drop(&json);
    decl_drop(&spt_context_decl, &from_context);
    decl_drop(&spt_context_decl, &to_context);
    return result;
}

// Whether the user follows the playlist (library_contains).
STATUS static enum status clis_follows(struct spt_cli_server *s, str playlist_id, bool *follows, struct error *err) {
    struct buf uri;
    buf_init(&uri, s->a);
    spt_id_uri(&uri, spt_id_playlist, playlist_id);
    enum status result = spt_web_library_contains(&s->client->web, buf_str(&uri), follows, err);
    buf_drop(&uri);
    return result;
}

static int clis_name_order(const void *a, const void *b) {
    str x = buf_str(a), y = buf_str(b);
    size_t n = x.len < y.len ? x.len : y.len;
    int c = n == 0 ? 0 : memcmp(x.ptr, y.ptr, n);
    if (c != 0) return c;
    return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
}

// A folder's names, in byte order (read_dir's order is the OS's).
STATUS static enum status clis_names(str path, struct platform_buf_list *names, struct error *err) {
    if (platform_dir_list(path, names, err) != status_ok) return status_failed;
    if (names->len > 1) qsort(names->items, names->len, sizeof names->items[0], clis_name_order);
    return status_ok;
}

// PlaylistCommand::Sync: every import into the playlist id (or into every playlist) again; one no
// longer followed has its imports' files deleted.
STATUS static enum status clis_sync(struct spt_cli_server *s, const struct spt_cli_request *r, struct buf *out,
                                    struct error *err) {
    struct buf imports;
    buf_init(&imports, s->a);
    if (clis_imports_path(&imports, STR(""), STR(""), err) != status_ok) {
        buf_drop(&imports);
        return status_failed;
    }
    if (!platform_is_dir(buf_str(&imports))) {
        error_set(err, "there are no imports: %.*s isn't a folder", (int)imports.len, imports.ptr);
        buf_drop(&imports);
        return status_failed;
    }
    struct platform_buf_list targets, sources;
    platform_buf_list_init(&targets, s->a);
    platform_buf_list_init(&sources, s->a);
    struct buf to_dir, scratch;
    buf_init(&to_dir, s->a);
    buf_init(&scratch, s->a);
    enum status result = clis_names(buf_str(&imports), &targets, err);
    for (size_t i = 0; result == status_ok && i < targets.len; i++) {
        str to = buf_str(&targets.items[i]);
        buf_clear(&scratch);
        result = clis_from_id(spt_id_playlist, to, &scratch, err);
        if (result != status_ok) break;
        if (r->has_id && !str_eq(to, buf_str(&r->id))) continue;
        bool follows = false;
        result = clis_follows(s, to, &follows, err);
        if (result != status_ok) break;
        buf_clear(&to_dir);
        platform_path_join(&to_dir, buf_str(&imports), to);
        if (!follows) {
            result = platform_dir_remove_all(buf_str(&to_dir), err);
            if (result == status_ok) {
                buf_format(out, "Not following playlist '%.*s'. Deleted its import data in the cache folder...\n",
                           (int)to.len, to.ptr);
            }
            continue;
        }
        platform_buf_list_drop(&sources);
        platform_buf_list_init(&sources, s->a);
        result = clis_names(buf_str(&to_dir), &sources, err);
        for (size_t j = 0; result == status_ok && j < sources.len; j++) {
            str from = buf_str(&sources.items[j]);
            buf_clear(&scratch);
            result = clis_from_id(spt_id_playlist, from, &scratch, err);
            if (result == status_ok) result = clis_import(s, from, to, r->flag, out, err);
            if (result == status_ok) buf_put_byte(out, '\n');
        }
    }
    platform_buf_list_drop(&targets);
    platform_buf_list_drop(&sources);
    buf_drop(&to_dir);
    buf_drop(&scratch);
    buf_drop(&imports);
    return result;
}

// PlaylistCommand::Fork: a new playlist like the one given, then an import of it.
STATUS static enum status clis_fork(struct spt_cli_server *s, str id, struct buf *out, struct error *err) {
    struct buf endpoint;
    buf_init(&endpoint, s->a);
    buf_format(&endpoint, "playlists/%.*s", (int)id.len, id.ptr);
    yyjson_doc *doc = nullptr;
    enum status result = clis_web_json(s, buf_str(&endpoint), &doc, err);
    buf_drop(&endpoint);
    if (result != status_ok) {
        struct error cause = *err;
        error_set(err, "Cannot import from %.*s.: %s", (int)id.len, id.ptr, cause.text);
        return status_failed;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    str name = clis_json_str(yyjson_obj_get(root, "name"));
    str desc = clis_json_str(yyjson_obj_get(root, "description"));
    // rspotify leaves out a public that is none; spt_web_create_playlist always sends one
    bool public_ = yyjson_get_bool(yyjson_obj_get(root, "public"));
    bool collab = yyjson_get_bool(yyjson_obj_get(root, "collaborative"));
    struct spt_playlist created;
    result = spt_web_create_playlist(&s->client->web, name, public_, collab, desc.ptr == nullptr ? STR("") : desc,
                                     &created, err);
    yyjson_doc_free(doc);
    if (result != status_ok) return status_failed;
    str new_id = buf_str(&created.id.id);
    buf_format(out, "Forked %.*s.\nNew playlist: %.*s:%.*s\n", (int)id.len, id.ptr, (int)new_id.len, new_id.ptr,
               (int)created.name.len, created.name.ptr);
    result = clis_import(s, id, new_id, false, out, err);
    decl_drop(&spt_playlist_decl, &created);
    return result;
}

// PlaylistCommand::Edit: a track, or an album's tracks (its first page, as rspotify's album gave),
// added to or removed from the playlist.
STATUS static enum status clis_edit(struct spt_cli_server *s, const struct spt_cli_request *r, struct buf *out,
                                    struct error *err) {
    str playlist = buf_str(&r->id);
    const char *done = r->is_delete ? "removed from" : "added to";
    if (r->has_track) {
        str track = buf_str(&r->track);
        if (clis_playlist_items(s, !r->is_delete, playlist, &track, 1, err) != status_ok) return status_failed;
        buf_format(out, "Track '%.*s' %s playlist '%.*s'", (int)track.len, track.ptr, done, (int)playlist.len,
                   playlist.ptr);
        return status_ok;
    }
    if (!r->has_album) {
        error_set(err, "Either track_id or album_id must be provided");
        return status_failed;
    }
    struct buf endpoint;
    buf_init(&endpoint, s->a);
    buf_format(&endpoint, "albums/%.*s", (int)r->album.len, r->album.ptr);
    yyjson_doc *doc = nullptr;
    enum status result = clis_web_json(s, buf_str(&endpoint), &doc, err);
    buf_drop(&endpoint);
    if (result != status_ok) return status_failed;
    yyjson_val *root = yyjson_doc_get_root(doc);
    struct clis_tracks tracks = {.a = s->a};
    size_t i, max;
    yyjson_val *item;
    yyjson_arr_foreach(yyjson_obj_get(yyjson_obj_get(root, "tracks"), "items"), i, max, item) {
        str id = clis_json_str(yyjson_obj_get(item, "id"));
        if (id.ptr != nullptr) *DECL_PUSH(tracks, s->a) = (struct clis_track){id, {0}};
    }
    if (tracks.len > 0) {
        str *ids = ALLOC(s->a, str, tracks.len);
        for (size_t k = 0; k < tracks.len; k++) ids[k] = tracks.items[k].id;
        result = clis_playlist_items(s, !r->is_delete, playlist, ids, tracks.len, err);
        ALLOC_DROP(s->a, ids, tracks.len);
    }
    if (result == status_ok) {
        str name = clis_json_str(yyjson_obj_get(root, "name"));
        buf_format(out, "Album '%.*s' (%zu tracks) %s playlist '%.*s'", (int)name.len, name.ptr, tracks.len, done,
                   (int)playlist.len, playlist.ptr);
    }
    clis_tracks_drop(&tracks);
    yyjson_doc_free(doc);
    return result;
}

// ASCII white space, as str::trim takes it.
static bool clis_is_space(char c) {
    return c == ' ' || (c >= 9 && c <= 13);
}

// s without the white space around it (str::trim).
static str clis_trim(str s) {
    size_t start = 0, end = s.len;
    while (start < end && clis_is_space(s.ptr[start])) start++;
    while (end > start && clis_is_space(s.ptr[end - 1])) end--;
    return str_slice(s, start, end - start);
}

// handle_playlist_request: the user is asked for first, as the Rust did for every command.
STATUS static enum status clis_playlist(struct spt_cli_server *s, const struct spt_cli_request *r, struct buf *out,
                                        struct error *err) {
    struct spt_web *web = &s->client->web;
    struct spt_user user;
    if (spt_web_current_user(web, &user, err) != status_ok) return status_failed;
    decl_drop(&spt_user_decl, &user);
    str id = buf_str(&r->id);
    switch (r->playlist) {
    case spt_cli_playlist_new: {
        struct spt_playlist created;
        if (spt_web_create_playlist(web, buf_str(&r->text), r->flag, r->collab, buf_str(&r->desc), &created, err) !=
            status_ok) {
            return status_failed;
        }
        buf_format(out, "Playlist '%.*s' with id 'spotify:playlist:%.*s' was created.", (int)created.name.len,
                   created.name.ptr, (int)created.id.id.len, created.id.id.ptr);
        decl_drop(&spt_playlist_decl, &created);
        return status_ok;
    }
    case spt_cli_playlist_delete: {
        bool follows = false;
        if (clis_follows(s, id, &follows, err) != status_ok) {
            struct error cause = *err;
            error_set(err, "Could not find playlist '%.*s': %s", (int)id.len, id.ptr, cause.text);
            return status_failed;
        }
        if (!follows) {
            buf_format(out, "Playlist 'spotify:playlist:%.*s' was not followed by the user, nothing to be done.",
                       (int)id.len, id.ptr);
            return status_ok;
        }
        struct buf uri;
        buf_init(&uri, s->a);
        spt_id_uri(&uri, spt_id_playlist, id);
        enum status result = spt_web_library_remove(web, buf_str(&uri), err);
        buf_drop(&uri);
        if (result == status_ok) {
            buf_format(out, "Playlist 'spotify:playlist:%.*s' was deleted/unfollowed", (int)id.len, id.ptr);
        }
        return result;
    }
    case spt_cli_playlist_list: {
        struct spt_playlist_list list;
        if (spt_web_playlists(web, &list, err) != status_ok) return status_failed;
        struct buf lines;
        buf_init(&lines, s->a);
        for (size_t i = 0; i < list.items.len; i++) {
            const struct spt_playlist *p = &list.items.items[i];
            buf_format(&lines, "%.*s: %.*s\n", (int)p->id.id.len, p->id.id.ptr, (int)p->name.len, p->name.ptr);
        }
        buf_put(out, clis_trim(buf_str(&lines)));
        buf_drop(&lines);
        decl_drop(&spt_playlist_list_decl, &list);
        return status_ok;
    }
    case spt_cli_playlist_import: return clis_import(s, id, buf_str(&r->to), r->flag, out, err);
    case spt_cli_playlist_fork: return clis_fork(s, id, out, err);
    case spt_cli_playlist_sync: return clis_sync(s, r, out, err);
    case spt_cli_playlist_edit: return clis_edit(s, r, out, err);
    }
    error_set(err, "invalid playlist command");
    return status_failed;
}

// --- Requests ----------------------------------------------------------------------------------------

STATUS enum status spt_cli_handle_request(struct spt_cli_server *s, const struct spt_cli_request *r, struct buf *data,
                                          struct error *err) {
    switch (r->kind) {
    case spt_cli_get_key: return clis_get_key(s, r->key, data, err);
    case spt_cli_get_item: return clis_get_item(s, r, data, err);
    case spt_cli_playback: return clis_playback(s, r, err);
    case spt_cli_like: return clis_like(s, r->flag, err);
    case spt_cli_playlist: return clis_playlist(s, r, data, err);
    case spt_cli_search: return clis_search(s, buf_str(&r->text), data, err);
    case spt_cli_lyrics: return clis_lyrics(s, r, data, err);
    case spt_cli_quit:
        if (s->app != nullptr) {
            // the UI loop ends on its next tick, which puts the terminal back first
            spt_state_lock(&s->app->state);
            s->app->state.ui.is_running = false;
            spt_state_unlock(&s->app->state);
        } else {
            atomic_store(&s->quit, true);
        }
        return status_ok;
    }
    error_set(err, "invalid request");
    return status_failed;
}

// send_response: the answer's JSON in pieces of SPT_CLI_MAX_REQUEST bytes, then an empty one.
static void clis_send_response(struct spt_cli_server *s, bool ok, str data, struct platform_udp_peer to) {
    struct buf json;
    buf_init(&json, s->a);
    spt_cli_response_write(ok, data, &json);
    struct error err;
    bool sent = true;
    for (size_t at = 0; sent && at < json.len; at += SPT_CLI_MAX_REQUEST) {
        size_t n = json.len - at < SPT_CLI_MAX_REQUEST ? json.len - at : SPT_CLI_MAX_REQUEST;
        sent = platform_udp_send_to(&s->udp, to, (str){&json.ptr[at], n}, &err) == status_ok;
    }
    if (sent) (void)platform_udp_send_to(&s->udp, to, STR(""), &err);
    buf_drop(&json);
}

static void clis_answer(struct spt_cli_server *s, str request, struct platform_udp_peer from) {
    struct spt_cli_request r;
    spt_cli_request_init(&r, s->a);
    struct error err;
    if (spt_cli_request_read(request, &r, &err) != status_ok) {
        spt_log(spt_log_error, "Cannot deserialize the socket request: %s", err.text);
        spt_cli_request_drop(&r);
        return;
    }
    struct buf data;
    buf_init(&data, s->a);
    if (spt_cli_handle_request(s, &r, &data, &err) == status_ok) {
        clis_send_response(s, true, buf_str(&data), from);
    } else {
        spt_log(spt_log_error, "Failed to handle socket request: %s", err.text);
        buf_clear(&data);
        buf_format(&data, "Bad request: %s", err.text);
        clis_send_response(s, false, buf_str(&data), from);
    }
    spt_log(spt_log_info, "Successfully handled the socket request.");
    buf_drop(&data);
    spt_cli_request_drop(&r);
}

static void clis_run(void *arg) {
    struct spt_cli_server *s = arg;
    char *request = ALLOC(s->a, char, SPT_CLI_MAX_REQUEST);
    for (;;) {
        size_t got = 0;
        struct platform_udp_peer from;
        enum platform_udp_failure why = platform_udp_other;
        struct error err;
        if (platform_udp_receive(&s->udp, request, SPT_CLI_MAX_REQUEST, &got, &from, &why, &err) != status_ok) {
            if (why == platform_udp_stopped) break;
            // Windows' word that an answer's datagram found nobody (a subcommand gone) isn't news
            if (why != platform_udp_refused) spt_log(spt_log_warn, "Failed to receive from the socket: %s", err.text);
            continue;
        }
        if (got == 0) {
            // a subcommand asking whether an spt is here
            (void)platform_udp_send_to(&s->udp, from, STR(""), &err);
            continue;
        }
        clis_answer(s, (str){request, got}, from);
    }
    ALLOC_DROP(s->a, request, SPT_CLI_MAX_REQUEST);
}

// Answers on s->udp, bound or held, on a thread of its own.
STATUS static enum status clis_serve(struct spt_cli_server *s, struct error *err) {
    if (platform_thread_start(clis_run, s, 0, "spt-cli", &s->thread, err) != status_ok) {
        platform_udp_close(&s->udp);
        return status_failed;
    }
    s->bound = true;
    return status_ok;
}

STATUS enum status spt_cli_server_start(struct spt_cli_server *s, const struct spt_configs *configs,
                                        struct spt_client *client, struct spt_app *app, uint16_t port,
                                        struct allocator *a, struct error *err) {
    *s = (struct spt_cli_server){.a = a, .configs = configs, .client = client, .app = app};
    atomic_init(&s->quit, false);
    uint16_t bound = 0;
    bool in_use = false;
    if (platform_udp_bind(port, &s->udp, &bound, &in_use, err) != status_ok) return status_failed;
    s->port = bound;
    return clis_serve(s, err);
}

STATUS enum status spt_cli_server_hold(struct spt_cli_server *s, const struct spt_configs *configs,
                                       struct spt_client *client, struct spt_app *app, struct platform_handle h,
                                       struct allocator *a, struct error *err) {
    *s = (struct spt_cli_server){.a = a, .configs = configs, .client = client, .app = app};
    atomic_init(&s->quit, false);
    if (platform_udp_held(h, &s->udp, err) != status_ok) return status_failed;
    return clis_serve(s, err);
}

void spt_cli_server_stop(struct spt_cli_server *s) {
    if (!s->bound) return;
    // a socket that went to the new build in a move goes on there
    bool handed = s->app != nullptr && spt_saving_let_go_cli(&s->app->save);
    platform_udp_stop(&s->udp);
    platform_thread_join(s->thread);
    if (handed) {
        platform_udp_leave(&s->udp);
    } else {
        platform_udp_close(&s->udp);
    }
    s->bound = false;
    s->thread = nullptr;
}

void spt_cli_start_socket(void *ctx, struct spt_app *app) {
    struct spt_cli_server *s = ctx;
    uint16_t port = app->configs->app.client_port;
    struct error err;
    // a move's: the old build's socket, still bound at the port, which a new one couldn't bind yet
    struct platform_handle h;
    if (spt_saving_take_cli(&app->save, &h)) {
        if (spt_cli_server_hold(s, app->configs, &app->client, app, h, app->a, &err) == status_ok) {
            spt_log(spt_log_info, "Took the client socket across the move");
        } else {
            spt_log(spt_log_warn, "Failed to take the client socket across the move: %s", err.text);
            platform_handle_close(h);
        }
    }
    if (!s->bound) {
        spt_log(spt_log_info, "Starting a client socket at 127.0.0.1:%u", (unsigned)port);
        if (spt_cli_server_start(s, app->configs, &app->client, app, port, app->a, &err) != status_ok) {
            spt_log(spt_log_warn, "Failed to create a client socket for handling CLI commands: %s", err.text);
            return;
        }
    }
    spt_saving_keep_cli(&app->save, platform_udp_handle(&s->udp), &app->state);
}

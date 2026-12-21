// The last session as a record on the house's log (spotify-player 0.25.8's state/session.rs, SES-1020's P12b).
//
// Where it departs from state/session.rs:
// - The record is read and written through the house (spt_rec_last_session_update), which settles two writers
//   by the record's version: no file's modified time is watched (sync), as every PC reads the same record.
// - The place is written as the player says it changed (playing, paused, played out, seeked), not on a 10 s timer
//   (kb timer-where-event-exists); a session lost at once resumes from where it last started, paused or seeked.
// - state is kept, so the PC that takes the lease plays on as the one before played (the hub's ruling); a playback
//   left by a file the wad brings has none, and resumes paused, as the Rust's restore did.
// - A playback of a context is the session's whatever item plays in it: the player tells its item, not the
//   context, which Spirc holds alone (P12's finding 3).
#include "last_session.h"

#include <string.h>

// --- The edits

// Whether the track's URI is spotify:track:<id>.
static bool last_track_is(const struct spt_rec_saved_track *t, str uri) {
    static const char prefix[] = "spotify:track:";
    const size_t n = sizeof prefix - 1;
    return uri.len == n + t->id.len && memcmp(uri.ptr, prefix, n) == 0 &&
           memcmp(&uri.ptr[n], t->id.ptr, t->id.len) == 0;
}

// Whether the radio's tracks are the URIs, in order.
static bool last_radio_is(const struct spt_rec_saved_radio *radio, const str *uris, size_t count) {
    if (radio->tracks.len != count) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        if (!last_track_is(&radio->tracks.items[i], uris[i])) {
            return false;
        }
    }
    return true;
}

bool spt_last_session_edit_start(struct spt_rec_last_session *s, const struct spt_last_start *start) {
    struct spt_rec_saved_radio *radio = s->radio;
    if (radio != nullptr && !(start->is_tracks && last_radio_is(radio, start->uris, start->uri_count))) {
        radio = nullptr;
    }
    const str mode = s->continue_mode;
    *s = (struct spt_rec_last_session){.continue_mode = mode, .radio = radio, .state = spt_rec_session_playing};
    if (start->is_tracks) {
        s->uris.items = (str *)start->uris;
        s->uris.len = start->uri_count;
    } else {
        s->has_context_uri = true;
        s->context_uri = start->context_uri;
    }
    return true;
}

// Whether the playback is the session's (SavedSession::holds): its context, or one of its tracks.
bool spt_last_session_holds(const struct spt_rec_last_session *s, str current_uri) {
    if (s->has_context_uri) {
        return true;
    }
    for (size_t i = 0; i < s->uris.len; i++) {
        if (str_eq(s->uris.items[i], current_uri)) {
            return true;
        }
    }
    return false;
}

bool spt_last_session_edit_place(struct spt_rec_last_session *s, bool found, const struct spt_last_place *place) {
    if (!found || (!s->has_context_uri && s->uris.len == 0) || !spt_last_session_holds(s, place->current_uri)) {
        return false;
    }
    if (s->has_current_uri && str_eq(s->current_uri, place->current_uri) && s->progress_ms == place->progress_ms &&
        s->state == place->state) {
        return false;
    }
    s->has_current_uri = true;
    s->current_uri = place->current_uri;
    s->progress_ms = place->progress_ms;
    s->state = place->state;
    return true;
}

bool spt_last_place_of(const struct librespot_player_event *e, enum spt_rec_session_state now, struct buf *uri,
                       struct spt_last_place *place) {
    switch (e->kind) {
    case librespot_player_playing:
        place->state = spt_rec_session_playing;
        place->progress_ms = e->position_ms;
        break;
    case librespot_player_paused:
        place->state = spt_rec_session_paused;
        place->progress_ms = e->position_ms;
        break;
    case librespot_player_end_of_track:
        place->state = spt_rec_session_ended;
        place->progress_ms = 0;
        break;
    case librespot_player_seeked:
        place->state = now;
        place->progress_ms = e->position_ms;
        break;
    case librespot_player_play_request_id_changed:
    case librespot_player_stopped:
    case librespot_player_loading:
    case librespot_player_preloading:
    case librespot_player_time_to_preload_next_track:
    case librespot_player_unavailable:
    case librespot_player_volume_changed:
    case librespot_player_position_correction:
    case librespot_player_track_changed:
    case librespot_player_session_connected:
    case librespot_player_session_disconnected:
    case librespot_player_session_client_changed:
    case librespot_player_shuffle_changed:
    case librespot_player_repeat_changed:
    case librespot_player_auto_play_changed:
    case librespot_player_filter_explicit_content_changed:
        return false;
    }
    if (e->track_id.kind != librespot_uri_track && e->track_id.kind != librespot_uri_episode) {
        return false;
    }
    buf_clear(uri);
    librespot_spotify_uri_write(&e->track_id, uri);
    place->current_uri = buf_str(uri);
    return true;
}

// --- What the history and the play report say of a play

str spt_last_continue_label(str continue_mode) {
    if (str_eq(continue_mode, STR("SongRadio"))) {
        return STR("song radio");
    }
    if (str_eq(continue_mode, STR("Stop"))) {
        return STR("stop");
    }
    return STR("playlist radio");
}

void spt_last_session_describe(const struct spt_rec_last_session *s, str track_uri,
                               struct spt_history_describe *describe) {
    if (s->has_context_uri) {
        describe->context_uri = s->context_uri;
    }
    describe->has_continue_mode = true;
    describe->continue_mode = spt_last_continue_label(s->continue_mode);
    if (s->radio != nullptr) {
        describe->has_radio = true;
        describe->radio_uri = s->radio->uri;
        describe->radio_kind = s->radio->kind;
        for (size_t i = 0; i < s->uris.len; i++) {
            if (str_eq(s->uris.items[i], track_uri)) {
                describe->has_radio_position = true;
                describe->radio_position = (int64_t)i;
                break;
            }
        }
    }
}

// --- The resume

bool spt_last_session_resume(const struct spt_rec_last_session *s, struct librespot_load_request *out,
                             bool *then_next) {
    if (!s->has_context_uri && s->uris.len == 0) {
        return false;
    }
    const bool ended = s->state == spt_rec_session_ended;
    int64_t at = ended ? 0 : s->progress_ms;
    at = at < 0 ? 0 : at > (int64_t)UINT32_MAX ? (int64_t)UINT32_MAX : at;
    *out = (struct librespot_load_request){.is_tracks = !s->has_context_uri,
                                           .context_uri = s->has_context_uri ? s->context_uri : STR(""),
                                           .tracks = s->has_context_uri ? nullptr : s->uris.items,
                                           .track_count = s->has_context_uri ? 0 : s->uris.len,
                                           .start_playing = s->state != spt_rec_session_paused,
                                           .seek_to = (uint32_t)at};
    if (s->has_current_uri) {
        out->playing_track = (struct librespot_playing_track){.by = librespot_playing_track_uri, .text = s->current_uri};
    }
    *then_next = ended;
    return true;
}

// --- Over the host

static bool last_start_edit(void *ctx, struct spt_rec_last_session *record, bool found) {
    (void)found;
    return spt_last_session_edit_start(record, ctx);
}

static bool last_place_edit(void *ctx, struct spt_rec_last_session *record, bool found) {
    return spt_last_session_edit_place(record, found, ctx);
}

STATUS enum status spt_last_session_record_start(struct house_host *h, struct allocator *a,
                                                 const struct spt_last_start *start, struct error *err) {
    return spt_rec_last_session_update(h, a, STR(SPT_LAST_SESSION_KEY), last_start_edit, (void *)start, err);
}

STATUS enum status spt_last_session_record_place(struct house_host *h, struct allocator *a,
                                                 const struct spt_last_place *place, struct error *err) {
    return spt_rec_last_session_update(h, a, STR(SPT_LAST_SESSION_KEY), last_place_edit, (void *)place, err);
}

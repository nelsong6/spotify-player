// The last session as a record in spotify-player's database (spotify-player 0.25.8's state/session.rs, SES-1020's P12b).
//
// Where it departs from state/session.rs:
// - The record is changed where the database is, one change after another: no file's modified time is watched (sync), as
//   every PC reads the same record.
// - The place is written as the player says it changed (playing, paused, played out, seeked), not on a 10 s timer
//   (kb timer-where-event-exists), and as the session stops; one whose PC is lost at once resumes from where it last
//   started, paused or seeked.
// - state is kept, so the PC that takes the session plays on as the one before played (the hub's ruling); a playback
//   left by a file the wad brings has none, and resumes paused, as the Rust's restore did.
// - A playback of a context is the session's whatever item plays in it: the player tells its item, not the
//   context, which Spirc holds alone (P12's finding 3).
#include "last_session.h"

#include <string.h>

#define LAST_PACKET_MS 100 // a packet of a song's sound is 93 ms at most, and 23 in nearly all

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
    struct spt_rec_saved_radio *radio = start->radio != nullptr ? start->radio : s->radio;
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
    if (s->has_current_uri && str_eq(s->current_uri, place->current_uri) &&
        spt_last_place_stands(s->state, s->progress_ms, place)) {
        return false;
    }
    s->has_current_uri = true;
    s->current_uri = place->current_uri;
    s->progress_ms = place->progress_ms;
    s->state = place->state;
    return true;
}

bool spt_last_place_stands(enum spt_rec_session_state state, int64_t progress_ms, const struct spt_last_place *place) {
    const int64_t behind = progress_ms - place->progress_ms;
    return state == place->state &&
           (behind == 0 || (state == spt_rec_session_paused && behind > 0 && behind <= LAST_PACKET_MS));
}

bool spt_last_place_gone(str pc, str holder) {
    return pc.len > 0 && holder.len > 0 && !str_eq(pc, holder);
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

struct spt_last_place spt_last_place_later(const struct spt_last_place *last, uint64_t since_ms) {
    struct spt_last_place now = *last;
    if (last->state == spt_rec_session_playing) {
        now.progress_ms += (int64_t)since_ms;
    }
    return now;
}

struct spt_last_place spt_last_place_cut(const struct spt_last_place *last, uint64_t since_ms) {
    struct spt_last_place now = spt_last_place_later(last, since_ms);
    now.state = spt_rec_session_paused;
    return now;
}

// --- What the history and the play report say of a play

str spt_last_continue_label(str continue_mode) {
    return spt_continue_label(spt_last_continue_mode(continue_mode));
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

// --- The radio page and the continue mode

enum spt_continue_mode spt_last_continue_mode(str continue_mode) {
    for (size_t i = 0; i < spt_continue_mode_decl.word_count; i++) {
        if (str_eq(continue_mode, spt_continue_mode_decl.words[i])) {
            return (enum spt_continue_mode)i;
        }
    }
    return spt_continue_playlist_radio;
}

bool spt_last_session_edit_radio(struct spt_rec_last_session *s, bool found, struct spt_rec_saved_radio *radio) {
    if (!found || s->has_context_uri || !last_radio_is(radio, s->uris.items, s->uris.len)) {
        return false;
    }
    s->radio = radio;
    return true;
}

bool spt_last_session_edit_mode(struct spt_rec_last_session *s, enum spt_continue_mode mode) {
    if (spt_last_continue_mode(s->continue_mode) == mode) {
        return false;
    }
    s->continue_mode = spt_continue_mode_decl.words[mode];
    return true;
}

static struct spt_rec_saved_artist *last_artists_of(const struct spt_artist *from, size_t count,
                                                    struct allocator *arena) {
    struct spt_rec_saved_artist *artists = ALLOC_ZEROED(arena, struct spt_rec_saved_artist, count + 1);
    for (size_t i = 0; i < count; i++) {
        artists[i] = (struct spt_rec_saved_artist){.id = buf_str(&from[i].id.id), .name = buf_str(&from[i].name)};
    }
    return artists;
}

struct spt_rec_saved_radio *spt_last_radio_of(const struct spt_saved_radio *radio, struct allocator *arena) {
    struct spt_rec_saved_radio *r = ALLOC_ZEROED(arena, struct spt_rec_saved_radio, 1);
    *r = (struct spt_rec_saved_radio){.uri = buf_str(&radio->uri),
                                      .kind = buf_str(&radio->kind),
                                      .has_source_playlist = radio->source_playlist.some};
    if (radio->source_playlist.some) {
        r->source_playlist = buf_str(&radio->source_playlist.value);
    }
    r->tracks.items = ALLOC_ZEROED(arena, struct spt_rec_saved_track, radio->tracks.len + 1);
    r->tracks.len = radio->tracks.len;
    for (size_t i = 0; i < radio->tracks.len; i++) {
        const struct spt_track *t = &radio->tracks.items[i];
        struct spt_rec_saved_track *to = &r->tracks.items[i];
        *to = (struct spt_rec_saved_track){.id = buf_str(&t->id.id),
                                           .name = buf_str(&t->name),
                                           .duration_ms = spt_duration_ms(t->duration),
                                           .explicit = t->explicit_};
        to->artists.items = last_artists_of(t->artists.items, t->artists.len, arena);
        to->artists.len = t->artists.len;
        if (!t->album.some) {
            continue;
        }
        const struct spt_album *from = &t->album.value;
        to->album = ALLOC_ZEROED(arena, struct spt_rec_saved_album, 1);
        *to->album = (struct spt_rec_saved_album){.id = buf_str(&from->id.id),
                                                  .release_date = buf_str(&from->release_date),
                                                  .name = buf_str(&from->name),
                                                  .has_typ = from->typ.some,
                                                  .added_at = from->added_at};
        if (from->typ.some) {
            to->album->typ = spt_album_type_decl.words[from->typ.value];
        }
        to->album->artists.items = last_artists_of(from->artists.items, from->artists.len, arena);
        to->album->artists.len = from->artists.len;
    }
    return r;
}

static void last_text(struct buf *out, str text, struct allocator *a) {
    buf_init(out, a);
    buf_put(out, text);
}

static void last_track_saved(const struct spt_rec_saved_track *t, struct spt_track *out, struct allocator *a) {
    *out = (struct spt_track){.duration = spt_duration_from_ms(t->duration_ms), .explicit_ = t->explicit};
    last_text(&out->id.id, t->id, a);
    last_text(&out->name, t->name, a);
    for (size_t i = 0; i < t->artists.len; i++) {
        struct spt_artist *artist = DECL_PUSH(out->artists, a);
        last_text(&artist->id.id, t->artists.items[i].id, a);
        last_text(&artist->name, t->artists.items[i].name, a);
    }
    if (t->album == nullptr) {
        return;
    }
    out->album.some = true;
    struct spt_album *album = &out->album.value;
    album->added_at = t->album->added_at;
    last_text(&album->id.id, t->album->id, a);
    last_text(&album->release_date, t->album->release_date, a);
    last_text(&album->name, t->album->name, a);
    for (size_t i = 0; i < t->album->artists.len; i++) {
        struct spt_artist *artist = DECL_PUSH(album->artists, a);
        last_text(&artist->id.id, t->album->artists.items[i].id, a);
        last_text(&artist->name, t->album->artists.items[i].name, a);
    }
    for (size_t i = 0; t->album->has_typ && i < spt_album_type_decl.word_count; i++) {
        if (str_eq(t->album->typ, spt_album_type_decl.words[i])) {
            album->typ.some = true;
            album->typ.value = (enum spt_album_type)i;
        }
    }
}

void spt_last_session_saved(const struct spt_rec_last_session *s, struct spt_saved_session *out,
                            struct allocator *a) {
    *out = (struct spt_saved_session){.progress_ms = s->progress_ms,
                                      .continue_mode = spt_last_continue_mode(s->continue_mode)};
    out->context_uri.some = s->has_context_uri;
    if (s->has_context_uri) {
        last_text(&out->context_uri.value, s->context_uri, a);
    }
    for (size_t i = 0; i < s->uris.len; i++) {
        last_text(DECL_PUSH(out->uris, a), s->uris.items[i], a);
    }
    out->current_uri.some = s->has_current_uri;
    if (s->has_current_uri) {
        last_text(&out->current_uri.value, s->current_uri, a);
    }
    if (s->radio == nullptr) {
        return;
    }
    out->radio.some = true;
    struct spt_saved_radio *radio = &out->radio.value;
    last_text(&radio->uri, s->radio->uri, a);
    last_text(&radio->kind, s->radio->kind, a);
    for (size_t i = 0; i < s->radio->tracks.len; i++) {
        last_track_saved(&s->radio->tracks.items[i], DECL_PUSH(radio->tracks, a), a);
    }
    radio->source_playlist.some = s->radio->has_source_playlist;
    if (s->radio->has_source_playlist) {
        last_text(&radio->source_playlist.value, s->radio->source_playlist, a);
    }
}

str spt_last_session_source(const struct spt_rec_last_session *s) {
    if (s->radio != nullptr) {
        return s->radio->has_source_playlist ? s->radio->source_playlist : STR("");
    }
    if (s->has_context_uri && str_starts_with(s->context_uri, STR("spotify:playlist:"))) {
        return s->context_uri;
    }
    return STR("");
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

static struct librespot_playing_track last_song(str uri) {
    return (struct librespot_playing_track){
        .by = uri.len > 0 ? librespot_playing_track_uri : librespot_playing_track_none, .text = uri};
}

enum spt_rec_session_state spt_last_session_plays_on(const struct spt_rec_last_session *s,
                                                     const struct spt_rec_kept_playback *on,
                                                     struct librespot_load_request *load, bool *then_next) {
    bool same = s->has_context_uri && str_eq(s->context_uri, on->context_uri);
    for (size_t i = 0; !s->has_context_uri && i < s->uris.len && !same; i++) {
        same = str_eq(s->uris.items[i], on->song_uri);
    }
    if (!same) {
        return s->state;
    }
    load->context_options = librespot_load_options_options;
    load->shuffle = on->shuffle;
    load->shuffle_seed = on->shuffle_seed;
    load->shuffle_first = on->shuffle_first;
    load->repeat = on->repeat;
    load->repeat_track = on->repeat_song;
    load->queue = on->queue.items;
    load->queue_count = on->queue.len;

    const bool ended = s->state == spt_rec_session_ended;
    const bool queued = on->queue_plays && on->queue.len > 0;
    const bool newer = !ended && s->has_current_uri && !str_eq(s->current_uri, on->song_uri);
    size_t at = 0; // which of the queue's songs the newer record's is; the queue's length: none
    while (newer && at < on->queue.len && !str_eq(s->current_uri, on->queue.items[at])) {
        at++;
    }
    enum spt_rec_session_state state = s->state;
    if (newer && at < on->queue.len && (at > 0 || !queued)) { // those before it have played
        load->playing_track = last_song(on->song_uri);
        load->queue_plays = true;
        load->queue = &on->queue.items[at];
        load->queue_count = on->queue.len - at;
    } else if (newer && queued && at > 0) { // the queue's first has played
        load->queue = &on->queue.items[1];
        load->queue_count = on->queue.len - 1;
    } else if (queued) {
        const bool played = on->queue_state == spt_rec_session_ended;
        const int64_t from = played || on->queue_ms < 0 ? 0 : on->queue_ms;
        state = on->queue_state;
        load->playing_track = last_song(on->song_uri);
        load->queue_plays = true;
        load->seek_to = from > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)from;
        load->start_playing = state != spt_rec_session_paused;
        *then_next = played;
    } else if (ended && !str_eq(s->current_uri, on->song_uri)) {
        load->playing_track = last_song(on->song_uri);
        *then_next = false;
    }
    if (on->repeat_song) {
        *then_next = false;
    }
    return state;
}

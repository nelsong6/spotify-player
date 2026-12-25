// The OS's media controls (media.h): media_control.rs.
#include "media.h"

#include "utils.h"

// How often what plays is given to the OS (start_event_watcher's refresh_duration).
#define MEDIA_REFRESH_MS ((uint64_t)1000)

// souvlaki's MediaControlEvent's name for the event, as the Rust's log line printed it.
static const char *media_event_name(enum platform_media_action action) {
    switch (action) {
    case platform_media_play: return "Play";
    case platform_media_pause: return "Pause";
    case platform_media_toggle: return "Toggle";
    case platform_media_stop: return "Stop";
    case platform_media_next: return "Next";
    case platform_media_previous: return "Previous";
    case platform_media_seek_by: return "SeekBy";
    case platform_media_set_position: return "SetPosition";
    case platform_media_set_volume: return "SetVolume";
    case platform_media_open_uri: return "OpenUri";
    case platform_media_raise: return "Raise";
    case platform_media_quit: return "Quit";
    }
    return "?";
}

// (volume * 100.0) as u8: Rust's cast saturates, and NaN is 0.
static uint8_t media_volume(double volume) {
    double v = volume * 100.0;
    if (!(v > 0)) return 0;
    if (v >= 255) return 255;
    return (uint8_t)v;
}

// OpenUri's "spotify:<type>:<id>", as a playback of the album, playlist or show, or of the one track
// or episode; false for anything else. Parts after a further ':' are left out, as split(':') did.
static bool media_open_uri(str uri, struct spt_player_request *p, struct allocator *a) {
    str parts[3] = {0};
    size_t n = 0;
    size_t start = 0;
    for (size_t i = 0; i <= uri.len && n < 3; i++) {
        if (i < uri.len && uri.ptr[i] != ':') continue;
        parts[n] = (str){&uri.ptr[start], i - start};
        n++;
        start = i + 1;
    }
    if (n < 3 || !str_eq(parts[0], STR("spotify"))) return false;
    str word = parts[1];
    str id = parts[2];
    struct spt_playback_start s = {0};
    if (str_eq(word, STR("album")) || str_eq(word, STR("playlist")) || str_eq(word, STR("show"))) {
        enum spt_id_type type = str_eq(word, STR("album")) ? spt_id_album
                                : str_eq(word, STR("show")) ? spt_id_show
                                                            : spt_id_playlist;
        if (!spt_id_is_valid(type, id)) return false;
        enum spt_context_kind kind = type == spt_id_album  ? spt_context_album
                                     : type == spt_id_show ? spt_context_show
                                                           : spt_context_playlist;
        spt_context_id_set(&s.context, kind, id, a);
    } else if (str_eq(word, STR("track")) || str_eq(word, STR("episode"))) {
        enum spt_id_type type = str_eq(word, STR("track")) ? spt_id_track : spt_id_episode;
        if (!spt_id_is_valid(type, id)) return false;
        s.is_uris = true;
        struct buf *one = DECL_PUSH(s.uris, a);
        buf_init(one, a);
        spt_id_uri(one, type, id);
    } else {
        return false;
    }
    *p = (struct spt_player_request){.kind = spt_player_start_playback, .start = {true, s}};
    return true;
}

bool spt_media_request(const struct platform_media_event *e, struct spt_client_request *out, struct allocator *a) {
    struct spt_player_request p = {0};
    switch (e->action) {
    case platform_media_play: p.kind = spt_player_resume; break;
    case platform_media_pause: p.kind = spt_player_pause; break;
    case platform_media_toggle: p.kind = spt_player_resume_pause; break;
    case platform_media_next: p.kind = spt_player_next; break;
    case platform_media_previous: p.kind = spt_player_previous; break;
    case platform_media_set_position:
        p.kind = spt_player_seek;
        p.seek_ms = (int64_t)e->position_ms;
        break;
    case platform_media_set_volume:
        p.kind = spt_player_volume;
        p.volume = media_volume(e->volume);
        break;
    case platform_media_open_uri:
        if (!media_open_uri(e->uri, &p, a)) return false;
        break;
    case platform_media_stop:
    case platform_media_seek_by:
    case platform_media_raise:
    case platform_media_quit: return false;
    }
    *out = (struct spt_client_request){.kind = spt_request_player, .player = {true, p}};
    return true;
}

// The item's "name/album" (or "name/show"); false for an item the panel shows nothing of.
static bool media_info(const struct spt_playback *p, struct buf *info) {
    const struct spt_playable *item = &p->item;
    if (!p->has_item || item->kind == spt_playable_unknown) return false;
    bool track = item->kind == spt_playable_track;
    buf_put(info, buf_str(track ? &item->track.name : &item->episode.name));
    buf_put_byte(info, '/');
    if (track && item->track.album.some) buf_put(info, buf_str(&item->track.album.value.name));
    if (!track && item->episode.show.some) buf_put(info, buf_str(&item->episode.show.value.name));
    return true;
}

bool spt_media_metadata(const struct spt_playback *p, struct buf *info, struct buf *artist, struct buf *cover,
                        struct platform_media_metadata *out) {
    const struct spt_playable *item = &p->item;
    *out = (struct platform_media_metadata){0};
    if (!media_info(p, info)) return false;
    if (item->kind == spt_playable_track) {
        out->title = buf_str(&item->track.name);
        if (item->track.album.some) out->album = buf_str(&item->track.album.value.name);
        spt_track_artists_info(artist, &item->track);
        out->has_duration = true;
        out->duration_ms = (uint64_t)spt_duration_ms(item->track.duration);
    } else if (item->kind == spt_playable_episode) {
        out->title = buf_str(&item->episode.name);
        if (item->episode.show.some) out->album = buf_str(&item->episode.show.value.name);
        buf_put(artist, buf_str(&item->publisher));
        out->has_duration = true;
        out->duration_ms = (uint64_t)spt_duration_ms(item->episode.duration);
    } else {
        return false;
    }
    out->artist = buf_str(artist);
    if (spt_playback_cover_url(p, cover)) out->cover_url = buf_str(cover);
    return true;
}

// An event from the OS, on its thread: the request it asks for, to the client.
static void media_act(void *context, const struct platform_media_event *e) {
    struct spt_media *m = context;
    spt_log(spt_log_info, "Got a media control event: %s", media_event_name(e->action));
    struct spt_client_request r;
    if (spt_media_request(e, &r, m->a)) spt_client_send(m->client, &r);
}

STATUS enum status spt_media_open(struct spt_media *m, struct spt_client *client, str bus_address,
                                  struct allocator *a, struct error *err) {
    *m = (struct spt_media){.a = a, .client = client};
    buf_init(&m->info, a);
    spt_log(spt_log_info, "Initializing application's media control event watcher...");
    struct platform_media_config config = {
        .dbus_name = STR("spotify_player"), .display_name = STR("Spotify Player"), .bus_address = bus_address};
    struct platform_media_hooks hooks = {.act = media_act, .context = m};
    if (platform_media_open(&config, hooks, &m->controls, err) != status_ok) {
        buf_drop(&m->info);
        *m = (struct spt_media){0};
        return status_failed;
    }
    // as the Rust: playing from the start, which macOS's panel needed to show the metadata
    platform_media_set_playback(m->controls, platform_media_playing, false, 0);
    return status_ok;
}

uint64_t spt_media_update(struct spt_media *m, const struct spt_player_state *p, uint64_t now_ms) {
    if (m->controls == nullptr) return UINT64_MAX;
    if (m->given && now_ms - m->given_ms < MEDIA_REFRESH_MS) return m->given_ms + MEDIA_REFRESH_MS;
    m->given = true;
    m->given_ms = now_ms;
    if (spt_player_currently_playing(p) == nullptr) return UINT64_MAX;
    const uint64_t again = p->playback.is_playing ? now_ms + MEDIA_REFRESH_MS : UINT64_MAX;
    int64_t ms = 0;
    bool has_progress = spt_player_progress_ms(p, now_ms, &ms) && ms >= 0;
    enum platform_media_playback playback = p->playback.is_playing ? platform_media_playing : platform_media_paused;
    platform_media_set_playback(m->controls, playback, has_progress, has_progress ? (uint64_t)ms : 0);
    struct buf info;
    buf_init(&info, m->a);
    // only when the item's name or album changed, as the Rust's prev_info
    bool changed = media_info(&p->playback, &info) && !str_eq(buf_str(&info), buf_str(&m->info));
    buf_drop(&info);
    if (!changed) return again;
    struct buf artist, cover;
    buf_init(&info, m->a);
    buf_init(&artist, m->a);
    buf_init(&cover, m->a);
    struct platform_media_metadata md;
    if (spt_media_metadata(&p->playback, &info, &artist, &cover, &md)) {
        platform_media_set_metadata(m->controls, &md);
        buf_clear(&m->info);
        buf_put(&m->info, buf_str(&info));
    }
    buf_drop(&cover);
    buf_drop(&artist);
    buf_drop(&info);
    return again;
}

void spt_media_close(struct spt_media *m) {
    if (m->controls == nullptr) return;
    platform_media_close(m->controls);
    buf_drop(&m->info);
    *m = (struct spt_media){0};
}

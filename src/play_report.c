// The session's plays reported to Spotify (spotify-player 0.25.8's play_report.rs, SES-1020's P12).
#include "play_report.h"

#include "base/codec.h"
#include "platform/core.h"
#include "utils.h"

#include <string.h>

static const str report_events_uri = STR("hm://event-service/v1/events");

void spt_play_report_init(struct spt_play_report *r, struct allocator *a, str device_id,
                          struct spt_play_report_send send) {
    *r = (struct spt_play_report){.a = a, .send = send, .now_ms = platform_timer_ms, .unix_ms = platform_unix_ms};
    buf_init(&r->device_id, a);
    buf_put(&r->device_id, device_id);
}

void spt_play_report_drop(struct spt_play_report *r) {
    buf_drop(&r->device_id);
}

static uint64_t report_played_ms(const struct spt_play_report *r) {
    return r->played_ms + (r->playing ? r->now_ms() - r->playing_since : 0);
}

static bool report_same_track(const struct librespot_spotify_uri *a, const struct librespot_spotify_uri *b) {
    return a->kind == b->kind && memcmp(a->id, b->id, sizeof a->id) == 0;
}

// 16 random bytes in lowercase hex, appended.
static void report_random_hex(struct buf *out) {
    uint8_t bytes[16] = {};
    struct error err;
    if (platform_random(bytes, sizeof bytes, &err) != status_ok) {
        spt_log(spt_log_warn, "The OS gave no random bytes for a play's report: %s", error_text(&err).ptr);
    }
    hex_encode(out, (str){(const char *)bytes, sizeof bytes});
}

// The fields joined by tabs, sent.
STATUS static enum status report_send(struct spt_play_report *r, const str *fields, size_t count, struct error *err) {
    struct buf event;
    buf_init(&event, r->a);
    for (size_t i = 0; i < count; i++) {
        if (i > 0) {
            buf_put_byte(&event, '\t');
        }
        buf_put(&event, fields[i]);
    }
    enum status result = r->send.send(r->send.ctx, buf_str(&event), err);
    buf_drop(&event);
    return result;
}

// PlayReporter::report: the new session, the new playback and the track's transition, field for field as in
// librespot-java's events.
STATUS static enum status report_play(struct spt_play_report *r, str context_uri, uint64_t played_ms, str reason_end,
                                      struct error *err) {
    struct buf gid, session_id, playback_id, now, played, duration, context_url, sequence, started_at, uri;
    struct buf *bufs[] = {&gid, &session_id, &playback_id, &now, &played, &duration, &context_url, &sequence,
                          &started_at, &uri};
    for (size_t i = 0; i < sizeof bufs / sizeof bufs[0]; i++) {
        buf_init(bufs[i], r->a);
    }
    librespot_spotify_id_to_base16(r->track.id, &gid);
    report_random_hex(&session_id);
    report_random_hex(&playback_id);
    buf_format(&now, "%lld", (long long)r->unix_ms());
    buf_format(&played, "%llu", (unsigned long long)played_ms);
    buf_format(&duration, "%u", (unsigned)r->duration_ms);
    buf_format(&context_url, "context://%.*s", (int)context_uri.len, context_uri.ptr);
    r->sequence++;
    buf_format(&sequence, "%u", (unsigned)r->sequence);
    buf_format(&started_at, "%lld", (long long)r->started_at_ms);
    str device = buf_str(&r->device_id);
    const str new_session[] = {STR("557"), STR("3"),     buf_str(&session_id), context_uri, context_uri,
                               buf_str(&now), STR(""), STR("0"),           buf_str(&context_url)};
    const str new_playback[] = {STR("558"), STR("1"), buf_str(&playback_id), buf_str(&session_id), buf_str(&now)};
    str p = buf_str(&played);
    const str track_transition[] = {
        STR("12"), STR("38"), buf_str(&sequence), device, buf_str(&playback_id), STR("00000000000000000000000000000000"),
        STR("playlist"), STR("clickrow"), STR("playlist"), reason_end,
        STR("4800000"), STR("4800000"), p, p, buf_str(&duration),
        STR("0"), STR("0"), STR("0"), STR("0"), STR("0"), STR("0"),
        STR("0"), STR("-1"), STR("context"), STR("10"), STR("0"),
        STR("0"), STR("0"), STR("0"), STR("0"),
        p, p, STR("0"), STR("160000"),
        context_uri, STR("vorbis"), buf_str(&gid), STR(""),
        STR("0"), buf_str(&started_at), STR("0"),
        STR("context"), STR(""), STR(""),
        STR("com.spotify"), reason_end, STR("none"),
        device, STR("na"), STR("none"),
    };
    enum status result = report_send(r, new_session, sizeof new_session / sizeof new_session[0], err);
    if (result == status_ok) {
        result = report_send(r, new_playback, sizeof new_playback / sizeof new_playback[0], err);
    }
    if (result == status_ok) {
        result = report_send(r, track_transition, sizeof track_transition / sizeof track_transition[0], err);
    }
    if (result == status_ok) {
        librespot_spotify_uri_write(&r->track, &uri);
        spt_log(spt_log_info, "Reported a play of %.*s (%llums, %.*s) from %.*s", (int)buf_str(&uri).len,
                buf_str(&uri).ptr, (unsigned long long)played_ms, (int)reason_end.len, reason_end.ptr,
                (int)context_uri.len, context_uri.ptr);
    }
    for (size_t i = 0; i < sizeof bufs / sizeof bufs[0]; i++) {
        buf_drop(bufs[i]);
    }
    return result;
}

// PlayReporter::finish.
static void report_finish(struct spt_play_report *r, str context_uri, str reason_end) {
    if (!r->listening) {
        return;
    }
    r->listening = false;
    uint64_t played_ms = report_played_ms(r);
    if (!str_eq(reason_end, STR("trackdone")) && played_ms < spt_play_report_min_played_ms) {
        return;
    }
    // only songs show in the listening history
    if (r->track.kind != librespot_uri_track) {
        return;
    }
    struct error err;
    if (report_play(r, context_uri, played_ms, reason_end, &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to report a play to Spotify: %s", error_text(&err).ptr);
    }
}

void spt_play_report_handle(struct spt_play_report *r, const struct librespot_player_event *e, str context_uri) {
    switch (e->kind) {
    case librespot_player_track_changed:
        if (r->listening && e->audio_item != nullptr && report_same_track(&r->track, &e->audio_item->track_id)) {
            r->duration_ms = e->audio_item->duration_ms;
        }
        break;
    case librespot_player_playing:
        if (r->listening && !report_same_track(&r->track, &e->track_id)) {
            report_finish(r, context_uri, STR("fwdbtn"));
        }
        if (!r->listening) {
            r->listening = true;
            r->track = (struct librespot_spotify_uri){.kind = e->track_id.kind};
            memcpy(r->track.id, e->track_id.id, sizeof r->track.id);
            r->started_at_ms = r->unix_ms();
            r->duration_ms = 0;
            r->played_ms = 0;
            r->playing = false;
        }
        if (!r->playing) {
            r->playing = true;
            r->playing_since = r->now_ms();
        }
        break;
    case librespot_player_paused:
        if (r->listening) {
            r->played_ms = report_played_ms(r);
            r->playing = false;
        }
        break;
    case librespot_player_end_of_track:
        report_finish(r, context_uri, STR("trackdone"));
        break;
    case librespot_player_stopped:
        report_finish(r, context_uri, STR("endplay"));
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
    case librespot_player_session_disconnected:
    case librespot_player_session_client_changed:
    case librespot_player_shuffle_changed:
    case librespot_player_repeat_changed:
    case librespot_player_auto_play_changed:
    case librespot_player_filter_explicit_content_changed:
        break;
    }
}

STATUS enum status spt_play_report_post(void *ctx, str event, struct error *err) {
    struct spt_play_report_post *p = ctx;
    struct buf stamp;
    buf_init(&stamp, p->a);
    buf_format(&stamp, "%lld", (long long)platform_unix_ms());
    const struct librespot_mercury_field fields[] = {{STR("Accept-Language"), STR("en")},
                                                     {STR("X-ClientTimeStamp"), buf_str(&stamp)}};
    const struct librespot_mercury_request request = {.method = STR("POST"),
                                                      .uri = report_events_uri,
                                                      .fields = fields,
                                                      .field_count = sizeof fields / sizeof fields[0],
                                                      .parts = &event,
                                                      .part_count = 1};
    struct librespot_mercury_response response;
    librespot_mercury_response_init(&response, p->a);
    enum status result = librespot_mercury_request(p->session, &request, p->limit_ms, nullptr, &response, err);
    librespot_mercury_response_drop(&response);
    buf_drop(&stamp);
    return result;
}

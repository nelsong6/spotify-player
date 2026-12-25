// Drive and follow (spotify-player 0.25.8's follow.rs, SES-1020's P12b).
//
// Where it departs from follow.rs:
// - The player playing along is checked against the followed device at each cluster update, not on a 5 s timer as
//   well (kb timer-where-event-exists): it seeks when an update finds it drifted.
// - Our speaker is the session's device name, as the Rust's two slots shared it.
#include "follow.h"

#include "utils.h"

// --- The decisions

bool spt_follows(bool following, enum spt_seen seen) {
    switch (seen) {
    case spt_seen_radio:
        return false;
    case spt_seen_other_on_our_speaker:
        return true;
    case spt_seen_leftover_on_our_speaker:
    case spt_seen_elsewhere:
        return following;
    }
    return following;
}

int64_t spt_follow_position(const struct spt_remote *last, str track_uri, const struct spt_follow_report *reported,
                            bool is_playing, int64_t now) {
    const int64_t recent_ms = 5000; // how far a report's moment may lag its arrival and still be taken as given
    const bool new_report = last == nullptr || !str_eq(buf_str(&last->track_uri), track_uri) ||
                            last->is_playing != is_playing || last->reported_position_ms != reported->position_ms ||
                            last->reported_at != reported->at;
    int64_t position = 0;
    if (new_report) {
        const int64_t lag = now - reported->at;
        position = is_playing && lag >= 0 && lag <= recent_ms ? reported->position_ms + lag : reported->position_ms;
    } else {
        const int64_t elapsed = last->is_playing ? now - last->at_ms : 0;
        position = last->position_ms + (elapsed > 0 ? elapsed : 0);
    }
    if (position < 0) {
        position = 0;
    }
    if (reported->duration_ms > 0 && position > reported->duration_ms) {
        position = reported->duration_ms;
    }
    return position;
}

// SavedSession::holds_uris: the playback is the session's: its context, or one of its tracks.
static bool follow_held(const struct spt_rec_last_session *s, str context_uri, str track_uri) {
    if (s == nullptr) {
        return false;
    }
    if (s->has_context_uri) {
        return context_uri.len > 0 && str_eq(context_uri, s->context_uri);
    }
    for (size_t i = 0; i < s->uris.len; i++) {
        if (str_eq(s->uris.items[i], track_uri)) {
            return true;
        }
    }
    return false;
}

static void remote_init(struct spt_remote *r, struct allocator *a) {
    *r = (struct spt_remote){};
    buf_init(&r->device, a);
    buf_init(&r->context_uri, a);
    buf_init(&r->track_uri, a);
}

static void remote_drop(struct spt_remote *r) {
    buf_drop(&r->track_uri);
    buf_drop(&r->context_uri);
    buf_drop(&r->device);
}

void spt_follow_init(struct spt_follow *f, struct allocator *a) {
    *f = (struct spt_follow){.a = a};
    remote_init(&f->remote, a);
}

void spt_follow_drop(struct spt_follow *f) {
    remote_drop(&f->remote);
}

void spt_follow_start(struct spt_follow *f) {
    f->following = true;
    spt_log(spt_log_info, "Following Spotify, as a PC asked");
}

bool spt_follow_handle(struct spt_follow *f, const struct librespot_cluster_view *v, str own_name,
                       const struct spt_rec_last_session *saved, int64_t now, struct spt_last_place *place) {
    const str device = v->has_device ? v->device_name : STR("");
    const bool ours = str_eq(device, own_name);
    const bool is_playing = v->is_playing && !v->is_paused;
    const struct spt_follow_report reported = {
        .position_ms = v->position_as_of_timestamp, .at = v->timestamp, .duration_ms = v->duration};
    const bool held = follow_held(saved, v->context_uri, v->track_uri);
    const int64_t position =
        spt_follow_position(f->has_remote ? &f->remote : nullptr, v->track_uri, &reported, is_playing, now);

    struct spt_remote *r = &f->remote;
    f->has_remote = true;
    buf_clear(&r->device);
    buf_put(&r->device, device);
    buf_clear(&r->context_uri);
    buf_put(&r->context_uri, v->context_uri);
    buf_clear(&r->track_uri);
    buf_put(&r->track_uri, v->track_uri);
    r->position_ms = position;
    r->at_ms = now;
    r->is_playing = is_playing;
    r->has_volume = v->has_device;
    r->volume = (uint32_t)((uint64_t)v->volume * 100U / 65535U);
    r->reported_position_ms = reported.position_ms;
    r->reported_at = reported.at;

    const enum spt_seen seen = !ours        ? spt_seen_elsewhere
                               : held       ? spt_seen_radio
                               : is_playing ? spt_seen_other_on_our_speaker
                                            : spt_seen_leftover_on_our_speaker;
    const bool following = spt_follows(f->following, seen);
    if (following != f->following) {
        if (following) {
            spt_log(spt_log_info, "Following %.*s: something else drives Spotify", (int)device.len, device.ptr);
        } else {
            spt_log(spt_log_info, "spt drives the session again");
        }
    }
    f->following = following;
    // Catching up: Spotify playing inside the radio while the session follows moves the radio on. It is paused there for
    // this session, which doesn't play it: the next one would, by itself, once the other device has gone.
    if (following && held) {
        *place = (struct spt_last_place){
            .current_uri = buf_str(&r->track_uri), .progress_ms = position, .state = spt_rec_session_paused};
        return true;
    }
    return false;
}

// --- Playing along

void spt_along_init(struct spt_along *a, struct allocator *alloc) {
    *a = (struct spt_along){};
    buf_init(&a->track_uri, alloc);
}

void spt_along_drop(struct spt_along *a) {
    buf_drop(&a->track_uri);
}

void spt_along_stopped(struct spt_along *a) {
    a->active = false;
}

// Where the player playing along is at now.
static int64_t along_position_at(const struct spt_along *a, int64_t now) {
    const int64_t elapsed = a->is_playing ? now - a->at_ms : 0;
    return a->position_ms + (elapsed > 0 ? elapsed : 0);
}

static void along_at(struct spt_along *a, const struct spt_remote *r, int64_t position_ms, int64_t now) {
    a->active = true;
    buf_clear(&a->track_uri);
    buf_put(&a->track_uri, buf_str(&r->track_uri));
    a->position_ms = position_ms;
    a->at_ms = now;
    a->is_playing = r->is_playing;
}

static uint32_t along_ms(int64_t ms) {
    return ms < 0 ? 0 : ms > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

void spt_along_step(struct spt_along *a, const struct spt_follow *f, str own_name, int64_t now,
                    struct spt_along_do *out) {
    const int64_t drift_ms = 3000; // how far the player may drift from the followed device before it seeks
    *out = (struct spt_along_do){};
    const struct spt_remote *r = &f->remote;
    const bool wanted = f->has_remote && f->following && !str_eq(buf_str(&r->device), own_name);
    if (!wanted) {
        out->stop = a->active;
        a->active = false;
        return;
    }
    int64_t target = r->position_ms + (r->is_playing && now > r->at_ms ? now - r->at_ms : 0);
    target = target < 0 ? 0 : target;
    if (!a->active || !str_eq(buf_str(&a->track_uri), buf_str(&r->track_uri))) {
        spt_log(spt_log_info, "Playing along with %.*s: %.*s from %lld ms", (int)buf_str(&r->device).len,
                buf_str(&r->device).ptr, (int)buf_str(&r->track_uri).len, buf_str(&r->track_uri).ptr, (long long)target);
        along_at(a, r, target, now);
        out->load = true;
        out->track_uri = buf_str(&a->track_uri);
        out->position_ms = along_ms(target);
        out->play = r->is_playing;
        return;
    }
    const int64_t gap = along_position_at(a, now) - target;
    const bool drifted = gap > drift_ms || gap < -drift_ms;
    const bool toggled = a->is_playing != r->is_playing;
    if (drifted) {
        out->seek = true;
        out->position_ms = along_ms(target);
    }
    if (toggled) {
        out->play = r->is_playing;
        out->pause = !r->is_playing;
    }
    if (drifted || toggled) {
        along_at(a, r, target, now);
    }
}

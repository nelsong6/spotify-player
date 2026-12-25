// When the music session may be stopped for another PC or another release (not_yet.h).
#include "not_yet.h"

#include "cast_serve.h"
#include "session_app.h"

#include <house_backend_pc.h>

static_assert(SPT_NOT_YET_BETWEEN_MS < HOUSE_JOB_NOT_YET_MS);
static_assert(SPT_NOT_YET_HEARD_MS < SPT_CAST_BUFFER_MS && SPT_NOT_YET_HEARD_MS < SPT_NOT_YET_BETWEEN_MS);

void spt_not_yet_init(struct spt_not_yet *n, struct lang_world *world) {
    *n = (struct spt_not_yet){.world = world};
    platform_mutex_init(&n->lock);
}

static void song_plays(struct spt_not_yet_song *s, uint64_t id, uint64_t now_ms) {
    if (!s->plays || s->id != id || s->over_ms != 0) {
        *s = (struct spt_not_yet_song){.plays = true, .id = id, .since_ms = now_ms, .changed_ms = now_ms};
    }
}

static void song_rests(struct spt_not_yet_song *s, uint64_t now_ms) {
    if (s->plays) {
        s->plays = false;
        s->over_ms = 0;
        s->changed_ms = now_ms;
    }
}

void spt_not_yet_event(struct spt_not_yet *n, const struct librespot_player_event *e, uint64_t now_ms) {
    bool quiet = false;
    if (!spt_session_quiet_of(e, &quiet)) {
        return;
    }
    platform_mutex_lock(&n->lock);
    if (e->kind == librespot_player_end_of_track && n->radio.plays) {
        n->radio.over_ms = now_ms;
    } else if (quiet) {
        song_rests(&n->radio, now_ms);
    } else {
        song_plays(&n->radio, e->play_request_id, now_ms);
    }
    platform_mutex_unlock(&n->lock);
}

void spt_not_yet_along_loads(struct spt_not_yet *n, bool plays, uint64_t now_ms) {
    platform_mutex_lock(&n->lock);
    song_rests(&n->along, now_ms);
    n->along.id++;
    if (plays) {
        song_plays(&n->along, n->along.id, now_ms);
    }
    platform_mutex_unlock(&n->lock);
}

void spt_not_yet_along(struct spt_not_yet *n, bool plays, uint64_t now_ms) {
    platform_mutex_lock(&n->lock);
    if (plays) {
        song_plays(&n->along, n->along.id, now_ms);
    } else {
        song_rests(&n->along, now_ms);
    }
    platform_mutex_unlock(&n->lock);
}

void spt_not_yet_over(struct spt_not_yet *n, uint64_t now_ms) {
    platform_mutex_lock(&n->lock);
    song_rests(&n->radio, now_ms);
    song_rests(&n->along, now_ms);
    platform_mutex_unlock(&n->lock);
}

static bool song_may_end(const struct spt_not_yet_song *s, uint64_t asked_ms) {
    return !s->plays || s->changed_ms >= asked_ms;
}

bool spt_not_yet_may_end(struct spt_not_yet *n, uint64_t asked_ms) {
    platform_mutex_lock(&n->lock);
    const bool may = song_may_end(&n->radio, asked_ms) && song_may_end(&n->along, asked_ms);
    platform_mutex_unlock(&n->lock);
    return may;
}

// Whether a restart now would take the song: and when that changes with nothing else happening, in *next.
static bool song_is_taken(struct spt_not_yet_song *s, uint64_t now_ms, uint64_t *next) {
    if (s->over_ms != 0 && now_ms >= s->over_ms + SPT_NOT_YET_HEARD_MS) {
        song_rests(s, now_ms); // none followed
    }
    if (!s->plays) {
        return false;
    }
    const uint64_t heard = (s->over_ms != 0 ? s->over_ms : s->since_ms) + SPT_NOT_YET_HEARD_MS;
    if (now_ms < heard) {
        *next = heard < *next ? heard : *next;
        return true;
    }
    const uint64_t from = s->since_ms + SPT_NOT_YET_BETWEEN_MS;
    const uint64_t to = s->since_ms + HOUSE_JOB_NOT_YET_MS;
    const uint64_t at = now_ms < from ? from : now_ms < to ? to : retry_no_limit;
    *next = at < *next ? at : *next;
    return now_ms >= from && now_ms < to;
}

uint64_t spt_not_yet_tell(struct spt_not_yet *n, uint64_t now_ms) {
    uint64_t next = retry_no_limit;
    platform_mutex_lock(&n->lock);
    const bool radio = song_is_taken(&n->radio, now_ms, &next);
    const bool along = song_is_taken(&n->along, now_ms, &next);
    const bool taken = radio || along;
    const bool turned = taken != n->said;
    n->said = taken;
    platform_mutex_unlock(&n->lock);
    if (turned && taken) {
        lang_world_busy(n->world, STR("a song"));
    } else if (turned) {
        lang_world_done(n->world);
    }
    return next;
}

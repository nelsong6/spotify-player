// The shared screen on the session's PC (screen/session.rs's relay and serve_pc). See screen_serve.h.
#include "screen_serve.h"

#include "platform/thread.h"
#include "screen_wire.h"
#include "utils.h"

#include <retry.h>
#include <string.h>

// How long a PC's stream waits for a change before it looks whether the PC is still there.
#define SCREEN_LOOK_MS ((uint64_t)1000)

struct spt_screen_server {
    struct spt_screen_server_config config;
    struct platform_mutex lock;
    struct retry_ready *ready; // told at each change, and live and ending
    struct retry_stop *stop;   // the keeper's pause, ended as the server ends
    struct platform_thread *keeper;
    bool live;
    bool ending;
    bool kept; // ending, and the last screen kept or given up on
    uint64_t runs;    // how many times it went live: a stream is of one of them
    uint64_t version; // of what the PCs are shown
    struct spt_from_session shown;
    bool to_keep; // the screen has changed since it was last kept
};

static void screen_changed_locked(struct spt_screen_server *s) { s->version++; }

// An optional value set to text (none for an empty one). With the lock held.
static void screen_set(struct spt_screen_server *s, bool *some, struct buf *value, str text) {
    if (*some) buf_drop(value);
    *some = text.len > 0;
    *value = (struct buf){0};
    if (*some) {
        buf_init(value, s->config.a);
        buf_put(value, text);
    }
}

// --- What the PCs ask

struct screen_wait {
    struct spt_screen_server *s;
    const struct authclient_link_asked *q;
    uint64_t run, seen;
};

static bool screen_over_locked(const struct screen_wait *w) {
    return w->s->ending || !w->s->live || w->s->runs != w->run;
}

static bool screen_due(void *ctx) {
    const struct screen_wait *w = ctx;
    platform_mutex_lock(&w->s->lock);
    const bool due = screen_over_locked(w) || w->s->version != w->seen;
    platform_mutex_unlock(&w->s->lock);
    return due || authclient_link_gone(w->q);
}

STATUS static enum status screen_followed(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    struct spt_screen_server *s = ctx;
    struct screen_wait w = {.s = s, .q = q};
    platform_mutex_lock(&s->lock);
    const bool here = s->live && !s->ending;
    w.run = s->runs;
    w.seen = s->version - 1; // the first line goes out at once
    platform_mutex_unlock(&s->lock);
    if (!here) {
        error_set(err, SPT_CAST_NOT_HERE);
        return status_failed;
    }
    struct buf line;
    buf_init(&line, s->config.a);
    for (bool going = true; going;) {
        struct error waited = {0};
        (void)retry_ready_wait(s->ready, STR("the shared screen's next change"), SCREEN_LOOK_MS, nullptr, screen_due,
                               &w, &waited);
        buf_clear(&line);
        platform_mutex_lock(&s->lock);
        const bool over = screen_over_locked(&w);
        if (!over && s->version != w.seen) {
            w.seen = s->version;
            decl_json_write(&spt_from_session_decl, &s->shown, decl_json_compact, &line);
            buf_put_byte(&line, '\n');
        }
        platform_mutex_unlock(&s->lock);
        if (over) break;
        if (line.len > 0) going = authclient_link_part(q, buf_str(&line));
        going = going && !authclient_link_gone(q);
    }
    buf_drop(&line);
    return status_ok;
}

STATUS static enum status screen_said(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    struct spt_screen_server *s = ctx;
    struct spt_to_session say = {0};
    if (decl_json_read(&spt_to_session_decl, q->body, &say, s->config.a, err) != status_ok) return status_failed;
    platform_mutex_lock(&s->lock);
    const bool here = s->live && !s->ending;
    bool changed = false;
    if (here && say.take.some) {
        spt_log(spt_log_info, "Shared screen: %.*s takes control", (int)q->from.len, q->from.ptr);
        screen_set(s, &s->shown.controller.some, &s->shown.controller.value, q->from);
        changed = true;
    }
    // only the PC in control changes the screen; what another still sends is passed over
    if (here && say.screen.some && s->shown.controller.some &&
        str_eq(buf_str(&s->shown.controller.value), q->from)) {
        screen_set(s, &s->shown.screen.some, &s->shown.screen.value, buf_str(&say.screen.value.screen));
        s->to_keep = true;
        changed = true;
    }
    if (changed) screen_changed_locked(s);
    platform_mutex_unlock(&s->lock);
    decl_drop(&spt_to_session_decl, &say);
    if (changed) retry_ready_tell(s->ready);
    if (!here) {
        error_set(err, SPT_CAST_NOT_HERE);
        return status_failed;
    }
    return status_ok;
}

// --- Kept

static bool screen_keep_due(void *ctx) {
    struct spt_screen_server *s = ctx;
    platform_mutex_lock(&s->lock);
    const bool due = s->to_keep || s->ending;
    platform_mutex_unlock(&s->lock);
    return due;
}

// The screen kept once it changes, and then at most every SPT_SCREEN_KEEP_MS, however many keys are pressed.
static void screen_keeper(void *arg) {
    struct spt_screen_server *s = arg;
    struct buf screen, controller;
    buf_init(&screen, s->config.a);
    buf_init(&controller, s->config.a);
    for (;;) {
        struct error err = {0};
        (void)retry_ready_wait(s->ready, STR("a screen to keep"), 60000, nullptr, screen_keep_due, s, &err);
        buf_clear(&screen);
        buf_clear(&controller);
        platform_mutex_lock(&s->lock);
        const bool ending = s->ending;
        const bool keep = s->to_keep && s->shown.screen.some;
        if (keep) buf_put(&screen, buf_str(&s->shown.screen.value));
        if (keep && s->shown.controller.some) buf_put(&controller, buf_str(&s->shown.controller.value));
        s->to_keep = false;
        platform_mutex_unlock(&s->lock);
        if (keep && s->config.keep(s->config.ctx, buf_str(&screen), buf_str(&controller), &err) != status_ok) {
            spt_log(spt_log_warn, "The shared screen wasn't kept: %s", err.text);
        }
        if (ending) {
            platform_mutex_lock(&s->lock);
            s->kept = true;
            platform_mutex_unlock(&s->lock);
            retry_ready_tell(s->ready);
            break;
        }
        if (keep) (void)retry_pause(s->stop, SPT_SCREEN_KEEP_MS);
    }
    buf_drop(&screen);
    buf_drop(&controller);
}

// --- What the session says

void spt_screen_server_live(struct spt_screen_server *s, bool live) {
    struct buf kept, controller;
    buf_init(&kept, s->config.a);
    buf_init(&controller, s->config.a);
    struct error err = {0};
    if (live && s->config.load(s->config.ctx, &kept, &controller, &err) != status_ok) {
        spt_log(spt_log_warn, "The shared screen kept couldn't be read, so it starts afresh: %s", err.text);
        buf_clear(&kept);
        buf_clear(&controller);
    }
    platform_mutex_lock(&s->lock);
    if (live) {
        // the screen kept, and who was in control. The PCs stay the cast's to say.
        screen_set(s, &s->shown.controller.some, &s->shown.controller.value, buf_str(&controller));
        screen_set(s, &s->shown.playback.some, &s->shown.playback.value, STR(""));
        screen_set(s, &s->shown.screen.some, &s->shown.screen.value, buf_str(&kept));
        s->to_keep = false;
        s->runs++;
        screen_changed_locked(s);
    }
    s->live = live;
    platform_mutex_unlock(&s->lock);
    buf_drop(&kept);
    buf_drop(&controller);
    retry_ready_tell(s->ready);
}

void spt_screen_server_pcs(struct spt_screen_server *s, const struct spt_cast_pc *pcs, size_t count) {
    platform_mutex_lock(&s->lock);
    for (size_t i = 0; i < s->shown.pcs.len; i++) decl_drop(&spt_pc_decl, &s->shown.pcs.items[i]);
    s->shown.pcs.len = 0;
    for (size_t i = 0; i < count; i++) {
        struct spt_pc *pc = DECL_PUSH(s->shown.pcs, s->config.a);
        buf_init(&pc->id, s->config.a);
        buf_put(&pc->id, pcs[i].name);
        buf_init(&pc->name, s->config.a);
        buf_put(&pc->name, pcs[i].name);
        pc->muted = pcs[i].muted;
    }
    screen_changed_locked(s);
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready);
}

void spt_screen_server_playback(struct spt_screen_server *s, str playback_json) {
    platform_mutex_lock(&s->lock);
    screen_set(s, &s->shown.playback.some, &s->shown.playback.value, playback_json);
    screen_changed_locked(s);
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready);
}

void spt_screen_server_problems(struct spt_screen_server *s, struct spt_problems *problems) {
    platform_mutex_lock(&s->lock);
    for (size_t i = 0; i < s->shown.problems.len; i++) decl_drop(&spt_problem_decl, &s->shown.problems.items[i]);
    s->shown.problems.len = 0;
    for (size_t i = 0; i < problems->items.len; i++) {
        *DECL_PUSH(s->shown.problems, s->config.a) = problems->items.items[i];
    }
    problems->items.len = 0; // each moved
    screen_changed_locked(s);
    platform_mutex_unlock(&s->lock);
    decl_drop(&spt_problems_decl, problems);
    retry_ready_tell(s->ready);
}

// --- Its life

STATUS enum status spt_screen_server_start(const struct spt_screen_server_config *config,
                                           struct spt_screen_server **out, struct error *err) {
    struct spt_screen_server *s = ALLOC_ZEROED(config->a, struct spt_screen_server, 1);
    s->config = *config;
    platform_mutex_init(&s->lock);
    s->ready = retry_ready_new_on(config->a);
    s->stop = retry_stop_new();
    if (platform_thread_start(screen_keeper, s, 0, "screen-keeper", &s->keeper, err) != status_ok) {
        retry_stop_free(s->stop);
        retry_ready_free(s->ready);
        platform_mutex_finish(&s->lock);
        ALLOC_DROP(config->a, s, 1);
        return status_failed;
    }
    authclient_link_answer(config->link, STR(SPT_SCREEN_KIND), screen_followed, s);
    authclient_link_answer(config->link, STR(SPT_SCREEN_SAY_KIND), screen_said, s);
    *out = s;
    return status_ok;
}

static bool screen_was_kept(void *ctx) {
    struct spt_screen_server *s = ctx;
    platform_mutex_lock(&s->lock);
    const bool kept = s->kept;
    platform_mutex_unlock(&s->lock);
    return kept;
}

static void screen_ending(struct spt_screen_server *s) {
    platform_mutex_lock(&s->lock);
    s->ending = true;
    platform_mutex_unlock(&s->lock);
    retry_stop_now(s->stop);
    retry_ready_tell(s->ready);
}

void spt_screen_server_ends(struct spt_screen_server *s, uint64_t ms) {
    screen_ending(s);
    struct error late; // the keeper says why it couldn't
    (void)retry_ready_wait(s->ready, STR("the last screen to be kept"), ms, nullptr, screen_was_kept, s, &late);
}

void spt_screen_server_end(struct spt_screen_server *s) {
    screen_ending(s);
    // authclient_link_answer returns once no call is in the handler it replaces
    authclient_link_answer(s->config.link, STR(SPT_SCREEN_KIND), nullptr, nullptr);
    authclient_link_answer(s->config.link, STR(SPT_SCREEN_SAY_KIND), nullptr, nullptr);
    platform_thread_join(s->keeper);
    retry_stop_free(s->stop);
    retry_ready_free(s->ready);
    decl_drop(&spt_from_session_decl, &s->shown);
    platform_mutex_finish(&s->lock);
    ALLOC_DROP(s->config.a, s, 1);
}

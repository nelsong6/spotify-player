// The music session's Web API sign-in, renewed without losing it (sign_in.h).
#include "sign_in.h"

#include "platform/core.h"
#include "platform/secret.h"
#include "platform/thread.h"
#include "utils.h"

#include <secrets/declare.h>

// The Web API's token (ix/secrets' list: spotify-player/web-api-token), brought by the release that starts the session
// and made here at each renewal.
#define SPT_SIGN_IN_SECRETS(ONE, EACH) ONE(token, "spotify-player/web-api-token")
SECRETS_DECLARE(spt_sign_in, "spotify-player", SPT_SIGN_IN_SECRETS);

struct spt_sign_in {
    struct spt_sign_in_config config;
    struct buf client_id;
    struct librespot_http *http; // the renewals' alone: nothing stops it
    struct retry_stop *life;     // never stopped: what the pauses are on, as they must have a stop
    struct retry_ready *ready;   // told as what follows changes
    struct platform_mutex lock;  // guards what follows
    struct platform_thread *thread;
    uint64_t begun, known; // the renewals: how many began, and the last whose outcome its callers may have
    bool runs;             // one is under way, or has still to reach home
    bool closed;           // none begins
    uint64_t given_ms;     // when the job was said to be free to go, and none begins for SIGN_IN_GIVEN_MS; 0: it wasn't
    struct buf stale;      // the token refused that the one under way replaces
    bool failed;           // the last known, and why
    struct error why;
};

STATUS static enum status sign_in_same(void *ctx, struct error *err) {
    (void)ctx;
    return secrets_same(spt_sign_in_secret_token, err);
}

struct spt_sign_in *spt_sign_in_new(const struct spt_sign_in_config *config) {
    struct spt_sign_in *s = ALLOC_ZEROED(config->a, struct spt_sign_in, 1);
    s->config = *config;
    if (config->same == nullptr) {
        s->config.same = sign_in_same;
    }
    buf_init(&s->client_id, config->a);
    buf_put(&s->client_id, config->client_id);
    s->http = librespot_http_new(&(struct librespot_http_config){.stand_in = config->stand_in});
    s->life = retry_stop_new();
    s->ready = retry_ready_new_on(config->a);
    platform_mutex_init(&s->lock);
    buf_init(&s->stale, platform_secret_heap());
    s->closed = true; // until the session starts
    return s;
}

STATUS enum status spt_sign_in_token(struct spt_web_token *t, struct allocator *a, struct error *err) {
    struct secrets_value value;
    enum status result = secrets_read(spt_sign_in_secret_token, &value, err);
    if (result == status_ok) {
        struct error why;
        result = decl_json_read(&spt_web_token_decl, buf_str(&value.text), t, a, &why);
        // why can quote the token, and what is said here is logged
        if (result != status_ok) error_set(err, "the Web API's token kept in ix can't be read");
    }
    secrets_value_drop(&value);
    return result;
}

// Spotify asked, and its answer kept here: from the first to the last of it, what a stop must not cut.
STATUS static enum status sign_in_ask(struct spt_sign_in *s, struct spt_web_token *t, struct allocator *a,
                                      struct error *err) {
    struct buf answer, json;
    buf_init(&answer, a);
    buf_init(&json, a);
    enum status result =
        librespot_web_api_refresh(s->http, buf_str(&s->client_id), buf_str(&t->refresh_token.value), &answer, err);
    if (result == status_ok) {
        result = spt_web_token_refreshed(t, buf_str(&answer), platform_unix_ms(), a, err);
    }
    if (result == status_ok) {
        decl_json_write(&spt_web_token_decl, t, decl_json_compact, &json);
        result = secrets_write(spt_sign_in_secret_token, buf_str(&json), 0, err);
    }
    buf_drop(&json);
    buf_drop(&answer);
    return result;
}

// How long the backend has to take the job once it may go. A job that is still here then wasn't taken, and its session
// renews again; one that was taken has ended its run here, which closes it for good (spt_sign_in_closes).
#define SIGN_IN_GIVEN_MS 15000U

// With the lock held: whether none may begin.
static bool sign_in_closed(const struct spt_sign_in *s) {
    return s->closed || (s->given_ms != 0 && platform_timer_ms() - s->given_ms < SIGN_IN_GIVEN_MS);
}

// Whether the renewal goes on to ask Spotify: with the newest token, unless none is needed any more or none may begin.
STATUS static enum status sign_in_first(struct spt_sign_in *s, struct spt_web_token *t, struct allocator *a, bool *asks,
                                        struct error *err) {
    if (s->config.same(s->config.ctx, err) != status_ok || spt_sign_in_token(t, a, err) != status_ok) {
        return status_failed;
    }
    platform_mutex_lock(&s->lock);
    const bool closed = sign_in_closed(s);
    const bool stale = s->stale.len > 0 && str_eq(buf_str(&t->access_token), buf_str(&s->stale));
    platform_mutex_unlock(&s->lock);
    if (!stale && !spt_web_token_expired(t, platform_unix_ms())) {
        return status_ok; // another PC's, or another caller's, which is newer
    }
    if (closed) {
        error_set(err, SPT_STOPPED_HERE);
        return status_failed;
    }
    if (!t->refresh_token.some) {
        error_set(err, "the Web API's token has no refresh token: it needs a sign-in in a browser (D2), not here yet");
        return status_failed;
    }
    *asks = true;
    return status_ok;
}

// The World told that a restart would lose the sign-in, or no more; not once ix's end has given up on it, when the World
// may be gone.
static void sign_in_world(struct spt_sign_in *s, bool loses) {
    platform_mutex_lock(&s->lock);
    if (loses) {
        lang_world_busy(s->config.world, STR("the Spotify sign-in"));
    } else {
        lang_world_done(s->config.world);
    }
    platform_mutex_unlock(&s->lock);
}

static void sign_in_run(void *arg) {
    struct spt_sign_in *s = arg;
    struct allocator *a = platform_secret_heap(); // for the sign-in and what Spotify answers: in no crash dump
    struct spt_web_token t = {};
    struct error why = {};
    bool asks = false;
    enum status result = sign_in_first(s, &t, a, &asks, &why);
    if (result == status_ok && asks) {
        sign_in_world(s, true);
        result = sign_in_ask(s, &t, a, &why);
    }
    decl_drop(&spt_web_token_decl, &t);
    if (result != status_ok) {
        spt_log(spt_log_warn, "The Web API's token wasn't refreshed: %s", error_text(&why).ptr);
    }
    const bool gives = result == status_ok && asks;
    platform_mutex_lock(&s->lock);
    s->known = s->begun;
    s->failed = result != status_ok;
    s->why = why;
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready); // its callers go on: they use what is kept here
    struct retry_pace pace = {.first_ms = 500, .max_ms = 10'000};
    bool said = false;
    while (gives && s->config.same(s->config.ctx, &why) != status_ok) {
        if (!said) {
            spt_log(spt_log_warn, "The renewed Spotify sign-in is on this PC alone until home takes it: %s",
                    error_text(&why).ptr);
        }
        said = true;
        retry_pace_failed(&pace);
        const uint64_t now = platform_timer_ms();
        (void)retry_pause(s->life, pace.at_ms > now ? pace.at_ms - now : 1);
    }
    if (asks) {
        sign_in_world(s, false);
    }
    platform_mutex_lock(&s->lock);
    s->runs = false;
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready); // the last of s it touches: the thread is joined before s goes
}

struct sign_in_look {
    struct spt_sign_in *s;
    uint64_t renewal; // 0: none, the one under way is to be over
};

static bool sign_in_seen(void *ctx) {
    const struct sign_in_look *l = ctx;
    platform_mutex_lock(&l->s->lock);
    const bool is = l->renewal == 0 ? !l->s->runs : l->s->known >= l->renewal;
    platform_mutex_unlock(&l->s->lock);
    return is;
}

STATUS enum status spt_sign_in_renew(struct spt_sign_in *s, str stale, struct retry_stop *stop, struct error *err) {
    struct sign_in_look l = {.s = s};
    while (l.renewal == 0) {
        platform_mutex_lock(&s->lock);
        if (sign_in_closed(s)) {
            platform_mutex_unlock(&s->lock);
            error_set(err, SPT_STOPPED_HERE);
            return status_failed;
        }
        const bool waits = s->runs && s->known == s->begun; // the one before has still to reach home
        if (!s->runs && s->thread != nullptr) {
            struct platform_thread *over = s->thread; // it has ended, or is about to
            s->thread = nullptr;
            platform_mutex_unlock(&s->lock);
            platform_thread_join(over);
            continue;
        }
        if (!s->runs) {
            buf_clear(&s->stale);
            buf_put(&s->stale, stale);
            if (platform_thread_start(sign_in_run, s, 0, "spt sign-in", &s->thread, err) != status_ok) {
                platform_mutex_unlock(&s->lock);
                return status_failed;
            }
            s->runs = true;
            s->begun++;
        }
        l.renewal = waits ? 0 : s->begun;
        platform_mutex_unlock(&s->lock);
        if (waits && retry_ready_wait(s->ready, STR("home to take the Spotify sign-in"), retry_no_limit, stop,
                                      sign_in_seen, &l, err) != status_ok) {
            return status_failed;
        }
    }
    if (retry_ready_wait(s->ready, STR("the Spotify sign-in's renewal"), retry_no_limit, stop, sign_in_seen, &l, err) !=
        status_ok) {
        return status_failed;
    }
    platform_mutex_lock(&s->lock);
    const bool failed = s->failed;
    if (failed) {
        *err = s->why;
    }
    platform_mutex_unlock(&s->lock);
    return failed ? status_failed : status_ok;
}

bool spt_sign_in_may_end(struct spt_sign_in *s) {
    platform_mutex_lock(&s->lock);
    const bool may = !s->runs;
    if (may) s->given_ms = platform_timer_ms();
    platform_mutex_unlock(&s->lock);
    return may;
}

void spt_sign_in_closes(struct spt_sign_in *s) {
    platform_mutex_lock(&s->lock);
    s->closed = true;
    platform_mutex_unlock(&s->lock);
}

void spt_sign_in_opens(struct spt_sign_in *s) {
    platform_mutex_lock(&s->lock);
    s->closed = false;
    s->given_ms = 0;
    platform_mutex_unlock(&s->lock);
}

bool spt_sign_in_end(struct spt_sign_in *s, uint64_t ms) {
    spt_sign_in_closes(s);
    struct sign_in_look l = {.s = s};
    struct error err;
    if (retry_ready_wait(s->ready, STR("the Spotify sign-in to be kept"), ms, nullptr, sign_in_seen, &l, &err) != status_ok) {
        spt_log(spt_log_warn, "ix ends before the renewed Spotify sign-in is home's: %s", error_text(&err).ptr);
        platform_mutex_lock(&s->lock);
        s->config.world = nullptr;
        platform_mutex_unlock(&s->lock);
        return false; // its thread goes on, with s, for as long as this process does
    }
    platform_mutex_lock(&s->lock);
    struct platform_thread *over = s->thread;
    struct librespot_http *http = s->http;
    s->thread = nullptr;
    s->http = nullptr;
    platform_mutex_unlock(&s->lock);
    if (over != nullptr) {
        platform_thread_join(over);
    }
    librespot_http_free(http);
    return true;
}

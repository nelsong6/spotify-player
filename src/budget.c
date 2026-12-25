// How the session spends Spotify's Web API (client/budget.rs and client/middleware.rs). See budget.h.
//
// Where it departs from the Rust:
// - A request's turn is given as it asks, in the order they ask, so its wait is known at once; the Rust's waiters all
//   woke together and raced for the next one.
// - The library's answers are kept in memory, by the PC holding the session, and told on to its next session there by
//   a file (spt_budget_kept_give), not on the NAS beside both of the session's slots: another PC that takes the
//   session starts with none.
// - What he pressed (anything but a GET) isn't held behind what the windows ask by themselves: it has a count of its
//   own, as large, and is counted with the others for theirs.
// - A change to me/library (Spotify's one endpoint for liking and following anything) forgets every kept answer under
//   me/, as any of them may list it; the Rust forgot those under me/library alone, of which there are none.
#include "budget.h"

#include "platform/core.h"
#include "platform/thread.h"
#include "problem.h"
#include "utils.h"

#include <string.h>

const struct spt_budget_pace spt_budget_pace_spotify = {
    .per_window = 10,
    .window_ms = 30'000,
    .per_hour = 200,
    .hour_ms = 3'600'000,
    .same_ms = 1000,
    .hold_ms = 100'000,
};

// The kept answers' bytes at most: a library of thousands of songs is a few MB. The oldest go first.
#define BUDGET_KEPT_MAX ((size_t)32 * 1024 * 1024)
// Of those, the newest that are told on to the next session: they are written as the session stops.
#define BUDGET_GIVEN_MAX ((size_t)8 * 1024 * 1024)
// The longest a request waits for the same one's answer: its turn, and an answer slow to come.
#define BUDGET_SAME_MS ((uint64_t)300'000)

// A GET on its way or just answered (RecentGet). Those who take its answer count in refs, under the lock.
struct budget_get {
    struct budget_get *next;
    struct buf key;
    size_t refs;
    bool done;
    uint64_t done_ms;
    enum status result;
    struct buf body;
    struct librespot_web_refusal refusal;
    struct error err;
};

struct budget_kept {
    struct budget_kept *next; // the newest first
    struct buf key, body;
};

// When each of the last requests was sent, or will be: a ring, at the next one's place.
struct budget_sent {
    uint64_t ms[SPT_BUDGET_SENT_MAX];
    size_t count, at;
};

struct spt_budget {
    struct allocator *a;
    struct spt_budget_pace pace;
    struct platform_mutex lock; // what follows
    struct retry_ready *ready;  // told as a GET is answered
    struct budget_sent sent;    // every request
    struct budget_sent pressed; // of those, what he pressed (anything but a GET), which only its own count holds
    uint64_t refused_until_ms; // until when Spotify's last Retry-After holds
    uint64_t changes;          // how often the two above changed
    struct budget_get *gets;
    struct budget_kept *kept;
    size_t kept_bytes;
    uint64_t forgets; // how many times kept answers were forgotten: one asked for before isn't kept
};

struct spt_budget *spt_budget_new(struct allocator *a, const struct spt_budget_pace *pace) {
    struct spt_budget *b = ALLOC_ZEROED(a, struct spt_budget, 1);
    b->a = a;
    b->pace = *pace;
    platform_mutex_init(&b->lock);
    b->ready = retry_ready_new_on(a);
    return b;
}

static void budget_get_free(struct spt_budget *b, struct budget_get *g) {
    buf_drop(&g->key);
    buf_drop(&g->body);
    ALLOC_DROP(b->a, g, 1);
}

static void budget_kept_free(struct spt_budget *b, struct budget_kept *k) {
    b->kept_bytes -= k->key.len + k->body.len;
    buf_drop(&k->key);
    buf_drop(&k->body);
    ALLOC_DROP(b->a, k, 1);
}

// --- The library's kept answers. Under the lock.

static const char *const budget_library[] = {"me/tracks", "me/playlists", "me/following", "me/albums", "me/shows",
                                             "playlists/", "albums/",      "artists/",     "shows/",    "tracks/"};

bool spt_budget_is_library(str key) {
    if (str_eq(key, STR("me/"))) return true; // who he is
    for (size_t i = 0; i < sizeof budget_library / sizeof budget_library[0]; i++) {
        if (str_starts_with(key, str_from(budget_library[i]))) return true;
    }
    return false;
}

// Forgets each kept answer whose key starts with either; both empty: every one.
static void budget_forget(struct spt_budget *b, str one, str other) {
    b->forgets++;
    struct budget_kept **at = &b->kept;
    while (*at != nullptr) {
        struct budget_kept *k = *at;
        if (str_starts_with(buf_str(&k->key), one) || str_starts_with(buf_str(&k->key), other)) {
            *at = k->next;
            budget_kept_free(b, k);
        } else {
            at = &k->next;
        }
    }
}

static const struct budget_kept *budget_kept_of(const struct spt_budget *b, str key) {
    for (const struct budget_kept *k = b->kept; k != nullptr; k = k->next) {
        if (str_eq(buf_str(&k->key), key)) return k;
    }
    return nullptr;
}

static void budget_keep(struct spt_budget *b, str key, str body) {
    if (budget_kept_of(b, key) != nullptr || body.len > BUDGET_KEPT_MAX / 4) return;
    struct budget_kept *k = ALLOC_ZEROED(b->a, struct budget_kept, 1);
    buf_init(&k->key, b->a);
    buf_put(&k->key, key);
    buf_init(&k->body, b->a);
    buf_put(&k->body, body);
    k->next = b->kept;
    b->kept = k;
    b->kept_bytes += key.len + body.len;
    while (b->kept_bytes > BUDGET_KEPT_MAX) {
        struct budget_kept **last = &b->kept;
        while ((*last)->next != nullptr) last = &(*last)->next;
        struct budget_kept *old = *last;
        *last = nullptr;
        budget_kept_free(b, old);
    }
}

// changed: spt changed something on Spotify: the kept answers it may have changed are forgotten, those under the
// changed resource ("playlists/<id>", "me/tracks") and the list of playlists.
static void budget_changed(struct spt_budget *b, str key) {
    if (str_starts_with(key, STR("me/player"))) return; // a pause changes nothing of the library
    const str library = STR("me/library");
    if (str_starts_with(key, library)) {
        budget_forget(b, STR("me/"), STR("me/"));
        return;
    }
    size_t end = 0;
    for (size_t slashes = 0; end < key.len && key.ptr[end] != '?'; end++) {
        if (key.ptr[end] == '/' && ++slashes == 2) break;
    }
    budget_forget(b, str_slice(key, 0, end), STR("me/playlists"));
}

void spt_budget_refresh(struct spt_budget *b) {
    platform_mutex_lock(&b->lock);
    budget_forget(b, STR(""), STR(""));
    platform_mutex_unlock(&b->lock);
}

// --- What is kept, told on to the next session on this PC

DECL_DESCRIBE(spt_budget_answer, SPT_BUDGET_ANSWER_FIELDS);
DECL_DESCRIBE(spt_budget_answers, SPT_BUDGET_ANSWERS_FIELDS);

void spt_budget_kept_give(struct spt_budget *b, int64_t name, struct buf *out) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("name"));
    decl_json_i64(&w, name);
    decl_json_key(&w, STR("answers"));
    decl_json_array_begin(&w);
    platform_mutex_lock(&b->lock);
    const struct budget_kept *k = b->kept;
    for (size_t bytes = 0; k != nullptr && (bytes += k->body.len) <= BUDGET_GIVEN_MAX; k = k->next) {
        decl_json_object_begin(&w);
        decl_json_key(&w, STR("key"));
        decl_json_string(&w, buf_str(&k->key));
        decl_json_key(&w, STR("body"));
        decl_json_string(&w, buf_str(&k->body));
        decl_json_object_end(&w);
    }
    platform_mutex_unlock(&b->lock);
    decl_json_array_end(&w);
    decl_json_object_end(&w);
}

STATUS enum status spt_budget_kept_take(struct spt_budget *b, int64_t name, str given, size_t *count,
                                        struct error *err) {
    struct spt_budget_answers in = {};
    *count = 0;
    enum status st = decl_json_read(&spt_budget_answers_decl, given, &in, b->a, err);
    if (st == status_ok && in.name != name) {
        error_set(err, "they are of another session");
        st = status_failed;
    }
    platform_mutex_lock(&b->lock);
    for (size_t i = st == status_ok ? in.answers.len : 0; i > 0; i--) { // the newest last, which goes first
        const struct spt_budget_answer *a = &in.answers.items[i - 1];
        if (!spt_budget_is_library(buf_str(&a->key))) continue;
        budget_keep(b, buf_str(&a->key), buf_str(&a->body));
        ++*count;
    }
    platform_mutex_unlock(&b->lock);
    decl_drop(&spt_budget_answers_decl, &in);
    return st;
}

void spt_budget_free(struct spt_budget *b) {
    budget_forget(b, STR(""), STR(""));
    while (b->gets != nullptr) {
        struct budget_get *g = b->gets;
        b->gets = g->next;
        budget_get_free(b, g);
    }
    retry_ready_free(b->ready);
    platform_mutex_finish(&b->lock);
    ALLOC_DROP(b->a, b, 1);
}

static bool budget_before(str x, str y) {
    const size_t n = x.len < y.len ? x.len : y.len;
    const int c = n > 0 ? memcmp(x.ptr, y.ptr, n) : 0;
    return c < 0 || (c == 0 && x.len < y.len);
}

void spt_budget_key(str endpoint, struct buf *out) {
    const size_t at = str_find(endpoint, STR("?"));
    buf_put(out, str_slice(endpoint, 0, at < endpoint.len ? at : endpoint.len));
    if (at >= endpoint.len) return;
    str rest = str_slice(endpoint, at + 1, endpoint.len - at - 1);
    size_t count = 1;
    for (size_t i = 0; i < rest.len; i++) count += rest.ptr[i] == '&' ? 1 : 0;
    str *pairs = ALLOC(out->a, str, count);
    for (size_t i = 0; i < count; i++) {
        const size_t end = str_find(rest, STR("&"));
        const str pair = str_slice(rest, 0, end < rest.len ? end : rest.len);
        size_t to = i;
        for (; to > 0 && budget_before(pair, pairs[to - 1]); to--) pairs[to] = pairs[to - 1];
        pairs[to] = pair;
        rest = end < rest.len ? str_slice(rest, end + 1, rest.len - end - 1) : (str){0};
    }
    for (size_t i = 0; i < count; i++) {
        buf_put_byte(out, i == 0 ? '?' : '&');
        buf_put(out, pairs[i]);
    }
    ALLOC_DROP(out->a, pairs, count);
}

// --- The turns

// Refused with a 429 of the budget's own, as Spotify's comes: its Retry-After the time left, a second at least.
STATUS static enum status budget_refuse(uint64_t wait_ms, struct librespot_web_refusal *refusal, struct error *err) {
    const uint64_t seconds = wait_ms / 1000 + (wait_ms % 1000 != 0 ? 1 : 0);
    *refusal = (struct librespot_web_refusal){
        .status = 429, .has_retry_after = true, .retry_after_s = seconds > 0 ? seconds : 1};
    error_set(err, "Response status code: 429 Too Many Requests: the session holds its requests %llu s more",
              (unsigned long long)refusal->retry_after_s);
    return status_failed;
}

// The time left of Spotify's Retry-After; 0 once it has passed. Under the lock.
static uint64_t budget_refused_ms(const struct spt_budget *b, uint64_t now) {
    return b->refused_until_ms > now ? b->refused_until_ms - now : 0;
}

// In the order of their times: a press goes before the GETs whose turn is still to come.
static void budget_sent_put(struct budget_sent *s, uint64_t ms) {
    size_t at = s->at;
    for (size_t i = 0; i < s->count && i + 1 < SPT_BUDGET_SENT_MAX; i++) {
        const size_t before = (at + SPT_BUDGET_SENT_MAX - 1) % SPT_BUDGET_SENT_MAX;
        if (s->ms[before] <= ms) break;
        s->ms[at] = s->ms[before];
        at = before;
    }
    s->ms[at] = ms;
    s->at = (s->at + 1) % SPT_BUDGET_SENT_MAX;
    if (s->count < SPT_BUDGET_SENT_MAX) s->count++;
}

// The time before now of the sent request with back - 1 after it, or 0 when there aren't so many.
static uint64_t budget_sent_back(const struct budget_sent *s, size_t back) {
    if (back == 0 || back > s->count) return 0;
    return s->ms[(s->at + SPT_BUDGET_SENT_MAX - back) % SPT_BUDGET_SENT_MAX];
}

// When the next request may go by those of s: once the tenth before it is a window old, and the two hundredth an hour.
// Under the lock.
static uint64_t budget_next_ms(const struct spt_budget *b, const struct budget_sent *s, uint64_t now) {
    uint64_t at = now;
    if (s->count >= b->pace.per_window) {
        const uint64_t window = budget_sent_back(s, b->pace.per_window) + b->pace.window_ms;
        if (window > at) at = window;
    }
    if (s->count >= b->pace.per_hour) {
        const uint64_t hour = budget_sent_back(s, b->pace.per_hour) + b->pace.hour_ms;
        if (hour > at) at = hour;
    }
    return at;
}

// Waits for the request's turn (wait_turn), and counts it as sent. Fails with the wait when it is refused for now.
STATUS static enum status budget_turn(struct spt_budget *b, const struct spt_budget_ask *q, struct retry_stop *stop,
                                      struct librespot_web_refusal *refusal, struct error *err) {
    const uint64_t now = platform_timer_ms();
    // Pause, next, louder: never held behind what the windows ask by themselves. Nor is where to play, asked first when a
    // song is started while nothing is loaded.
    const bool press = !str_eq(q->method, STR("GET")) || str_eq(q->endpoint, STR("me/player/devices"));
    platform_mutex_lock(&b->lock);
    uint64_t refused = budget_refused_ms(b, now);
    const uint64_t at = budget_next_ms(b, press ? &b->pressed : &b->sent, now);
    const uint64_t wait = at - now;
    const bool holds = refused == 0 && wait <= (q->at_once ? 0 : b->pace.hold_ms);
    if (holds) {
        budget_sent_put(&b->sent, at);
        if (press) budget_sent_put(&b->pressed, at);
        b->changes++;
    }
    platform_mutex_unlock(&b->lock);
    if (refused > 0) return budget_refuse(refused, refusal, err);
    if (wait > 0 && q->at_once) return budget_refuse(wait, refusal, err);
    if (wait > 0) {
        spt_log(spt_log_info, "Holding %.*s %.*s %llu ms for the request budget", (int)q->method.len, q->method.ptr,
                (int)q->endpoint.len, q->endpoint.ptr, (unsigned long long)wait);
        spt_session_problem_wait(spt_problem_waiting, STR("The session holds its Spotify requests under the rate limit"),
                                 wait);
        if (!holds) return budget_refuse(wait, refusal, err);
        if (!retry_pause(stop, wait)) {
            error_set(err, "the session stopped here");
            return status_failed;
        }
        platform_mutex_lock(&b->lock);
        refused = budget_refused_ms(b, platform_timer_ms()); // Spotify refused another meanwhile
        platform_mutex_unlock(&b->lock);
        if (refused > 0) return budget_refuse(refused, refusal, err);
    }
    return status_ok;
}

// Sends it in its turn, and takes in a refusal's wait (observe_rate_limit).
STATUS static enum status budget_send(struct spt_budget *b, const struct spt_budget_ask *q, struct retry_stop *stop,
                                      struct buf *out, struct librespot_web_refusal *refusal, struct error *err) {
    if (budget_turn(b, q, stop, refusal, err) != status_ok) return status_failed;
    const enum status result = q->send(q->ctx, q, out, refusal, err);
    if (result == status_ok || refusal->status != 429) return result;
    spt_log(spt_log_warn, "Spotify refused %.*s %.*s for its rate limit, for %llu s: %s", (int)q->method.len,
            q->method.ptr, (int)q->endpoint.len, q->endpoint.ptr,
            refusal->has_retry_after ? (unsigned long long)refusal->retry_after_s : 0ULL, error_text(err).ptr);
    if (refusal->has_retry_after) {
        const uint64_t most = 7ULL * 24 * 3600;
        const uint64_t seconds = refusal->retry_after_s < most ? refusal->retry_after_s : most;
        spt_session_problem_wait(spt_problem_waiting, STR("Spotify refused the session's requests for its rate limit"),
                                 seconds * 1000);
        const uint64_t until = platform_timer_ms() + (seconds + 1) * 1000;
        platform_mutex_lock(&b->lock);
        if (until > b->refused_until_ms) b->refused_until_ms = until;
        b->changes++;
        platform_mutex_unlock(&b->lock);
    }
    return result;
}

// Kept by the calendar's clock, as platform_timer_ms is another on each PC and after each start of one.
void spt_budget_give(struct spt_budget *b, struct spt_budget_sent *out) {
    const int64_t now = (int64_t)platform_timer_ms(), unix_now = platform_unix_ms();
    *out = (struct spt_budget_sent){};
    platform_mutex_lock(&b->lock);
    for (size_t back = b->sent.count; back > 0; back--) {
        const int64_t ago = now - (int64_t)budget_sent_back(&b->sent, back);
        if (ago < (int64_t)b->pace.hour_ms) out->at_ms[out->count++] = unix_now - ago;
    }
    if ((int64_t)b->refused_until_ms > now) out->refused_until_ms = unix_now + (int64_t)b->refused_until_ms - now;
    out->changes = b->changes;
    platform_mutex_unlock(&b->lock);
}

void spt_budget_take(struct spt_budget *b, const struct spt_budget_sent *in) {
    const int64_t now = (int64_t)platform_timer_ms(), unix_now = platform_unix_ms(), week = 7LL * 24 * 3600 * 1000;
    platform_mutex_lock(&b->lock);
    b->sent.at = b->sent.count = 0;
    for (size_t i = 0; i < in->count && b->sent.count < SPT_BUDGET_SENT_MAX; i++) {
        int64_t ago = unix_now - in->at_ms[i];
        if (ago >= (int64_t)b->pace.hour_ms) continue;
        if (ago < 0) ago = 0; // its turn was still to come, or the other PC's clock is ahead
        budget_sent_put(&b->sent, ago < now ? (uint64_t)(now - ago) : 0);
    }
    const int64_t left = in->refused_until_ms - unix_now;
    if (left > 0 && left <= week) b->refused_until_ms = (uint64_t)(now + left);
    platform_mutex_unlock(&b->lock);
}

uint64_t spt_web_held_s(bool has_retry_after, uint64_t retry_after_s) {
    const uint64_t day = 24 * 3600;
    const uint64_t asked = has_retry_after ? retry_after_s : 5;
    return (asked < day ? asked : day) + 1;
}

// --- Identical GETs

// Lets go of the answered ones nobody takes any more: those over same_ms old, or refused for the token. Under the
// lock.
static void budget_gets_tidy(struct spt_budget *b, uint64_t now) {
    struct budget_get **at = &b->gets;
    while (*at != nullptr) {
        struct budget_get *g = *at;
        if (g->refs == 0 && g->done && (now - g->done_ms >= b->pace.same_ms || g->refusal.status == 401)) {
            *at = g->next;
            budget_get_free(b, g);
        } else {
            at = &g->next;
        }
    }
}

// The same GET on its way, or answered within same_ms. One refused for the token isn't: it is sent again with a new
// one. Under the lock.
static struct budget_get *budget_get_of(struct spt_budget *b, str key, uint64_t now) {
    for (struct budget_get *g = b->gets; g != nullptr; g = g->next) {
        if (str_eq(buf_str(&g->key), key) &&
            (!g->done || (now - g->done_ms < b->pace.same_ms && g->refusal.status != 401))) {
            return g;
        }
    }
    return nullptr;
}

struct budget_same {
    struct spt_budget *b;
    const struct budget_get *g;
};

static bool budget_answered(void *ctx) {
    const struct budget_same *w = ctx;
    platform_mutex_lock(&w->b->lock);
    const bool done = w->g->done;
    platform_mutex_unlock(&w->b->lock);
    return done;
}

STATUS static enum status budget_get(struct spt_budget *b, const struct spt_budget_ask *q, str key,
                                     struct retry_stop *stop, struct buf *out, struct librespot_web_refusal *refusal,
                                     struct error *err) {
    const bool library = spt_budget_is_library(key);
    const uint64_t now = platform_timer_ms();
    platform_mutex_lock(&b->lock);
    const struct budget_kept *kept = library ? budget_kept_of(b, key) : nullptr;
    if (kept != nullptr) {
        buf_put(out, buf_str(&kept->body));
        platform_mutex_unlock(&b->lock);
        return status_ok;
    }
    budget_gets_tidy(b, now);
    struct budget_get *g = budget_get_of(b, key, now);
    const bool first = g == nullptr;
    if (first) {
        g = ALLOC_ZEROED(b->a, struct budget_get, 1);
        buf_init(&g->key, b->a);
        buf_put(&g->key, key);
        buf_init(&g->body, b->a);
        g->next = b->gets;
        b->gets = g;
    }
    g->refs++;
    const uint64_t forgets = b->forgets;
    platform_mutex_unlock(&b->lock);

    enum status result = status_ok;
    if (first) {
        struct buf body;
        buf_init(&body, b->a);
        struct librespot_web_refusal said = {};
        struct error why = {};
        result = budget_send(b, q, stop, &body, &said, &why);
        platform_mutex_lock(&b->lock);
        buf_put(&g->body, buf_str(&body));
        g->refusal = said;
        g->err = why;
        g->result = result;
        g->done_ms = platform_timer_ms();
        g->done = true;
        if (library && result == status_ok && b->forgets == forgets) budget_keep(b, key, buf_str(&body));
        platform_mutex_unlock(&b->lock);
        buf_drop(&body);
        retry_ready_tell(b->ready);
    } else {
        struct budget_same w = {.b = b, .g = g};
        result = retry_ready_wait(b->ready, STR("the same request's answer"), BUDGET_SAME_MS, stop, budget_answered, &w,
                                  err);
    }
    platform_mutex_lock(&b->lock);
    if (g->done && (first || result == status_ok)) {
        result = g->result;
        *refusal = g->refusal;
        if (result == status_ok) {
            buf_put(out, buf_str(&g->body));
        } else {
            *err = g->err;
        }
    }
    g->refs--;
    platform_mutex_unlock(&b->lock);
    return result;
}

STATUS enum status spt_budget_call(struct spt_budget *b, const struct spt_budget_ask *q, struct retry_stop *stop,
                                   struct buf *out, struct librespot_web_refusal *refusal, struct error *err) {
    *refusal = (struct librespot_web_refusal){};
    struct buf key;
    buf_init(&key, b->a);
    spt_budget_key(q->endpoint, &key);
    enum status result = status_ok;
    if (str_eq(q->method, STR("GET"))) {
        result = budget_get(b, q, buf_str(&key), stop, out, refusal, err);
    } else {
        // Before it goes too: a release in the middle of it leaves what is kept here to the next session.
        platform_mutex_lock(&b->lock);
        budget_changed(b, buf_str(&key));
        platform_mutex_unlock(&b->lock);
        result = budget_send(b, q, stop, out, refusal, err);
        // without an answer it may have been done all the same
        if (result == status_ok || refusal->status == 0 || refusal->status >= 500) {
            platform_mutex_lock(&b->lock);
            budget_changed(b, buf_str(&key));
            platform_mutex_unlock(&b->lock);
        }
    }
    buf_drop(&key);
    return result;
}

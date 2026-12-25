// How the session spends Spotify's Web API (spotify-player 0.25.8's client/budget.rs, and client/middleware.rs as the
// session uses it; SES-1020's P14): every request the session sends, its own and every PC's, goes through here.
//
// - Each waits its turn under a budget held well below any rate Spotify has refused: 10 requests in any 30 seconds,
//   200 in any hour.
// - Identical GETs are one request: one on its way or answered within the last second answers the next.
// - What he pressed (anything but a GET: pause, next, louder) goes at once, whatever the windows asked: it is held only
//   by a count of its own, as large (a key held down).
// - The library's answers are kept until it is refreshed or something changes it, over a release too
//   (spt_budget_kept_give, spt_budget_kept_take).
// - Once Spotify refuses with a Retry-After, nothing is sent until it has passed: each request is refused with the
//   time left, which the PC that asked waits out.
// - What was sent and refused is told on to the next session's (spt_budget_give, spt_budget_take): a release of ix, or
//   another PC, forgets neither.
#ifndef SPT_BUDGET_H
#define SPT_BUDGET_H

#include "base.h"
#include "decl.h"
#include "librespot.h"

#include <retry.h>

struct spt_budget_pace {
    uint32_t per_window; // requests sent in any window_ms, Spotify's own window
    uint64_t window_ms;
    uint32_t per_hour; // requests sent in any hour_ms (SPT_BUDGET_SENT_MAX at most)
    uint64_t hour_ms;
    uint64_t same_ms; // how long a GET's answer answers the same one again
    // The longest a request is held here for its turn. One whose turn is later is refused with the time to it, as a
    // PC's call lasts 3 minutes and its caller can tell him.
    uint64_t hold_ms;
};
#define SPT_BUDGET_SENT_MAX 200
extern const struct spt_budget_pace spt_budget_pace_spotify;

struct spt_budget;
struct spt_budget *spt_budget_new(struct allocator *a, const struct spt_budget_pace *pace);
// Nothing may be on it.
void spt_budget_free(struct spt_budget *b);

// A request, and how it is sent once its turn has come: endpoint is after /v1/, with its query.
struct spt_budget_ask {
    str method, endpoint;
    bool has_body;
    str body;
    bool at_once; // refused, rather than held here, when its turn isn't now
    void *ctx;
    enum status (*send)(void *ctx, const struct spt_budget_ask *q, struct buf *out,
                        struct librespot_web_refusal *refusal, struct error *err);
};
// Sends it in its turn, or answers it with what the same one was answered; the body appended to out. When refused,
// *refusal says by what status: a 429, with its Retry-After, is Spotify's or the budget's own. stop, needed, ends
// every wait here (the session's run ending).
STATUS enum status spt_budget_call(struct spt_budget *b, const struct spt_budget_ask *q, struct retry_stop *stop,
                                   struct buf *out, struct librespot_web_refusal *refusal, struct error *err);

// What the next budget goes on counting from, on whichever PC and after a release: when each request of the last hour
// was sent, the oldest first, and until when Spotify's refusal holds (0: none does), in milliseconds since 1970.
struct spt_budget_sent {
    int64_t at_ms[SPT_BUDGET_SENT_MAX];
    size_t count;
    int64_t refused_until_ms;
    uint64_t changes; // how often that changed in this budget; not told on
};
void spt_budget_give(struct spt_budget *b, struct spt_budget_sent *out);
// In place of what it counted itself.
void spt_budget_take(struct spt_budget *b, const struct spt_budget_sent *in);

// refused_for: how long a caller waits out a 429 before it asks again: its Retry-After, or 5 s when it gave none, and
// a second more; a day at most.
uint64_t spt_web_held_s(bool has_retry_after, uint64_t retry_after_s);

// refresh_library: every kept answer forgotten, so the library loads from Spotify again.
void spt_budget_refresh(struct spt_budget *b);

// The kept answers as the next session on this PC takes them, the newest first.
#define SPT_BUDGET_ANSWER_FIELDS(X)                                                                                    \
    X(string, key, "key")                                                                                              \
    X(string, body, "body")
DECL_RECORD(spt_budget_answer, SPT_BUDGET_ANSWER_FIELDS);
#define SPT_BUDGET_ANSWERS_FIELDS(X)                                                                                   \
    X(i64, name, "name")                                                                                               \
    X(list(record(spt_budget_answer)), answers, "answers")
DECL_RECORD(spt_budget_answers, SPT_BUDGET_ANSWERS_FIELDS);
// Appended to out under a name, by which the one who takes them knows that they are the last session's (Carried's
// library_ms): a session on another PC meanwhile may have changed the library. The newest few MB.
void spt_budget_kept_give(struct spt_budget *b, int64_t name, struct buf *out);
// Kept from now on, beside what is kept already; *count how many. Fails, with none, when they have another name.
STATUS enum status spt_budget_kept_take(struct spt_budget *b, int64_t name, str given, size_t *count,
                                        struct error *err);

// endpoint_key: an endpoint with its query's pairs in order, appended to out, so a query in any order is one key.
void spt_budget_key(str endpoint, struct buf *out);
// is_library: whether a key's answer changes only when spt changes it or on a refresh.
bool spt_budget_is_library(str key);

#endif

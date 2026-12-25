// What the pages ask the session for, by what each shows: whether an answer is still awaited, and why the last one
// failed. A page with nothing to show says which of the two it is, and the watcher (spt_client_page_events) asks
// again for one that failed: after a while, or once the session is back when it was out of reach. It has a lock of its
// own, so a request is noted wherever it is sent.
#ifndef SPT_LOADS_H
#define SPT_LOADS_H

#include "base.h"
#include "platform/thread.h"

// How long after a failure a page still shown asks again.
#define SPT_LOAD_AGAIN_MS ((uint64_t)30 * 1000)
// What is kept: a page's worth and those before it. The oldest that failed goes first.
#define SPT_LOADS_MAX 32

struct spt_load {
    struct buf key; // a context's or a track's URI, or a SPT_LOAD_ key below
    uint32_t asked; // the requests sent and not yet answered
    bool failed;
    struct buf why; // failed: the reason, as it is shown
    uint64_t again_ms; // failed: when it may be asked for again, on platform_timer_ms's clock
};

struct spt_loads {
    struct allocator *a;
    struct platform_mutex lock;
    struct spt_load items[SPT_LOADS_MAX];
    size_t len;
    bool away; // the session is out of reach
};

#define SPT_LOAD_PLAYLISTS "library:playlists"
#define SPT_LOAD_ALBUMS "library:albums"
#define SPT_LOAD_ARTISTS "library:artists"
#define SPT_LOAD_CATEGORIES "browse"
#define SPT_LOAD_SAVED_RADIO "saved radio"
#define SPT_LOAD_USER "user"
// The query, or the category's id, follows.
#define SPT_LOAD_SEARCH "search:"
#define SPT_LOAD_CATEGORY "browse:"

void spt_loads_init(struct spt_loads *l, struct allocator *a);
void spt_loads_drop(struct spt_loads *l);

// A request for key was sent.
void spt_loads_asked(struct spt_loads *l, str key);
// One was answered: why is empty when it worked, and what failed before is forgotten.
void spt_loads_answered(struct spt_loads *l, str key, str why, uint64_t now_ms);

bool spt_loads_awaited(struct spt_loads *l, str key);
// Whether the last answer was a failure, its reason appended to why (nullptr for the bare question).
bool spt_loads_failed(struct spt_loads *l, str key, struct buf *why);
// Whether it may be asked for: it isn't awaited, no failure of it is newer than SPT_LOAD_AGAIN_MS or came with the session
// out of reach until now, and not every place is awaited.
bool spt_loads_due(struct spt_loads *l, str key, uint64_t now_ms);
// Whether the session can be reached: what failed may be asked for at once when it can again.
void spt_loads_reached(struct spt_loads *l, bool reached);
// When the next of what failed may be asked for again, after now_ms; UINT64_MAX: none by the time alone.
uint64_t spt_loads_next(struct spt_loads *l, uint64_t now_ms);

#endif

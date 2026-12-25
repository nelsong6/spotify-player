// The client requests the app is handling and the ones that failed recently, so the running app's
// state can be read from the command line (get key app) (state/requests.rs).
#ifndef SPT_REQUESTS_H
#define SPT_REQUESTS_H

#include "base.h"
#include "decl.h"

#define SPT_MAX_FAILURES 20

// A failed request, and when it failed in seconds since the Unix epoch.
#define SPT_REQUEST_FAILURE_FIELDS(X)                                                                                  \
    X(string, request, "request")                                                                                      \
    X(string, error, "error")                                                                                          \
    X(u64, at, "at")
DECL_RECORD(spt_request_failure, SPT_REQUEST_FAILURE_FIELDS);

#define SPT_IN_FLIGHT_FIELDS(X)                                                                                        \
    X(string, request, "request")                                                                                      \
    X(u64, running_ms, "running_ms")
DECL_RECORD(spt_in_flight, SPT_IN_FLIGHT_FIELDS);

struct spt_request {
    uint64_t id;
    struct buf request;
    str action; // what it does, for one a person asked for; empty otherwise
    uint64_t started_ms;
};

struct spt_request_tracker {
    struct allocator *a;
    uint64_t next_id;
    struct spt_request *in_flight; // by id
    size_t in_flight_len, in_flight_cap;
    struct spt_request_failure failures[SPT_MAX_FAILURES]; // oldest first
    size_t failure_len;
};

void spt_request_tracker_init(struct spt_request_tracker *t, struct allocator *a);
void spt_request_tracker_drop(struct spt_request_tracker *t);
// A request starts; its id. action lives as long as the program (a string literal).
uint64_t spt_request_start(struct spt_request_tracker *t, str request, str action);
// What it asked for shows, though not all of it yet: nobody waits for it any more (spt_request_slowest_action).
void spt_request_shows(struct spt_request_tracker *t, uint64_t id);
// It ends; a failure is kept, the oldest past SPT_MAX_FAILURES dropped.
void spt_request_finish(struct spt_request_tracker *t, uint64_t id, bool failed, str error);
// The longest-running request a person asked for: its action and how long it has run. False when there is none.
bool spt_request_slowest_action(const struct spt_request_tracker *t, str *action, uint64_t *running_ms);
// The requests running (by id, as spt_in_flight records) and the failures, each written by w as a
// JSON list, as the CLI's get key app shows them.
void spt_request_write_in_flight(const struct spt_request_tracker *t, struct decl_json_writer *w);
void spt_request_write_failures(const struct spt_request_tracker *t, struct decl_json_writer *w);

#endif

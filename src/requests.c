// The client requests the app is handling and the ones that failed recently (state/requests.rs).
#include "requests.h"

#include "platform.h"

#include <string.h>

DECL_DESCRIBE(spt_request_failure, SPT_REQUEST_FAILURE_FIELDS);
DECL_DESCRIBE(spt_in_flight, SPT_IN_FLIGHT_FIELDS);

void spt_request_tracker_init(struct spt_request_tracker *t, struct allocator *a) {
    *t = (struct spt_request_tracker){.a = a};
}

void spt_request_tracker_drop(struct spt_request_tracker *t) {
    for (size_t i = 0; i < t->in_flight_len; i++) buf_drop(&t->in_flight[i].request);
    if (t->in_flight != nullptr) ALLOC_DROP(t->a, t->in_flight, t->in_flight_cap);
    for (size_t i = 0; i < t->failure_len; i++) decl_drop(&spt_request_failure_decl, &t->failures[i]);
    *t = (struct spt_request_tracker){0};
}

uint64_t spt_request_start(struct spt_request_tracker *t, str request, str action) {
    if (t->in_flight_len == t->in_flight_cap) {
        size_t cap = t->in_flight_cap == 0 ? 8 : t->in_flight_cap * 2;
        struct spt_request *grown = ALLOC(t->a, struct spt_request, cap);
        if (t->in_flight_len > 0) memcpy(grown, t->in_flight, t->in_flight_len * sizeof *grown);
        if (t->in_flight != nullptr) ALLOC_DROP(t->a, t->in_flight, t->in_flight_cap);
        t->in_flight = grown;
        t->in_flight_cap = cap;
    }
    // ids only grow, so appending keeps the list in id order
    struct spt_request *r = &t->in_flight[t->in_flight_len++];
    *r = (struct spt_request){.id = ++t->next_id, .action = action, .started_ms = platform_timer_ms()};
    buf_init(&r->request, t->a);
    buf_put(&r->request, request);
    return r->id;
}

void spt_request_shows(struct spt_request_tracker *t, uint64_t id) {
    for (size_t i = 0; i < t->in_flight_len; i++) {
        if (t->in_flight[i].id == id) t->in_flight[i].action = (str){0};
    }
}

void spt_request_finish(struct spt_request_tracker *t, uint64_t id, bool failed, str error) {
    size_t at = 0;
    while (at < t->in_flight_len && t->in_flight[at].id != id) at++;
    if (at == t->in_flight_len) return;
    struct spt_request r = t->in_flight[at];
    memmove(&t->in_flight[at], &t->in_flight[at + 1], (t->in_flight_len - 1 - at) * sizeof r);
    t->in_flight_len--;
    if (!failed) {
        buf_drop(&r.request);
        return;
    }
    if (t->failure_len == SPT_MAX_FAILURES) {
        decl_drop(&spt_request_failure_decl, &t->failures[0]);
        memmove(&t->failures[0], &t->failures[1], (SPT_MAX_FAILURES - 1) * sizeof t->failures[0]);
        t->failure_len--;
    }
    struct spt_request_failure *f = &t->failures[t->failure_len++];
    *f = (struct spt_request_failure){.request = r.request};
    buf_init(&f->error, t->a);
    buf_put(&f->error, error);
    int64_t now = platform_unix_ms();
    f->at = now > 0 ? (uint64_t)now / 1000 : 0;
}

bool spt_request_slowest_action(const struct spt_request_tracker *t, str *action, uint64_t *running_ms) {
    uint64_t now = platform_timer_ms();
    bool found = false;
    for (size_t i = 0; i < t->in_flight_len; i++) {
        const struct spt_request *r = &t->in_flight[i];
        if (r->action.len == 0) continue;
        uint64_t running = now - r->started_ms;
        // max_by_key keeps the last of equals
        if (!found || running >= *running_ms) {
            found = true;
            *action = r->action;
            *running_ms = running;
        }
    }
    return found;
}

void spt_request_write_in_flight(const struct spt_request_tracker *t, struct decl_json_writer *w) {
    uint64_t now = platform_timer_ms();
    decl_json_array_begin(w);
    for (size_t i = 0; i < t->in_flight_len; i++) {
        struct spt_in_flight f = {.request = t->in_flight[i].request, .running_ms = now - t->in_flight[i].started_ms};
        decl_json_value(w, &spt_in_flight_decl, &f);
    }
    decl_json_array_end(w);
}

void spt_request_write_failures(const struct spt_request_tracker *t, struct decl_json_writer *w) {
    decl_json_array_begin(w);
    for (size_t i = 0; i < t->failure_len; i++) decl_json_value(w, &spt_request_failure_decl, &t->failures[i]);
    decl_json_array_end(w);
}

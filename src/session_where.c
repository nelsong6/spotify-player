#include "session_where.h"

#include "asks.h"
#include "session_app.h"
#include "utils.h"

#include <house_backend_pc.h>
#include <house_pcs.h>

// A PC that keeps a copy of the backend's knows who has the session; one that doesn't asks one that does.
static str cast_where_holder(void *ctx, struct retry_stop *stop) {
    (void)ctx;
    const str here = house_backend_pc_holder(STR(HOUSE_BACKEND_JOB_SPOTIFY));
    if (here.len > 0) {
        return here;
    }
    struct buf pc;
    buf_init(&pc, alloc_heap());
    struct error err;
    if (spt_where_plays_ask(&pc, stop, &err) != status_ok) {
        spt_log(spt_log_info, "Which PC the session plays on isn't known: %s", err.text);
    }
    const struct house_pc *there = house_pc_named(buf_str(&pc)); // its name outlasts the answer
    buf_drop(&pc);
    return there != nullptr ? str_from(there->name) : STR("");
}

struct spt_cast_session spt_cast_session_ix(void) {
    return (struct spt_cast_session){.link = authclient_link_ix(), .where = cast_where_holder};
}

// How a PC reaches ix's own music session: over the PCs' link, at the PC the backend has given it to.
#ifndef SPT_SESSION_WHERE_H
#define SPT_SESSION_WHERE_H

#include "base.h"

#include <authclient_link.h>
#include <retry.h>

// Where the session runs: the PC the backend has given it to, "" while none has it; a test's own. stop ends the wait for
// that at once, as "".
typedef str spt_cast_where_fn(void *ctx, struct retry_stop *stop);

// How a PC reaches the session: the PCs' link (authclient_link_ix; nullptr when this ix has none), and where.
struct spt_cast_session {
    struct authclient_link *link;
    spt_cast_where_fn *where;
    void *ctx;
};
// The session as this ix reaches it: its own link to the PCs (nullptr in a test's world), and the PC the
// backend has given the session to.
struct spt_cast_session spt_cast_session_ix(void);

#endif

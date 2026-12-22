// The bring's own (src/brought.c), apart from spotify_player.h's spt_bring_before.
#ifndef SPT_BROUGHT_H
#define SPT_BROUGHT_H

#include <house.h>

// Whether this run's bring is made. The session keeps no play before it is: a new play would take the number of one that
// still lies on the house's log.
bool spt_brought_is(void);
// A test's own house, whose rows from before are brought in, in place of this PC's; nullptr for this PC's again. The
// bring is made again after it.
void spt_brought_from(struct house_host *h);

#endif

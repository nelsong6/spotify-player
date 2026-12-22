// What he asked for that changes something and isn't done ("add to the playlist"), and what of it failed as spt closed:
// the save has it (saved.c), and the next window names what it finds there. It has a lock of its own, and takes no other
// while it holds it: a key is handled under the state's lock and sends its request there.
#ifndef SPT_CHANGES_H
#define SPT_CHANGES_H

#include "base.h"
#include "platform/thread.h"

struct spt_changes {
    struct platform_mutex lock;
    struct strs names; // literals (spt_client_request_action), in the order asked
};

void spt_changes_init(struct spt_changes *c, struct allocator *a);
void spt_changes_drop(struct spt_changes *c);

// One was asked for. name outlives the list.
void spt_changes_asked(struct spt_changes *c, str name);
// The oldest of that name is over.
void spt_changes_over(struct spt_changes *c, str name);
// Those open, with commas between, appended to out.
void spt_changes_text(struct spt_changes *c, struct buf *out);

#endif

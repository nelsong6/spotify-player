// What he asked for that changes something and isn't done ("add to the playlist"), and what of it failed as spt closed:
// the save has it (saved.c), and the next window names what it finds there, or says it to the session again. It has a
// lock of its own, and takes no other while it holds it: a key is handled under the state's lock and sends its request
// there.
#ifndef SPT_CHANGES_H
#define SPT_CHANGES_H

#include "base.h"
#include "decl.h"
#include "platform/thread.h"

// One of them: its name (spt_client_request_action), and the words the session is told for it (spt_steer's) where the
// next window may say them again.
#define SPT_CHANGE_FIELDS(X)                                                                                           \
    X(string, name, "name")                                                                                            \
    X(string, words, "words")                                                                                          \
    X(i64, at_ms, "at_ms") /* asked for, Unix time */
DECL_RECORD(spt_change, SPT_CHANGE_FIELDS);
#define SPT_CHANGE_LIST_FIELDS(X) X(list(record(spt_change)), items, "items")
DECL_RECORD(spt_change_list, SPT_CHANGE_LIST_FIELDS);

struct spt_changes {
    struct platform_mutex lock;
    struct allocator *a;
    struct spt_change_list open; // in the order asked
};

void spt_changes_init(struct spt_changes *c, struct allocator *a);
void spt_changes_drop(struct spt_changes *c);

// One was asked for.
void spt_changes_asked(struct spt_changes *c, str name);
// The oldest of that name may be said again in these words by the next window; empty: it may not.
void spt_changes_words(struct spt_changes *c, str name, str words);
// The oldest of that name is over.
void spt_changes_over(struct spt_changes *c, str name);
// Those open, appended: the names of the ones without words to undone, with commas between; the others to again, a line
// each: when it was asked for, a space, the words.
void spt_changes_text(struct spt_changes *c, struct buf *undone, struct buf *again);

// What the words tell the session, as the screen names it.
str spt_changes_named(str words);
// Whether the session may be told the words once more though it may have heard them already: they say how the music is to be.
// A step ("next") would be a second one, and a song begun would begin anew.
bool spt_changes_twice(str words);
// The next line of again, taken off its front; false: there is none, or it isn't one of these.
bool spt_changes_next(str *again, int64_t *at_ms, str *words);

#endif

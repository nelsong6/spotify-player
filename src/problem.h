// What's wrong right now, so the screen can say so (problem.rs). The session and each PC keep their
// own list; the session's comes to every PC over the shared screen, and a PC shows both. A problem
// stays until the code that found it sees it fixed, or until its deadline passes.
#ifndef SPT_PROBLEM_H
#define SPT_PROBLEM_H

#include "base.h"
#include "decl.h"

// Kinds of problem, the most urgent first: the screen shows the first one. A kind from a newer
// release reads as other.
#define SPT_PROBLEM_KINDS(X)                                                                                           \
    X(spt_problem_screen, "screen")                                                                                    \
    X(spt_problem_no_player, "no_player")                                                                              \
    X(spt_problem_audio, "audio")                                                                                      \
    X(spt_problem_output, "output")                                                                                    \
    X(spt_problem_approval, "approval")                                                                                \
    X(spt_problem_radio_stopped, "radio_stopped")                                                                      \
    X(spt_problem_command, "command")                                                                                  \
    X(spt_problem_sign_in, "sign_in")                                                                                  \
    X(spt_problem_saved_session, "saved_session")                                                                      \
    X(spt_problem_keeper, "keeper")                                                                                    \
    X(spt_problem_follow, "follow")                                                                                    \
    X(spt_problem_history, "history")                                                                                  \
    X(spt_problem_waiting, "waiting")                                                                                  \
    X(spt_problem_other, "other")

enum spt_problem_kind : int32_t {
#define SPT_PROBLEM_KIND_(id, word) id,
    SPT_PROBLEM_KINDS(SPT_PROBLEM_KIND_)
#undef SPT_PROBLEM_KIND_
};

struct spt_problem_kind_value {
    enum spt_problem_kind kind;
};
extern const struct decl_type spt_problem_kind_value_decl;

// When it started and when it stops being shown (a problem that passes by itself), in milliseconds
// since the Unix epoch.
#define SPT_PROBLEM_FIELDS(X)                                                                                          \
    X(custom(spt_problem_kind_value), kind, "kind")                                                                    \
    X(string, text, "text")                                                                                            \
    X(i64, since_ms, "since_ms")                                                                                       \
    X(opt(i64), until_ms, "until_ms")
DECL_RECORD(spt_problem, SPT_PROBLEM_FIELDS);

// A list of problems, as the screen's message holds them.
#define SPT_PROBLEMS_FIELDS(X) X(list(record(spt_problem)), items, "items")
DECL_RECORD(spt_problems, SPT_PROBLEMS_FIELDS);

bool spt_problem_is_current(const struct spt_problem *p, int64_t now_ms);

// Reports a problem that lasts until cleared.
void spt_problem_set(enum spt_problem_kind kind, str text);
// Reports a problem that passes by itself after duration_ms.
void spt_problem_show_for(enum spt_problem_kind kind, str text, uint64_t duration_ms);
// Reports a wait that ends after duration_ms, keeping a longer one already reported.
void spt_problem_wait(enum spt_problem_kind kind, str text, uint64_t duration_ms);
void spt_problem_clear(enum spt_problem_kind kind);
// The text of a current problem of the kind, appended to out (nullptr: only asked); false when there is none.
bool spt_problem_get(enum spt_problem_kind kind, struct buf *out);
// This process's current problems, the most urgent first, copied into out (which must be empty).
void spt_problems_current(struct spt_problems *out, struct allocator *a);
// A number that changes whenever the list does.
uint64_t spt_problems_version(void);

// Drops the list, as the program ends.
void spt_problems_finish(void);

// The session's own list, on the PC holding it: its problems go to every PC over the shared screen. told is called
// after each change, on the thread that made it (nullptr: no more); the list goes as the session stops here.
void spt_session_problem_set(enum spt_problem_kind kind, str text);
void spt_session_problem_wait(enum spt_problem_kind kind, str text, uint64_t duration_ms);
void spt_session_problem_clear(enum spt_problem_kind kind);
void spt_session_problems_current(struct spt_problems *out, struct allocator *a);
void spt_session_problems_watch(void (*told)(void *ctx), void *ctx);
void spt_session_problems_finish(void);

// The time now, in milliseconds since the Unix epoch, as the problems keep it.
int64_t spt_problem_now_ms(void);

#endif

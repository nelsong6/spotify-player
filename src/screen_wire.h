// The shared screen's wire (screen/mod.rs): the session on the home cluster keeps what the screen
// shows and passes it to every PC; one PC at a time is in control and changes it. Messages are one
// JSON object per line, in the Rust's serde forms, since the session (still in Rust) reads them.
#ifndef SPT_SCREEN_WIRE_H
#define SPT_SCREEN_WIRE_H

#include "base.h"
#include "decl.h"
#include "problem.h"

// The session's port for the shared screen.
#define SPT_SCREEN_PORT 1706

// The calls to the session's holder (screen_serve.h says what each is).
#define SPT_SCREEN_KIND "spotify-player.screen"
#define SPT_SCREEN_SAY_KIND "spotify-player.screen-say"

// A PC playing the session's audio, as the cast server knows it: its host name, its name, and
// whether it is muted.
#define SPT_PC_FIELDS(X)                                                                                               \
    X(string, id, "id")                                                                                                \
    X(string, name, "name")                                                                                            \
    X(bool, muted, "muted")
DECL_RECORD(spt_pc, SPT_PC_FIELDS);

// What the session plays, which the PCs show instead of asking Spotify: its playback and queue (as
// rspotify writes them), when the progress was read (ms since the Unix epoch), whether the playback
// is where the session left off (play resumes it), and whether something else drives Spotify.
#define SPT_SESSION_PLAYBACK_FIELDS(X)                                                                                 \
    X(opt(raw), playback, "playback")                                                                                  \
    X(opt(raw), queue, "queue")                                                                                        \
    X(i64, at_ms, "at_ms")                                                                                             \
    X(bool, left_off, "left_off", .flags = DECL_DEFAULT)                                                               \
    X(bool, following, "following", .flags = DECL_DEFAULT)
DECL_RECORD(spt_session_playback, SPT_SESSION_PLAYBACK_FIELDS);

// From the session to every PC, whenever any of it changes: the PC in control, the screen (none
// until a PC first takes control), the PCs, the playback (a spt_session_playback) and the
// session's problems.
#define SPT_FROM_SESSION_FIELDS(X)                                                                                     \
    X(opt(string), controller, "controller")                                                                           \
    X(opt(raw), screen, "screen")                                                                                      \
    X(list(record(spt_pc)), pcs, "pcs", .flags = DECL_DEFAULT)                                                         \
    X(opt(raw), playback, "playback", .flags = DECL_DEFAULT)                                                           \
    X(list(record(spt_problem)), problems, "problems", .flags = DECL_DEFAULT)
DECL_RECORD(spt_from_session, SPT_FROM_SESSION_FIELDS);

// From a PC to the session: this PC takes control, or what the screen shows now (from the PC in control). The PC is
// the one the link proves; pc says it too, as the Rust's did. Following Spotify is a call of its own
// (session_app.h's SPT_SESSION_FOLLOW_KIND).
#define SPT_TO_SESSION_TAKE_FIELDS(X) X(string, pc, "pc")
DECL_RECORD(spt_to_session_take_of, SPT_TO_SESSION_TAKE_FIELDS);
#define SPT_TO_SESSION_SCREEN_FIELDS(X)                                                                                \
    X(string, pc, "pc")                                                                                                \
    X(raw, screen, "screen")
DECL_RECORD(spt_to_session_screen_of, SPT_TO_SESSION_SCREEN_FIELDS);
#define SPT_TO_SESSION_FIELDS(X)                                                                                       \
    X(opt(record(spt_to_session_take_of)), take, "take")                                                               \
    X(opt(record(spt_to_session_screen_of)), screen, "screen")
DECL_RECORD(spt_to_session, SPT_TO_SESSION_FIELDS);

// From a PC to the session, each a line ending in a newline, appended to out: this PC takes
// control; what the screen shows now (screen_json, from the PC in control); follow Spotify instead
// of driving it, until spt drives again.
void spt_to_session_take(struct buf *out, str pc);
void spt_to_session_screen(struct buf *out, str pc, str screen_json);
void spt_to_session_follow(struct buf *out);

#endif

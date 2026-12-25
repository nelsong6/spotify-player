// The shared screen, on the PC the session is on (screen/session.rs; SES-1020's P13): it keeps what the
// screen shows and passes it to every PC over the PCs' link, one PC at a time in control. The wire is
// screen_wire.h's, and screen_pc.h is a PC's side.
//
// Two kinds of call, each from a PC the link proves (its name is who the call is from, not what it says):
// - SPT_SCREEN_KIND, no body: answered with a line of JSON (a spt_from_session) at once and at every change, for as
//   long as the PC wants them and the session runs here; a PC that falls behind gets the newest only;
// - SPT_SCREEN_SAY_KIND: one spt_to_session line: the PC takes control, or, in control, shows this now.
#ifndef SPT_SCREEN_SERVE_H
#define SPT_SCREEN_SERVE_H

#include "base.h"
#include "cast_serve.h"
#include "problem.h"

#include <authclient_link.h>

// How often at most the screen is kept while it keeps changing.
#define SPT_SCREEN_KEEP_MS ((uint64_t)2000)

struct spt_screen_server_config {
    struct allocator *a;
    struct authclient_link *link;
    void *ctx;
    // The screen last kept, as JSON, and the PC in control of it, each appended (nothing: none was), read as the session
    // starts here; and both kept, on a thread of the server's own.
    enum status (*load)(void *ctx, struct buf *screen, struct buf *controller, struct error *err);
    enum status (*keep)(void *ctx, str screen_json, str controller, struct error *err);
};

struct spt_screen_server;

// Answers the two kinds on the link from now on; refused until spt_screen_server_live.
STATUS enum status spt_screen_server_start(const struct spt_screen_server_config *config,
                                           struct spt_screen_server **out, struct error *err);
// Whether the session runs here. Once it does, the kept screen is read and shown, the PC in control that was: a release
// of ix restarts them both, and he goes on where he was. Once it doesn't, every PC's stream ends (a PC asks where it is
// again, and the one in control takes it there).
void spt_screen_server_live(struct spt_screen_server *s, bool live);
// The PCs playing the session (the cast's), and what the session plays (a spt_session_playback's JSON, on one line).
void spt_screen_server_pcs(struct spt_screen_server *s, const struct spt_cast_pc *pcs, size_t count);
void spt_screen_server_playback(struct spt_screen_server *s, str playback_json);
// The session's problems (problem.h), taking what they own.
void spt_screen_server_problems(struct spt_screen_server *s, struct spt_problems *problems);
// ix ends: the last change is kept now, waited for ms at most, while what keep asks still answers.
void spt_screen_server_ends(struct spt_screen_server *s, uint64_t ms);
// No longer answers, keeps what is still to be kept, and lets everything go.
void spt_screen_server_end(struct spt_screen_server *s);

#endif

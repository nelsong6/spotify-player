// The relay's answers, on the PC the session is on (relay/session.rs; SES-1020's P13): a PC's requests
// come as calls of SPT_RELAY_KIND over the PCs' link, which proves the PC, and go on the session's own Spotify
// sign-in. relay.h is the PCs' side.
#ifndef SPT_RELAY_SERVE_H
#define SPT_RELAY_SERVE_H

#include "approval.h"
#include "base.h"
#include "librespot.h"
#include "spotify_player.h"

#include <authclient_link.h>

// What the session does for each request; each is called on the call's own thread, several at once.
struct spt_relay_hooks {
    struct allocator *a;
    void *ctx;
    // Whether the session runs here.
    bool (*live)(void *ctx);
    // A Web API request on the session's token: method to /v1/<endpoint>, with the JSON body when json isn't nullptr;
    // the answer's body appended to out. Fails as spt_web_session_call does, *refusal saying what Spotify answered.
    enum status (*web)(void *ctx, str method, str endpoint, const str *json, struct buf *out,
                       struct librespot_web_refusal *refusal, struct error *err);
    // The library loaded from Spotify again, from the next request for it on.
    void (*refresh)(void *ctx);
    // A new approval's code traded, and the token it gives kept (spt_sign_in_approve).
    enum status (*approve)(void *ctx, const struct spt_approval *approval, struct error *err);
    // Mutes or unmutes a PC playing the session; false when it isn't playing it.
    bool (*mute)(void *ctx, str pc, bool muted);
    // Resumes the radio where it left off, playing it.
    enum status (*resume)(void *ctx, struct error *err);
    // The session's own player told what to do (spt_steer's what).
    enum status (*steer)(void *ctx, str what, enum spt_steered *how, struct error *err);
    // A track's lyrics, a radio's tracks, an artist's page, a list's songs and a cover, each appended to out as
    // relay_spotify.h gives it.
    enum status (*lyrics)(void *ctx, str track_id, struct buf *out, struct error *err);
    enum status (*radio)(void *ctx, str seed_uri, struct buf *out, struct error *err);
    enum status (*artist)(void *ctx, str artist_id, struct buf *out, struct error *err);
    enum status (*list)(void *ctx, str playlist_id, struct buf *out, struct error *err);
    enum status (*image)(void *ctx, str query, struct buf *out, struct error *err);
};

// Answers the relay's calls on link with hooks, which stay the caller's and last until spt_relay_unserve.
void spt_relay_serve(struct authclient_link *link, struct spt_relay_hooks *hooks);
// No longer answers them; returns once none is in hooks.
void spt_relay_unserve(struct authclient_link *link);

// The answer to /spt/steer/<what>, in a word.
str spt_relay_steered(enum spt_steered how);
// How long spt_steer tries to reach the session, and then waits for its answer. The session does nothing after that.
#define SPT_STEER_MS ((uint64_t)4 * 1000)

// An answer's status line for a Web API call that failed as why says: Spotify's own ("404 Not Found") when it
// answered, or 502 when it didn't.
void spt_relay_web_status(str why, int64_t *status, struct buf *line);

#endif

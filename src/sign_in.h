// The music session's Web API sign-in, renewed without losing it (SES-1020). Spotify ends a refresh token as it gives the
// next, so an answer cut off, or one another PC never gets, is the sign-in gone for good. So:
// - a renewal has a thread and an HTTP side of its own, which no stop of the session cuts: once asked for, it is waited
//   for and kept. A caller that is stopped goes; the renewal doesn't.
// - none begins before this PC's token and home's are the same (secrets_same), and it is over only once home has the new
//   one, which is what the PC that takes over reads;
// - until then the job isn't given to another PC (spt_sign_in_may_end), and the World says that a restart would lose it
//   (lang_world_busy), so a release and ix's own move wait;
// - once the job may go, or the session stops, none begins (until spt_sign_in_opens; or the job wasn't taken after all).
// A renewal that a lost majority, a crash or a PC's shutdown catches between Spotify's answer and home's can still be lost.
#ifndef SPT_SIGN_IN_H
#define SPT_SIGN_IN_H

#include "approval.h"
#include "base.h"
#include "language.h"
#include "librespot.h"
#include "web_session.h"

#include <retry.h>

// How long the end of ix waits for a renewal under way.
#define SPT_SIGN_IN_END_MS 5000U

struct spt_sign_in;

struct spt_sign_in_config {
    struct allocator *a;
    str client_id;                                   // the account's own app
    const struct librespot_http_stand_in *stand_in; // a test's, in Spotify's place
    struct lang_world *world;                        // told while a renewal could be lost; nullptr: nobody
    // The token brought to the same here and at home; nullptr: ix/secrets' own. A test's stands in for home.
    enum status (*same)(void *ctx, struct error *err);
    void *ctx;
};

struct spt_sign_in *spt_sign_in_new(const struct spt_sign_in_config *config);
// The token as it is kept here.
STATUS enum status spt_sign_in_token(struct spt_web_token *t, struct allocator *a, struct error *err);
// The token renewed and kept here, unless another PC or caller did meanwhile: when it has expired, or is still stale, the
// one Spotify refused (empty: none was). Several callers share one renewal. Fails with why; and when stop is stopped,
// at once, while the renewal goes on.
STATUS enum status spt_sign_in_renew(struct spt_sign_in *s, str stale, struct retry_stop *stop, struct error *err);
// A new approval's code traded for a token, which is kept in place of the one there was: done as a renewal is, once the one
// under way is over. Fails with why, as a renewal does.
STATUS enum status spt_sign_in_approve(struct spt_sign_in *s, const struct spt_approval *approval, struct retry_stop *stop,
                                       struct error *err);
// Whether the last renewal failed because Spotify has ended the approval the token is of: only a new one helps.
bool spt_sign_in_over(struct spt_sign_in *s);
// Whether the job may go to another PC: no renewal is under way or still to reach home. Once it says so, none begins
// until the session starts again, or the job is still here 15 s later.
bool spt_sign_in_may_end(struct spt_sign_in *s);
// None begins from here on; one under way goes on.
void spt_sign_in_closes(struct spt_sign_in *s);
// The session starts here (again): renewals may begin.
void spt_sign_in_opens(struct spt_sign_in *s);
// ix ends: waits for a renewal under way, ms at most, and lets go of what it ran on; s itself stays, as what asks it may
// still do so, and renews nothing any more. One not over by then ends with ix: false.
bool spt_sign_in_end(struct spt_sign_in *s, uint64_t ms);

#endif

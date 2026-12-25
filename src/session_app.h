// The session app (SES-1020's P12): the half of spt-session that isn't librespot, run by the one PC the backend gives
// its job to (ix/house's house_backend_pc.h), in place of spt-session's two slots, its handover and its pod. That PC
// signs in with the stored credentials (ix/secrets), plays as the Connect device "Home" through
// ix/librespot's player and Spirc, serves the PCs its sound, the shared screen and their requests over their own link, reports its plays to Spotify (play_report.c), writes the play history as records
// (history.c), and pauses when no PC plays it aloud. While a song plays, neither a move of the job nor a release
// takes it: they wait for the song's end or a pause (not_yet.h). Stopped, the session ends within
// HOUSE_BACKEND_JOB_END_MS, where it was in the song is recorded, and the PC given it next plays on from there.
#ifndef SPT_SESSION_APP_H
#define SPT_SESSION_APP_H

#include "base.h"
#include "budget.h"
#include "decl.h"
#include "keeper.h"
#include "language.h"
#include "librespot.h"

#include <authclient_link.h>
#include <retry.h>

// A PC asks the session to follow Spotify (`F`): a call over the PCs' link to the PC it is on, no body.
#define SPT_SESSION_FOLLOW_KIND "spotify-player.follow"

// Whether a player event says the player is quiet now (*quiet) or playing (!*quiet); false: it says neither.
// Quiet: between tracks (end of track, one unavailable), paused or stopped; not: loading or playing. That the song after
// the one playing is unavailable says neither.
bool spt_session_quiet_of(const struct librespot_player_event *e, bool *quiet);
// What the PCs are told of a song that can't be played (an unavailable event), appended to out.
void spt_unplayed_text(const struct librespot_player_event *e, struct buf *out);

// --- The stored credentials (ix/secrets' spotify-player/credentials): librespot's credentials.json, as the wad
// brings it from spt-session's cache, and as each login's new ones are kept.

#define SPT_STORED_CREDENTIALS_FIELDS(X)                                                                               \
    X(string, username, "username")                                                                                    \
    X(i64, auth_type, "auth_type")                                                                                     \
    X(string, auth_data, "auth_data")
DECL_RECORD(spt_stored_credentials, SPT_STORED_CREDENTIALS_FIELDS);

// credentials.json into credentials (auth_data base64). Fails on JSON that isn't one, naming why.
STATUS enum status spt_credentials_read(str json, struct librespot_credentials *out, struct error *err);
// credentials as credentials.json, appended to out.
void spt_credentials_write(const struct librespot_credentials *c, struct buf *out);

// --- Pausing when nobody plays it aloud (listeners.rs)

// Whether the session should pause: it plays, and the PCs playing it aloud are known to be none.
bool spt_session_unheard(bool playing, bool heard_known, size_t heard_count);

// --- The app

// The stand-ins are what a test or a test world puts in Spotify's place (librespot's).
struct spt_session_app_config {
    struct allocator *a;
    str device_name; // "Home"
    uint16_t initial_volume;
    str release;  // the build, kept with each play; empty: none
    str client_id; // the Web API's client_id (D2), the account's own app; the session's own is Spotify's desktop's
    const struct spt_kept_playlist *kept; // the playlists the session keeps (keeper.h); none: it keeps none
    size_t kept_count;
    struct lang_world *world;     // the app's: told while a song plays (not_yet.h); nullptr: nobody is
    struct authclient_link *link; // the PCs' link: what the PCs reach of the session is served on it. Required
    const struct librespot_stand_in *ap_stand_in;
    const struct librespot_http_stand_in *http_stand_in;
    const struct librespot_dealer_stand_in *dealer_stand_in;
    const struct spt_budget_pace *pace; // nullptr: Spotify's (spt_budget_pace_spotify)
    str library_file; // where the library's answers are left for this PC's next session; empty: they aren't
};

struct spt_session_app;

// The app, nothing running yet. It is the process's: never let go, as the backend's job names it for as long as ix runs.
STATUS enum status spt_session_app_new(const struct spt_session_app_config *config, struct spt_session_app **out,
                                       struct error *err);
// The job's run (house_backend_pc.h's house_backend_job), app its ctx: the session started, tried again while it
// doesn't start, and stopped, its place recorded, once stop is.
void spt_session_app_run(void *app, struct retry_stop *stop);
// Its may_end: whether the session may be given to another PC now, asked for since asked_ms.
bool spt_session_app_may_end(void *app, uint64_t asked_ms);
// The app made, and its job followed from now on: nothing runs until the backend gives this PC the job.
STATUS enum status spt_session_app_start(const struct spt_session_app_config *config, struct spt_session_app **out,
                                         struct error *err);
// The PCs playing the session aloud now (the cast says): none pauses it.
void spt_session_app_heard(struct spt_session_app *app, const str *pcs, size_t count);
// A PC asks the session to follow Spotify: a call over link to pc, which it is on. Fails when there is no link or pc, and
// with what that PC said when it refused.
STATUS enum status spt_session_follow_ask(struct authclient_link *link, str pc, struct error *err);
// The session stopped, as ix ends, its place recorded: it isn't started here again. The job stays this PC's until its ix
// is gone.
void spt_session_app_end(struct spt_session_app *app);

#endif

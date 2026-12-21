// The session app (SES-1020's P12): the half of spt-session that isn't librespot, run by whichever PC holds the
// session's lease on the house (kb c-world-house-leases), in place of spt-session's two slots, its handover and its
// pod. The holder signs in with the stored credentials (ix/secrets), plays as the Connect device "Home" through
// ix/librespot's player and Spirc, reports its plays to Spotify (play_report.c), writes the play history as records
// (history.c), and pauses when no PC plays it aloud. A lease that moves waits for the quiet moment: between tracks
// or while paused, so no song is cut; one lost (the majority gone) stops at once.
#ifndef SPT_SESSION_APP_H
#define SPT_SESSION_APP_H

#include "base.h"
#include "budget.h"
#include "decl.h"
#include "keeper.h"
#include "librespot.h"

#include <house_pc.h>

// The service's name on the house, as a type is named.
#define SPT_SESSION_SERVICE "spotify-player.session"
// A PC asks the session to follow Spotify (`F`): a call over the PCs' link to the PC that holds its lease, no body.
#define SPT_SESSION_FOLLOW_KIND "spotify-player.follow"

// --- The lease, as the session app follows it: what to do as it changes and as the player goes quiet

enum spt_session_act : uint8_t {
    spt_session_act_none,
    spt_session_act_start,   // this PC holds the lease: start the session
    spt_session_act_stop,    // it holds it no more: stop at once (the lease has already gone)
    spt_session_act_hand,    // asked to hand it over, and quiet: stop, then release it (house_node_release)
    spt_session_act_release, // asked to hand it over with nothing running: release it
};

struct spt_session_lease {
    bool holds;   // the house says this PC may act on the service
    bool handing; // and asks it to hand the service over
    bool running; // the session runs here
    bool quiet;   // the player is between tracks or paused (or has nothing)
};

// A lease's news (house_pc_lease_watch's, or a test's house_pc_lease_look): what to do now.
enum spt_session_act spt_session_lease_told(struct spt_session_lease *l, const struct house_pc_lease *now);
// The player went quiet or stopped being so: what to do now.
enum spt_session_act spt_session_lease_quiet(struct spt_session_lease *l, bool quiet);
// Whether a session that isn't running is to be tried again: it didn't start, or its connection ended, and the lease is
// still this PC's to keep. Not while it is being handed over: then the lease's own next word is waited for.
bool spt_session_lease_waits(const struct spt_session_lease *l);
// Whether a player event says the player is quiet now (*quiet) or playing (!*quiet); false: it says neither.
// Quiet: between tracks (end of track, unavailable), paused or stopped; not: loading or playing.
bool spt_session_quiet_of(const struct librespot_player_event *e, bool *quiet);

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

// What a test or a test world puts in Spotify's place (librespot's stand-ins), and where the PCM goes.
struct spt_session_app_config {
    struct allocator *a;
    str device_name; // "Home"
    uint16_t initial_volume;
    const struct spt_kept_playlist *kept; // the playlists the session keeps (keeper.h); none: it keeps none
    size_t kept_count;
    str release;  // the build, kept with each play; empty: none
    str client_id; // the Web API's client_id (D2), the account's own app; the session's own is Spotify's desktop's
    struct authclient_link *link; // the PCs' link: the cast is served on it while the session runs here (P13)
    const struct librespot_stand_in *ap_stand_in;
    const struct librespot_http_stand_in *http_stand_in;
    const struct librespot_dealer_stand_in *dealer_stand_in;
    // The service's placement: members to run it on, best first, and those never to.
    const uint32_t *prefer;
    uint32_t prefer_count;
    const uint32_t *never;
    uint32_t never_count;
    const struct spt_budget_pace *pace; // nullptr: Spotify's (spt_budget_pace_spotify)
};

struct spt_session_app;

// Places the service on the house (quiet) and follows its lease from now on: this PC's member must be up
// (house_pc_host). Nothing runs until the house gives this PC the lease.
STATUS enum status spt_session_app_start(const struct spt_session_app_config *config, struct spt_session_app **out,
                                         struct error *err);
// The PCs playing the session aloud now (P13's cast says): none pauses it.
void spt_session_app_heard(struct spt_session_app *app, const str *pcs, size_t count);
// A PC asks the session to follow Spotify: a call to holder (house_pc_holder's) over link (authclient_link_ix's).
// Fails when there is no link or holder, and with what the holder said when it refused.
STATUS enum status spt_session_follow_ask(struct authclient_link *link, str holder, struct error *err);
// Stops following the lease, and the session with it, as ix ends; the lease stays this PC's member's
// (house_pc_leave).
void spt_session_app_end(struct spt_session_app *app);

#endif

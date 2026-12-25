// The relay (relay/mod.rs, relay/pc.rs): a PC's only way to Spotify. The session holds the house's
// one Spotify sign-in; a PC sends it the Web API requests it would have sent Spotify, plus the
// lyrics, radios and covers that need the session's sign-in or reach. Every request carries the
// key the session keeps beside the saved session; a PC has it from ix/secrets
// (spotify-player/relay-key, which a birth brings from the wad). Deleting the key revokes it; the
// session makes a new one.
#ifndef SPT_RELAY_H
#define SPT_RELAY_H

#include "base.h"
#include "decl.h"
#include "netclient.h"
#include "platform/thread.h"
#include "secrets.h"
#include "session_where.h"
#include "spotify_player.h"

// The session's port for the relay.
#define SPT_RELAY_PORT 1707

// The call: its body a spt_relay_ask, its answer a spt_relay_head as a line of JSON, then the body's bytes.
#define SPT_RELAY_KIND "spotify-player.relay"

// A request: the method, the path from the relay's root ("/v1/me/", "/spt/resume"), and the JSON body, if any.
#define SPT_RELAY_ASK_FIELDS(X)                                                                                        \
    X(string, method, "method")                                                                                        \
    X(string, path, "path")                                                                                            \
    X(opt(raw), json, "json")
DECL_RECORD(spt_relay_ask, SPT_RELAY_ASK_FIELDS);

// What an answer starts with: its status ("404 Not Found"), and the Retry-After Spotify gave, in seconds.
#define SPT_RELAY_HEAD_FIELDS(X)                                                                                       \
    X(i64, status, "status")                                                                                           \
    X(string, status_line, "status_line")                                                                              \
    X(opt(i64), retry_after, "retry_after")
DECL_RECORD(spt_relay_head, SPT_RELAY_HEAD_FIELDS);

struct spt_relay {
    struct allocator *a;
    // ix's own session (spt_relay_init_own): each request a call over the PCs' link, and none of the HTTP below.
    bool own;
    struct spt_cast_session session; // the PCs' link, and where the session runs
    struct retry_stop *stop;         // spt_relay_stop's: ends the calls, the tries and the waits a rate limit asks for
    struct netclient_client *http;
    struct netclient_cancel *cancel; // ends its requests where they are (spt_relay_stop)
    struct buf base; // "http://<host>:1707"
    struct platform_mutex lock;
    bool has_key;
    struct buf key;
    // How long a request keeps trying to reach the session, and how often (30 s and 1 s).
    uint64_t reconnect_ms;
    uint64_t reconnect_interval_ms;
    uint64_t answer_ms; // and waits for its answer, of ix's own session (3 minutes)
};

// The secret the key is (spotify-player/relay-key, which a birth brings from the wad: genesis-wad
// reads relay.key beside session_file on the NAS, from outside ix), and spt's declaration of its
// secrets, for secrets_check.
struct secrets_one spt_relay_key_secret(void);
struct secrets_app spt_relay_secrets(void);

// The relay's address on the session's host: cast_server's host (its port is Snapcast's) at the
// relay's port.
void spt_relay_base_url(struct buf *out, str cast_server);

// A relay at base (spt_relay_base_url), its key ix/secrets'. Its requests may wait 3 minutes for an
// answer: the session holds one while Spotify has asked it to wait.
void spt_relay_init(struct spt_relay *r, str base, struct allocator *a);
// A relay to ix's own session (spt_cast_session_ix), or a test's: a request is a call to the PC the session is on,
// which the link proves this PC to, so it has no address or key.
void spt_relay_init_own(struct spt_relay *r, struct spt_cast_session session, struct allocator *a);
void spt_relay_drop(struct spt_relay *r);
// Gives up every request on its way and any after it, from any thread: spt is ending.
void spt_relay_stop(struct spt_relay *r);

// An answer from the relay: its status, the Retry-After the session passed on from Spotify, and its
// body.
struct spt_relay_answer {
    uint16_t status;
    struct buf status_line; // "404 Not Found"
    bool has_retry_after;
    uint64_t retry_after_s;
    struct buf body;
};
void spt_relay_answer_drop(struct spt_relay_answer *answer);

// Sends method to path (from the relay's root: "/v1/me/", "/spt/resume") with the key, and a JSON
// body when json isn't nullptr. A refused key is read again once and the request sent again with a
// new one. While the session is out of reach (a new release taking it over), the request goes again
// every second for 30 s (ix/retry); one the session dropped part-way goes again only when it is a
// GET, since the session may have passed it on. Fails only when no answer came; any status is an
// answer.
STATUS enum status spt_relay_send(struct spt_relay *r, str method, str path, const str *json,
                                  struct spt_relay_answer *out, struct error *err);

// How the error of a request begins that the session was sent and gave no answer to.
#define SPT_RELAY_UNANSWERED "no answer from the session: "

// The session's own endpoints. Each fails with the session's reason when it answers 502, or with
// "the music session answered <status>: <body>" for any other failure.

// A track's synced lyrics, by its id: none set when the track has none.
struct spt_lyrics;
STATUS enum status spt_relay_lyrics(struct spt_relay *r, str track_id, struct spt_lyrics *out, struct error *err);
// The ids of a radio's tracks, as the session sends them (a JSON array of ids).
#define SPT_RADIO_IDS_FIELDS(X) X(list(string), ids, "ids")
DECL_RECORD(spt_radio_ids, SPT_RADIO_IDS_FIELDS);
// A radio's track ids, from its seed's URI.
STATUS enum status spt_relay_radio(struct spt_relay *r, str seed_uri, struct spt_radio_ids *out, struct error *err);
// An artist's page by their id, its JSON as librespot_artist_web_json gives it, appended to out.
STATUS enum status spt_relay_artist(struct spt_relay *r, str artist_id, struct buf *out, struct error *err);
// A list's songs as the session's player gets them (librespot_list_ids_json).
#define SPT_LIST_SONGS_FIELDS(X)                                                                                       \
    X(string, name, "name")                                                                                            \
    X(string, owner, "owner")                                                                                          \
    X(list(string), ids, "ids")
DECL_RECORD(spt_list_songs, SPT_LIST_SONGS_FIELDS);
STATUS enum status spt_relay_list(struct spt_relay *r, str playlist_id, struct spt_list_songs *out, struct error *err);
// The words that begin a playback: these, then what the Web API is told to play (spt_web_start_body).
#define SPT_STEER_START "start/"
// How the session's reason begins for words it doesn't know: it runs an older ix.
#define SPT_STEER_UNKNOWN "the session can't be told "
// Told whether it is certain that no session has heard what it is to be told: before each try that it may have been, after
// one that didn't reach it that it hasn't.
struct spt_relay_unheard {
    void (*tell)(void *ctx, bool certain);
    void *ctx;
};
// spt_steer over this relay to ix's own session, whose tries it has. unheard: nullptr, or told as it goes.
STATUS enum status spt_relay_steer(struct spt_relay *r, str what, const struct spt_relay_unheard *unheard,
                                   enum spt_steered *how, struct error *err);
// Has the session trade a new approval, as this PC's browser brought it, and keep what it gets for every PC.
struct spt_approval;
STATUS enum status spt_relay_approve(struct spt_relay *r, const struct spt_approval *approval, struct error *err);
// Has the session resume the radio where it left off.
STATUS enum status spt_relay_resume(struct spt_relay *r, struct error *err);
// Has the session mute or unmute a PC, by its cast id.
STATUS enum status spt_relay_mute(struct spt_relay *r, str pc, bool muted, struct error *err);
// Has the session load the library from Spotify again.
STATUS enum status spt_relay_refresh(struct spt_relay *r, struct error *err);
// A cover's bytes, from Spotify's image servers, appended to out.
STATUS enum status spt_relay_image(struct spt_relay *r, str url, struct buf *out, struct error *err);

// The query's form encoding (form_urlencoded's byte_serialize): letters, digits and *-._ as they
// are, a space as +, any other byte as %XX.
void spt_form_encode(struct buf *out, str s);

#endif

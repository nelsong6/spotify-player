// The relay (relay/mod.rs, relay/pc.rs): a PC's only way to Spotify. The session holds the house's one Spotify
// sign-in; a PC sends it the Web API requests it would have sent Spotify, plus the lyrics, radios and covers that
// need the session's sign-in or reach. A request is a call to the PC the session is on, over the PCs' own
// link (SES-1020's P13), which proves which PC asks: there is no address, port or key of its own. relay_serve.h is
// the holder's side.
#ifndef SPT_RELAY_H
#define SPT_RELAY_H

#include "base.h"
#include "cast.h"
#include "decl.h"

#include <retry.h>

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
    struct spt_cast_session session; // the PCs' link, and where the session runs
    // How long a request keeps trying to reach the session, and how often (30 s and 1 s).
    uint64_t reconnect_ms;
    uint64_t reconnect_interval_ms;
    struct retry_stop *stop; // spt_relay_stop's: ends the calls, the tries and the waits a rate limit asks for
};

// A relay to the session as this ix reaches it (spt_cast_session_ix), or a test's.
void spt_relay_init(struct spt_relay *r, struct spt_cast_session session, struct allocator *a);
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

// Sends method to path (from the relay's root: "/v1/me/", "/spt/resume"), and a JSON body when json isn't
// nullptr. While no PC holds the session or its PC is out of reach (a handover, a PC restarting), the request goes
// again every second for 30 s (ix/retry); one the holder's connection dropped part-way goes again only when it is a
// GET, since the session may have passed it on. Fails only when no answer came; any status is an answer.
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

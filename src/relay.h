// The relay (relay/mod.rs, relay/pc.rs): a PC's only way to Spotify. The session holds the house's
// one Spotify sign-in; a PC sends it the Web API requests it would have sent Spotify, plus the
// lyrics, radios and covers that need the session's sign-in or reach. Every request carries a key
// the session keeps beside the saved session, in a folder only Nelson's NAS account can read, so a
// PC proves itself through his Windows login. Deleting the key revokes it; the session makes a new
// one.
#ifndef SPT_RELAY_H
#define SPT_RELAY_H

#include "base.h"
#include "decl.h"
#include "netclient.h"
#include "platform/thread.h"

// The session's port for the relay.
#define SPT_RELAY_PORT 1707

struct spt_relay {
    struct allocator *a;
    struct netclient_client *http;
    struct buf base;     // "http://<host>:1707"
    struct buf key_path; // relay.key, beside the saved session
    struct platform_mutex lock;
    bool has_key;
    struct buf key;
    // How long a request keeps trying to reach the session, and how often (30 s and 1 s).
    uint64_t reconnect_ms;
    uint64_t reconnect_interval_ms;
};

// The relay's address on the session's host: cast_server's host (its port is Snapcast's) at the
// relay's port.
void spt_relay_base_url(struct buf *out, str cast_server);
// The key's file in the session folder.
void spt_relay_key_path(struct buf *out, str session_folder);

// A relay at base (spt_relay_base_url) with the key in key_path. Its requests may wait 3 minutes
// for an answer: the session holds one while Spotify has asked it to wait.
void spt_relay_init(struct spt_relay *r, str base, str key_path, struct allocator *a);
void spt_relay_drop(struct spt_relay *r);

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
// every second for 30 s; one the session dropped part-way goes again only when it is a GET, since
// the session may have passed it on. Fails only when no answer came; any status is an answer.
STATUS enum status spt_relay_send(struct spt_relay *r, str method, str path, const str *json,
                                  struct spt_relay_answer *out, struct error *err);

// The session's own endpoints. Each fails with the session's reason when it answers 502, or with
// "the relay answered <status>: <body>" for any other failure.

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

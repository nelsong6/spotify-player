// The home cast's server, on the PC the backend gives the session to (SES-1020's P13): what snapserver did beside
// spt-session, done by the session app over the PCs' own link (ix/auth-client's authclient_link.h), so no PC reaches
// a port of the session's and nothing outside reaches the session. The session's player writes its PCM here (both of
// its players: the radio's and the one playing along with a followed device, never both at once); it is cut into
// chunks stamped with this PC's clock as they are played, paced to play in real time, and sent to every PC playing
// the session, which plays each at its stamp plus the buffer (cast_sync.c). The messages keep Snapcast's shapes
// (the census's D8), so a PC's side (cast.c) reads them as it read snapserver's. The players write at full volume; each
// PC is told the session's (SPT_CAST_VOLUME) and applies it, and for one whose ix is older that is done here.
//
// Three kinds of call, each from a PC, proven by the link (its name is who the call is from, not what it says):
// - SPT_CAST_KIND: the PC's hello and its client info, answered with the server settings, the codec header and then
//   the chunks, for as long as the PC wants them and the session runs here;
// - SPT_CAST_TIME_KIND: one time request, answered with Snapcast's Time, for the PC's clock sync;
// - SPT_CAST_INFO_KIND: the PC's client info, as its muting changes.
// The holder plays its own copy the same way: its own cast calls this PC, which the link answers here.
//
// The PCs that play it aloud (connected and not muted) are told to the session app (listeners.rs's list, which
// snapserver's tcp-control said), which pauses when none does. One that dropped off while it played aloud counts for
// 30 s more: its ix restarts, and the music goes on.
#ifndef SPT_CAST_SERVE_H
#define SPT_CAST_SERVE_H

#include "base.h"
#include "librespot.h"

#include <authclient_link.h>

#define SPT_CAST_KIND "spotify-player.cast"
#define SPT_CAST_TIME_KIND "spotify-player.cast-time"
#define SPT_CAST_INFO_KIND "spotify-player.cast-info"

// What a PC the session doesn't run on says to a call of the session's: the caller asks where it is again.
#define SPT_CAST_NOT_HERE "this PC doesn't hold the session"

// snapserver.conf's buffer: a chunk plays this long after it was stamped.
#define SPT_CAST_BUFFER_MS ((int64_t)600)
// How soon music that begins is heard, where the PCs' speakers are open: the time a first chunk has to reach them all.
#define SPT_CAST_SOON_MS ((int64_t)250)
// snapserver's chunk_ms: the PCM sent in chunks of this long.
#define SPT_CAST_CHUNK_MS ((int64_t)20)
#define SPT_CAST_CHUNK_FRAMES ((size_t)(LIBRESPOT_SAMPLE_RATE * SPT_CAST_CHUNK_MS / 1000))
// How much of a song is sent ahead as the session stops while it plays: a release takes less than two seconds from
// there until the next session has the song.
#define SPT_CAST_AHEAD_MS ((int64_t)5000)
// The chunks kept for the PCs to take, all that is sent ahead among them: a PC that falls further behind skips to the
// oldest still kept.
#define SPT_CAST_RING ((size_t)320)
// The PCs it serves at once.
#define SPT_CAST_PCS_MAX ((size_t)16)

// The PCs playing the session aloud now, told as they change (on the thread that changed it, never under the
// server's lock).
typedef void spt_cast_heard_fn(void *ctx, const str *pcs, size_t count);
// Every PC playing the session now, by its name, and whether it is muted (snapserver's client list), told as the
// heard ones are.
struct spt_cast_pc {
    str name;
    bool muted;
};
typedef void spt_cast_pcs_fn(void *ctx, const struct spt_cast_pc *pcs, size_t count);

struct spt_cast_server_config {
    struct allocator *a;
    struct authclient_link *link; // the PCs' link, which the three kinds are answered on
    spt_cast_heard_fn *heard;     // nullptr: nobody
    spt_cast_pcs_fn *pcs;         // nullptr: nobody
    void *ctx;
};

struct spt_cast_server;

// Where a session that stopped while a song played has left the PCs: they play on to there, and the next session goes
// on with the song right after it, so nobody hears a release.
//
// What the PCs are sent has a number for that, told with their settings: one more at each cut. A PC that calls again
// keeps what it hasn't played yet while the number is the one it has counted itself. Else what it has is another
// session's, or was cut off since.
struct spt_cast_rest {
    struct librespot_spotify_uri song;
    uint64_t frame;   // the first of the song's that they weren't sent
    int64_t until_us; // its stamp, on the clock of the PC that sent them (spt_cast_now_us)
    int64_t stream;   // the number
};

// Answers the three kinds on the link from now on; no PC is served until spt_cast_server_live.
STATUS enum status spt_cast_server_start(const struct spt_cast_server_config *config, struct spt_cast_server **out,
                                         struct error *err);
// Whether the session runs here: once it doesn't, every PC's stream ends (a PC asks where it is again), and
// a call is refused saying this PC doesn't hold the session.
void spt_cast_server_live(struct spt_cast_server *s, bool live);
// Whether the session runs here, as last told.
bool spt_cast_server_is_live(struct spt_cast_server *s);
// The session stops, and a song plays: the PCs are sent the next SPT_CAST_AHEAD_MS of it, which takes a sixth of a
// second at most, and nothing more until a session begins. False: none plays, or too little of it could be sent. One
// that is still to go on where the session before left them leaves that as it is.
bool spt_cast_server_ahead(struct spt_cast_server *s, struct spt_cast_rest *rest);
// A session begins here, whose player hasn't written yet: it goes on where rest is, its player writing the song from
// any place before that; or (nullptr) it has nothing to do with what the PCs were sent before.
// ended: that song had played out, so the session loads it and says next at once, which cuts nothing off.
void spt_cast_server_begins(struct spt_cast_server *s, const struct spt_cast_rest *rest, bool ended);
// The session's volume, 0 to LIBRESPOT_MAX_VOLUME, for the PCs to play it at. Silence until it is told.
void spt_cast_server_volume(struct spt_cast_server *s, uint16_t volume);
// The sink both players write to: writes are taken in turn, and one player stopping doesn't end the other's.
struct librespot_sink spt_cast_server_sink(struct spt_cast_server *s);
// Music comes as soon as it is loaded: PCs that have closed their speakers open them meanwhile.
void spt_cast_server_soon(struct spt_cast_server *s);
// Another PC mutes or unmutes pc (the screen's PC list): pc's stream is sent the server settings saying so. False
// when pc isn't playing the session.
bool spt_cast_server_mute(struct spt_cast_server *s, str pc, bool muted);
// Tells the heard ones when one that dropped off didn't come back in time, or none came in that time since the session
// runs here. Each write to the sink looks too; with nothing playing, whoever wants to know it looks first.
void spt_cast_server_look(struct spt_cast_server *s);
// No longer answers the kinds, and lets everything go once every PC's call has ended.
void spt_cast_server_end(struct spt_cast_server *s);

#endif

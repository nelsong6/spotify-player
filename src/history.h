// The radio's play history (history.rs's Recorder), as records on the house's log (gen/history/records.proto,
// spotify-player.play) in place of history.db: a play put as its song starts and ended as it ends, so a song cut
// off by the session's end is kept too, marked cut_off once the next session plays. Only the PC holding the
// session's lease writes them (session_app.c), one play at a time.
#ifndef SPT_HISTORY_H
#define SPT_HISTORY_H

#include "base.h"
#include "house.h"
#include "librespot.h"

#include "history/records.h"

// What the session knows of the playback as a song starts (history.rs's describe): its strings are the caller's,
// read during the call alone.
struct spt_history_describe {
    str context_uri; // empty: none
    bool following;
    const str *heard_by; // the PCs playing it aloud
    size_t heard_count;
    bool has_continue_mode;
    str continue_mode; // "playlist radio", "song radio" or "stop"
    bool has_radio;
    str radio_uri, radio_kind;
    bool has_radio_position;
    int64_t radio_position;
};

struct spt_history {
    struct allocator *a;
    struct house_host *host;
    bool has_release;
    struct buf release;       // the build that played it
    int64_t (*unix_ms)(void); // the wall clock: platform_unix_ms, or a test's
    uint64_t (*now_ms)(void); // the monotonic clock: platform_timer_ms, or a test's
    bool begun;               // the last play read: its id and whether it was cut off
    uint64_t next_id;
    // The item loaded (TrackChanged), copied: its track, and its fields in item_arena.
    bool loaded;
    struct librespot_spotify_uri loaded_track;
    struct alloc_arena item_arena;
    struct {
        str name, album;
        uint32_t duration_ms;
        bool is_explicit, is_track;
        int32_t popularity;
        str *artist_uris, *artist_names, *album_artists;
        size_t artist_count, album_artist_count;
    } item;
    // The play now: its key and record (strings in play_arena) as last put, and its version.
    bool current;
    struct librespot_spotify_uri track;
    struct buf key;
    struct alloc_arena play_arena;
    struct spt_rec_play play;
    uint64_t version;
    uint64_t played_ms;
    bool playing;
    uint64_t playing_since;
};

// host: this PC's member (house_pc_host), the records declared on it (spt_history_declare). release: empty for none.
void spt_history_init(struct spt_history *h, struct allocator *a, struct house_host *host, str release);
void spt_history_drop(struct spt_history *h);
// The record types declared on the house (each start): gen/history's spt_history_records_declare.
STATUS enum status spt_history_declare(struct house_host *host, struct error *err);
// Recorder::handle: a player event, with what the session knows of the playback (read for a song that starts).
// A write that fails is said in the log, and the history goes on.
void spt_history_handle(struct spt_history *h, const struct librespot_player_event *e,
                        const struct spt_history_describe *describe);
// The play now ended "stopped", as the session ends (Stopped, SessionDisconnected).
void spt_history_stop(struct spt_history *h);

#endif

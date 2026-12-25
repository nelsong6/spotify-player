// The playback (state/player.rs): what Spotify plays, read from the JSON of its playback and queue
// (rspotify's CurrentPlaybackContext and CurrentUserQueue, as the session passes them on and as the
// Web API answers), with the metadata the app changed ahead of Spotify's next answer.
#ifndef SPT_PLAYER_H
#define SPT_PLAYER_H

#include "base.h"
#include "decl.h"
#include "model.h"

#define SPT_REPEAT_STATES(X)                                                                                           \
    X(spt_repeat_off, "off")                                                                                           \
    X(spt_repeat_track, "track")                                                                                       \
    X(spt_repeat_context, "context")
DECL_CHOICE(spt_repeat_state, SPT_REPEAT_STATES);

// A track, an episode, or something else (a local file has no id): its name and URI then, as far as
// they're known.
enum spt_playable_kind : uint8_t { spt_playable_track, spt_playable_episode, spt_playable_unknown };

struct spt_playable {
    enum spt_playable_kind kind;
    struct spt_track track;
    struct spt_episode episode;
    struct buf name;
    struct buf uri; // empty when it has no id
    // What the playback window shows besides: a track's number on its album, whether an episode is
    // explicit, and its show's publisher.
    uint32_t track_number;
    bool episode_explicit;
    struct buf publisher;
};

// Reads a PlayableItem (untagged: a FullTrack, a FullEpisode, or anything else).
void spt_playable_from_json(struct yyjson_val *item, struct spt_playable *out, struct allocator *a);
void spt_playable_drop(struct spt_playable *p);

struct spt_playback_device {
    bool has_id;
    struct buf id;
    struct buf name;
    bool has_volume;
    uint32_t volume_percent;
    bool is_active;
};

// What plays, as Spotify last said: the parts the app reads, and the JSON it came as.
struct spt_playback {
    struct buf json; // the CurrentPlaybackContext as read
    struct spt_playback_device device;
    enum spt_repeat_state repeat_state;
    bool shuffle_state;
    bool has_context;
    struct buf context_uri;
    struct buf context_type; // "playlist", "album", "artist", "show", ...
    int64_t timestamp_ms;
    bool has_progress;
    int64_t progress_ms;
    bool is_playing;
    bool has_item;
    struct spt_playable item;
};

// Reads a CurrentPlaybackContext's JSON; false with err when it isn't one.
STATUS enum status spt_playback_read(str json, struct spt_playback *out, struct allocator *a, struct error *err);
void spt_playback_drop(struct spt_playback *p);
// item_image_url: the first image of a track's album or an episode's show, from the playback's JSON;
// false when it has none.
bool spt_playback_cover_url(const struct spt_playback *p, struct buf *url);

// The queue: what plays now and what follows.
struct spt_queue {
    bool has_current;
    struct spt_playable current;
    struct spt_playable *items;
    size_t len;
    struct allocator *a;
};

STATUS enum status spt_queue_read(str json, struct spt_queue *out, struct allocator *a, struct error *err);
void spt_queue_drop(struct spt_queue *q);

// The metadata the app changed and shows until Spotify's playback catches up (PlaybackMetadata).
struct spt_playback_metadata {
    struct buf device_name;
    bool has_device_id;
    struct buf device_id;
    bool has_volume;
    uint32_t volume;
    bool is_playing;
    enum spt_repeat_state repeat_state;
    bool shuffle_state;
    bool has_mute;
    uint32_t mute_state;
};

// The metadata as the playback has it.
void spt_playback_metadata_of(const struct spt_playback *p, struct spt_playback_metadata *out, struct allocator *a);
void spt_playback_metadata_drop(struct spt_playback_metadata *m);

// What he asks for with one key after another (the volume, a seek): each key counts from the last one's value, not from
// what the session has answered, and the one request that waits for its turn takes the newest. So for a while after the last
// request too: until then the session still tells of those before it.
#define SPT_WISH_KEPT_MS ((uint64_t)1000)
struct spt_player_wish {
    bool some;
    bool waiting; // a request not taken up yet will carry value
    int64_t value;
    uint64_t over_ms; // when the last request was over, on the monotonic clock; 0: it isn't yet
};

struct spt_player_state {
    struct allocator *a;
    struct spt_player_wish volume;
    struct spt_player_wish seek; // in ms, in what plays now
    // Whether a playback was ever read (Spotify's answer may be none): before, the window shows
    // it loading.
    bool playback_fetched;
    bool has_playback;
    struct spt_playback playback;
    uint64_t playback_updated_ms; // the monotonic clock when the playback was read
    bool following;               // it is another device's, which the session follows: nothing of it sounds here
    bool has_buffered;
    struct spt_playback_metadata buffered;
    bool has_queue;
    struct spt_queue queue;
    // The tracks context playing, for those Spotify's playback doesn't name (liked or top tracks).
    bool has_tracks_id;
    struct spt_tracks_id tracks_id;
};

void spt_player_state_init(struct spt_player_state *p, struct allocator *a);
void spt_player_state_drop(struct spt_player_state *p);
// Takes the playback (what *playback owns), read at now_ms on the monotonic clock; has false clears
// it.
void spt_player_set_playback(struct spt_player_state *p, bool has, struct spt_playback *playback, uint64_t now_ms);
void spt_player_set_queue(struct spt_player_state *p, bool has, struct spt_queue *queue);

// Whether something plays now, as the playback bar shows it (the buffered metadata first).
bool spt_player_is_playing(const struct spt_player_state *p);
// Where in the item it is now: the progress Spotify gave and, while playing, the time since.
bool spt_player_progress_ms(const struct spt_player_state *p, uint64_t now_ms, int64_t *ms);
// The wish's value, taken up by the request that carries it; asked, the request's own, when none waits.
int64_t spt_player_wish_take(struct spt_player_wish *w, int64_t asked);
// That request is over, unless one came meanwhile.
void spt_player_wish_over(struct spt_player_wish *w, uint64_t now_ms);
// Whether the next key counts from the wish's value; else from what plays.
bool spt_player_wish_holds(const struct spt_player_wish *w, uint64_t now_ms);
// A seek went through: it is at position now.
void spt_player_sought(struct spt_player_state *p, int64_t position_ms, uint64_t now_ms);
// What plays now, or nullptr.
const struct spt_playable *spt_player_currently_playing(const struct spt_player_state *p);
// The metadata shown: the buffered one, else the playback's. False without a playback.
bool spt_player_metadata(const struct spt_player_state *p, struct spt_playback_metadata *out, struct allocator *a);
// The context playing: the playback's (a playlist, album, artist or show), else the tracks
// context the app started. False when there is none.
bool spt_player_playing_context(const struct spt_player_state *p, struct spt_context_id *out, struct allocator *a);

#endif

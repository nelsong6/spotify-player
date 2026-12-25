// What a PC asks the session for that the Web API hasn't: a track's lyrics, a radio's tracks, an artist's page, a list's songs
// and a cover, on the session's own sign-in and reach (relay/session.rs's lyrics, radio and image, over client/mod.rs's).
#ifndef SPT_RELAY_SPOTIFY_H
#define SPT_RELAY_SPOTIFY_H

#include "base.h"
#include "librespot.h"

// A track's lyrics, by its base62 id, as JSON appended to out: [[milliseconds, line], ...] in order, or null when it
// has none. spt_relay_lyrics_json writes them from what Spotify sent.
STATUS enum status spt_relay_spotify_lyrics(struct librespot_http *h, str track_id, struct buf *out, struct error *err);
STATUS enum status spt_relay_lyrics_json(const struct librespot_lyrics *lyrics, struct buf *out, struct error *err);

// The ids of a radio's tracks from its seed's URI, as a JSON array appended to out (radio_track_ids): the seed's
// autoplay station, then its tracks. spt_relay_station_json reads them out of the station.
STATUS enum status spt_relay_spotify_radio(struct librespot_session *s, str seed_uri, struct buf *out,
                                           struct error *err);
STATUS enum status spt_relay_station_json(str station, struct buf *out, struct allocator *a, struct error *err);

// An artist's page by their base62 id, as librespot_artist_web_json gives it: whole, and none of the requests Spotify counts.
STATUS enum status spt_relay_spotify_artist(struct librespot_session *s, struct librespot_http *h, str artist_id,
                                            struct buf *out, struct error *err);

// The songs of a list by its base62 id, as librespot_list_ids_json gives them: of any list the account may play.
STATUS enum status spt_relay_spotify_list(struct librespot_http *h, str playlist_id, struct buf *out,
                                          struct error *err);

// The cover a query asks for ("url=<the cover's, form-encoded>"), its bytes appended to out: from Spotify's image
// servers only.
STATUS enum status spt_relay_spotify_image(struct librespot_http *h, str query, struct buf *out, struct error *err);
// The query's url into out, decoded; false when there is none or it isn't one of Spotify's images.
bool spt_relay_image_url(str query, struct buf *out);

#endif

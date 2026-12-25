// The session's lyrics, radios and covers for the PCs. See relay_spotify.h.
#include "relay_spotify.h"

#include "base/codec.h"
#include "decl.h"
#include "model.h"
#include "utils.h"

// How long each of a radio's two answers may take.
#define RADIO_MS ((uint64_t)30 * 1000)

// --- Lyrics

struct lyrics_at {
    int64_t ms;
    size_t line;
};

STATUS enum status spt_relay_lyrics_json(const struct librespot_lyrics *lyrics, struct buf *out, struct error *err) {
    struct allocator *a = out->a;
    const size_t count = lyrics->lyrics.lines.len;
    struct lyrics_at *at = count > 0 ? ALLOC_ZEROED(a, struct lyrics_at, count) : nullptr;
    enum status result = status_ok;
    for (size_t i = 0; i < count && result == status_ok; i++) {
        const str start = buf_str(&lyrics->lyrics.lines.items[i].start_time_ms);
        struct lyrics_at now = {.line = i};
        if (!decimal_parse_i64(start, &now.ms)) {
            error_set(err, "a line of the lyrics starts at \"%.*s\"", (int)start.len, start.ptr);
            result = status_failed;
            break;
        }
        // by their time, lines at the same one in the order they came
        size_t to = i;
        for (; to > 0 && at[to - 1].ms > now.ms; to--) at[to] = at[to - 1];
        at[to] = now;
    }
    if (result == status_ok) {
        struct decl_json_writer w;
        decl_json_writer_init(&w, out, decl_json_compact);
        decl_json_array_begin(&w);
        for (size_t i = 0; i < count; i++) {
            struct buf words;
            buf_init(&words, a);
            spt_bidi(&words, buf_str(&lyrics->lyrics.lines.items[at[i].line].words));
            decl_json_array_begin(&w);
            decl_json_i64(&w, at[i].ms);
            decl_json_string(&w, buf_str(&words));
            decl_json_array_end(&w);
            buf_drop(&words);
        }
        decl_json_array_end(&w);
    }
    if (at != nullptr) ALLOC_DROP(a, at, count);
    return result;
}

STATUS enum status spt_relay_spotify_lyrics(struct librespot_http *h, str track_id, struct buf *out,
                                            struct error *err) {
    uint8_t id[LIBRESPOT_SPOTIFY_ID_BYTES];
    if (librespot_spotify_id_from_base62(track_id, id, err) != status_ok) return status_failed;
    struct librespot_lyrics lyrics = {0};
    if (librespot_lyrics_get(h, id, &lyrics, err) != status_ok) {
        decl_drop(&librespot_lyrics_decl, &lyrics);
        // Spotify has none for the song
        if (str_find(error_text(err), STR("code: 404")) >= error_text(err).len) return status_failed;
        buf_put(out, STR("null"));
        return status_ok;
    }
    enum status result = spt_relay_lyrics_json(&lyrics, out, err);
    decl_drop(&librespot_lyrics_decl, &lyrics);
    return result;
}

// --- Radios

static bool radio_is_id(str id) {
    for (size_t i = 0; i < id.len; i++) {
        const char c = id.ptr[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
    }
    return id.len > 0;
}

STATUS enum status spt_relay_station_json(str station, struct buf *out, struct allocator *a, struct error *err) {
    struct decl_json_doc doc;
    if (decl_json_parse(station, &doc, a, err) != status_ok) return status_failed;
    const struct decl_json tracks = decl_json_get(decl_json_root(&doc), STR("tracks"));
    if (decl_json_kind_of(tracks) != decl_json_kind_array) {
        error_set(err, "the radio's station has no tracks");
        decl_json_doc_drop(&doc);
        return status_failed;
    }
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_array_begin(&w);
    struct decl_json_items it = decl_json_items(tracks);
    str key, id;
    struct decl_json track;
    while (decl_json_next(&it, &key, &track)) {
        if (decl_json_str_of(decl_json_get(track, STR("original_gid")), &id) && radio_is_id(id)) {
            decl_json_string(&w, id);
        }
    }
    decl_json_array_end(&w);
    decl_json_doc_drop(&doc);
    return status_ok;
}

// A GET over Mercury, its first part appended to out; what names it in a failure.
STATUS static enum status radio_get(struct librespot_session *s, str uri, const char *what, struct buf *out,
                                    struct error *err) {
    struct librespot_mercury_response response;
    librespot_mercury_response_init(&response, out->a);
    struct error why = {0};
    enum status result = librespot_mercury_get(s, uri, RADIO_MS, nullptr, &response, &why);
    if (result != status_ok) {
        error_set(err, "Failed to get %s: %s", what, why.text);
    } else if (response.status_code != 200 || response.part_count == 0) {
        error_set(err, "Failed to get %s: got non-OK status code: %d", what, (int)response.status_code);
        result = status_failed;
    } else {
        buf_put(out, librespot_mercury_part(&response, 0));
    }
    librespot_mercury_response_drop(&response);
    return result;
}

STATUS enum status spt_relay_spotify_radio(struct librespot_session *s, str seed_uri, struct buf *out,
                                           struct error *err) {
    struct buf uri, autoplay, station;
    buf_init(&uri, out->a);
    buf_init(&autoplay, out->a);
    buf_init(&station, out->a);
    buf_format(&uri, "hm://autoplay-enabled/query?uri=%.*s", (int)seed_uri.len, seed_uri.ptr);
    enum status result = radio_get(s, buf_str(&uri), "autoplay URI", &autoplay, err);
    if (result == status_ok) {
        buf_clear(&uri);
        buf_format(&uri, "hm://radio-apollo/v3/stations/%.*s", (int)autoplay.len, autoplay.ptr);
        result = radio_get(s, buf_str(&uri), "radio data", &station, err);
    }
    if (result == status_ok) result = spt_relay_station_json(buf_str(&station), out, out->a, err);
    buf_drop(&station);
    buf_drop(&autoplay);
    buf_drop(&uri);
    return result;
}

// --- An artist's page

#define ARTIST_ALBUMS_MOST ((size_t)200)

STATUS enum status spt_relay_spotify_artist(struct librespot_session *s, struct librespot_http *h, str artist_id,
                                            struct buf *out, struct error *err) {
    struct librespot_spotify_uri uri = {.kind = librespot_uri_artist};
    if (librespot_spotify_id_from_base62(artist_id, uri.id, err) != status_ok) return status_failed;
    struct librespot_user_data user;
    librespot_user_data_init(&user, out->a);
    librespot_user_data_of(s, &user);
    const enum status result = librespot_artist_web_json(h, &user, &uri, ARTIST_ALBUMS_MOST, out, err);
    librespot_user_data_drop(&user);
    return result;
}

// --- A list's songs

STATUS enum status spt_relay_spotify_list(struct librespot_http *h, str playlist_id, struct buf *out,
                                          struct error *err) {
    struct buf uri;
    buf_init(&uri, out->a);
    spt_id_uri(&uri, spt_id_playlist, playlist_id);
    const enum status result = librespot_list_ids_json(h, buf_str(&uri), out, err);
    buf_drop(&uri);
    return result;
}

// --- Covers

// A form-encoded value decoded: + a space, %XX its byte.
static bool image_decode(str value, struct buf *out) {
    for (size_t i = 0; i < value.len; i++) {
        if (value.ptr[i] == '+') {
            buf_put_byte(out, ' ');
        } else if (value.ptr[i] != '%') {
            buf_put_byte(out, value.ptr[i]);
        } else {
            if (i + 2 >= value.len || !hex_decode(out, str_slice(value, i + 1, 2))) return false;
            i += 2;
        }
    }
    return true;
}

static bool image_ends_with(str s, str end) {
    return s.len >= end.len && str_eq(str_slice(s, s.len - end.len, end.len), end);
}

bool spt_relay_image_url(str query, struct buf *out) {
    const str name = STR("url=");
    while (query.len > 0 && !str_starts_with(query, name)) {
        const size_t next = str_find(query, STR("&"));
        query = next < query.len ? str_slice(query, next + 1, query.len - next - 1) : (str){0};
    }
    if (query.len == 0) return false;
    query = str_slice(query, name.len, query.len - name.len);
    query = str_slice(query, 0, str_find(query, STR("&")));
    const size_t had = out->len;
    const str https = STR("https://");
    if (image_decode(query, out)) {
        const str url = str_slice(buf_str(out), had, out->len - had);
        if (str_starts_with(url, https)) {
            str host = str_slice(url, https.len, url.len - https.len);
            size_t end = 0;
            while (end < host.len && host.ptr[end] != '/' && host.ptr[end] != '?' && host.ptr[end] != '#') end++;
            host = str_slice(host, 0, end);
            if (image_ends_with(host, STR(".scdn.co")) || image_ends_with(host, STR(".spotifycdn.com"))) return true;
        }
    }
    out->len = had;
    return false;
}

STATUS enum status spt_relay_spotify_image(struct librespot_http *h, str query, struct buf *out, struct error *err) {
    struct buf url;
    buf_init(&url, out->a);
    enum status result = status_failed;
    if (spt_relay_image_url(query, &url)) {
        result = librespot_cover_image(h, buf_str(&url), out, err);
    } else {
        error_set(err, "not a Spotify image: %.*s", (int)query.len, query.ptr);
    }
    buf_drop(&url);
    return result;
}

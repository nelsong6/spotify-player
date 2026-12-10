// The relay and the Web API calls, against a recorded relay on a loopback port: each request the
// client sends is written down and answered from a table of synthetic answers. Nothing calls Spotify.
#include "../src/relay.h"
#include "../src/web_api.h"

#include "check.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/ipc.h"
#include "platform/thread.h"

#include <stdio.h>
#include <string.h>

// --- The recorded relay ----------------------------------------------------------------------------

struct route {
    const char *request; // "GET /v1/me/"
    int status;          // 0 for none: the answer is 404
    const char *body;
};

#define MAX_ROUTES 32

struct fake {
    struct platform_tcp_listener listener;
    uint16_t port;
    struct platform_thread *thread;
    struct platform_mutex lock;
    struct route routes[MAX_ROUTES];
    size_t route_count;
    const char *key; // the key the relay takes; another is answered 401
    // What came, a line a request: "METHOD target [key] <content-length> body\n".
    struct buf log;
};

static struct fake fake;

static const char *reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    default: return "Unknown";
    }
}

static bool same_word(str a, const char *b) {
    size_t n = strlen(b);
    if (a.len != n) return false;
    for (size_t i = 0; i < n; i++) {
        char x = a.ptr[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

// A header's value in the request's head.
static str header_of(str head, const char *name) {
    size_t at = str_find(head, STR("\r\n"));
    while (at < head.len) {
        str rest = str_slice(head, at + 2, head.len - at - 2);
        size_t end = str_find(rest, STR("\r\n"));
        str line = str_slice(rest, 0, end);
        size_t colon = str_find(line, STR(":"));
        if (colon < line.len && same_word(str_slice(line, 0, colon), name)) {
            str value = str_slice(line, colon + 1, line.len - colon - 1);
            while (value.len > 0 && value.ptr[0] == ' ') value = str_slice(value, 1, value.len - 1);
            return value;
        }
        at = at + 2 + end;
    }
    return (str){0};
}

// One request on a connection, answered.
static void fake_serve(struct platform_stream s) {
    struct buf in;
    buf_init(&in, alloc_heap());
    char chunk[4096];
    size_t head_end = 0;
    enum platform_stream_failure why;
    struct error err;
    for (;;) {
        head_end = str_find(buf_str(&in), STR("\r\n\r\n"));
        if (head_end < in.len) break;
        size_t got = 0;
        if (platform_stream_read_within(s, chunk, sizeof chunk, 5000, &got, &why, &err) != status_ok || got == 0) {
            buf_drop(&in);
            return;
        }
        buf_put(&in, (str){chunk, got});
    }
    str head = str_slice(buf_str(&in), 0, head_end);
    str length_text = header_of(head, "content-length");
    size_t length = 0;
    for (size_t i = 0; i < length_text.len; i++) length = length * 10 + (size_t)(length_text.ptr[i] - '0');
    while (in.len < head_end + 4 + length) {
        size_t got = 0;
        if (platform_stream_read_within(s, chunk, sizeof chunk, 5000, &got, &why, &err) != status_ok || got == 0) {
            buf_drop(&in);
            return;
        }
        buf_put(&in, (str){chunk, got});
    }
    head = str_slice(buf_str(&in), 0, head_end);
    str body = str_slice(buf_str(&in), head_end + 4, length);
    str request_line = str_slice(head, 0, str_find(head, STR("\r\n")));
    // "GET /v1/me/ HTTP/1.1" without its version
    size_t last_space = request_line.len;
    while (last_space > 0 && request_line.ptr[last_space - 1] != ' ') last_space--;
    str request = str_slice(request_line, 0, last_space > 0 ? last_space - 1 : 0);
    str key = header_of(head, "x-spt-key");

    platform_mutex_lock(&fake.lock);
    buf_format(&fake.log, "%.*s [%.*s] %.*s %.*s\n", (int)request.len, request.ptr, (int)key.len, key.ptr,
               (int)(length_text.len > 0 ? length_text.len : 1), length_text.len > 0 ? length_text.ptr : "-",
               (int)body.len, body.ptr);
    int status = 404;
    const char *answer = "";
    if (fake.key != nullptr && !str_eq(key, str_from(fake.key))) {
        status = 401;
        answer = "a key the relay doesn't know";
    } else {
        for (size_t i = 0; i < fake.route_count; i++) {
            if (!str_eq(request, str_from(fake.routes[i].request))) continue;
            status = fake.routes[i].status;
            answer = fake.routes[i].body;
            break;
        }
    }
    platform_mutex_unlock(&fake.lock);

    struct buf out;
    buf_init(&out, alloc_heap());
    buf_format(&out, "HTTP/1.1 %d %s\r\nContent-Length: %zu\r\nConnection: close\r\n", status, reason(status),
               strlen(answer));
    if (status == 429) buf_put(&out, STR("Retry-After: 7\r\n"));
    buf_put(&out, STR("\r\n"));
    buf_put(&out, str_from(answer));
    size_t sent = 0;
    (void)platform_stream_write_within(s, buf_str(&out), 5000, &sent, &why, &err);
    buf_drop(&out);
    buf_drop(&in);
}

static void fake_run(void *arg) {
    (void)arg;
    for (;;) {
        struct platform_stream s;
        struct error err;
        if (platform_tcp_accept(&fake.listener, &s, &err) != status_ok) return;
        fake_serve(s);
        platform_stream_close(&s);
    }
}

static void fake_start(void) {
    fake = (struct fake){0};
    platform_mutex_init(&fake.lock);
    buf_init(&fake.log, alloc_heap());
    bool in_use = false;
    struct error err;
    CHECK(platform_tcp_listen(0, &fake.listener, &fake.port, &in_use, &err) == status_ok);
    CHECK(platform_thread_start(fake_run, nullptr, 0, "fake relay", &fake.thread, &err) == status_ok);
}

static void fake_stop(void) {
    platform_tcp_listener_stop(&fake.listener);
    platform_thread_join(fake.thread);
    platform_tcp_listener_close(&fake.listener);
    buf_drop(&fake.log);
}

// The answers, from now on.
static void fake_routes(const struct route *routes, size_t count) {
    platform_mutex_lock(&fake.lock);
    for (size_t i = 0; i < count; i++) fake.routes[i] = routes[i];
    fake.route_count = count;
    buf_clear(&fake.log);
    platform_mutex_unlock(&fake.lock);
}

// What came since the last fake_routes or fake_log, as one text.
static bool fake_log_is(const char *expected) {
    platform_mutex_lock(&fake.lock);
    bool same = str_eq(buf_str(&fake.log), str_from(expected));
    if (!same) (void)fprintf(stderr, "requests:\n%.*s---- expected:\n%s----\n", (int)fake.log.len, fake.log.ptr,
                             expected);
    buf_clear(&fake.log);
    platform_mutex_unlock(&fake.lock);
    return same;
}

#define ROUTES(...)                                                                                                    \
    do {                                                                                                               \
        static const struct route routes_[] = {__VA_ARGS__};                                                           \
        fake_routes(routes_, sizeof routes_ / sizeof routes_[0]);                                                      \
    } while (0)

// --- The client ------------------------------------------------------------------------------------

static struct buf folder;
static struct buf key_path;
static struct spt_relay relay;
static struct spt_web web;

static void write_key(const char *key) {
    struct error err;
    CHECK(platform_file_write(buf_str(&key_path), str_from(key), &err) == status_ok);
}

static void client_start(void) {
    buf_init(&folder, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-web-api-%llx", (unsigned long long)r);
    platform_path_join(&folder, buf_str(&temp), (str){leaf, (size_t)len});
    buf_drop(&temp);
    CHECK(platform_dir_create_all(buf_str(&folder), &err) == status_ok);
    buf_init(&key_path, alloc_heap());
    spt_relay_key_path(&key_path, buf_str(&folder));
    write_key("  key-one\r\n");
    fake.key = "key-one";

    struct buf base;
    buf_init(&base, alloc_heap());
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)fake.port);
    spt_relay_init(&relay, buf_str(&base), buf_str(&key_path), alloc_heap());
    buf_drop(&base);
    web = (struct spt_web){.relay = &relay, .a = alloc_heap()};
}

static void client_stop(void) {
    spt_relay_drop(&relay);
    struct error err;
    CHECK(platform_file_remove(buf_str(&key_path), &err) == status_ok);
    CHECK(platform_dir_remove(buf_str(&folder), &err) == status_ok);
    buf_drop(&key_path);
    buf_drop(&folder);
}

// --- Synthetic answers -----------------------------------------------------------------------------

#define ARTIST_A "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}"
#define ARTIST_B "{\"id\":\"1OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Other\"}"
#define TRACK_JSON(id, name, artist)                                                                                   \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"type\":\"track\",\"artists\":[" artist "],\"duration_ms\":1000,"       \
    "\"explicit\":false}"
#define T1 "1iV5W9uYEdYUVa79Axb7Rh"
#define T2 "2iV5W9uYEdYUVa79Axb7Rh"
#define T3 "3iV5W9uYEdYUVa79Axb7Rh"
#define T4 "4iV5W9uYEdYUVa79Axb7Rh"

static bool error_is(const struct error *err, const char *expected) {
    bool same = strcmp(err->text, expected) == 0;
    if (!same) (void)fprintf(stderr, "error: %s\nexpected: %s\n", err->text, expected);
    return same;
}

// --- Tests -----------------------------------------------------------------------------------------

static void addresses(void) {
    struct buf b;
    buf_init(&b, alloc_heap());
    spt_relay_base_url(&b, STR("nas.lan:1704"));
    CHECK(str_eq(buf_str(&b), STR("http://nas.lan:1707")));
    buf_clear(&b);
    spt_relay_base_url(&b, STR("nas.lan"));
    CHECK(str_eq(buf_str(&b), STR("http://nas.lan:1707")));
    buf_clear(&b);
    spt_form_encode(&b, STR("spotify:track:x a/b*-._~\xC3\xA9"));
    CHECK(str_eq(buf_str(&b), STR("spotify%3Atrack%3Ax+a%2Fb*-._%7E%C3%A9")));
    buf_drop(&b);
}

static void current_user(void) {
    ROUTES({"GET /v1/me/", 200, "{\"id\":\"someone\",\"display_name\":\"Some One\",\"type\":\"user\"}"});
    struct spt_user user;
    struct error err;
    CHECK(spt_web_current_user(&web, &user, &err) == status_ok);
    CHECK(str_eq(buf_str(&user.id.id), STR("someone")));
    CHECK(user.display_name.some && str_eq(buf_str(&user.display_name.value), STR("Some One")));
    decl_drop(&spt_user_decl, &user);
    CHECK(fake_log_is("GET /v1/me/ [key-one] - \n"));
}

static void errors(void) {
    ROUTES({"GET /v1/me/", 404, "{\"error\":{\"status\":404}}"}, {"GET /spt/lyrics/" T1, 502, "lyrics: no session"},
           {"POST /spt/resume", 500, "boom"}, {"GET /v1/me/player/devices", 429, ""});
    struct spt_user user;
    struct error err;
    CHECK(spt_web_current_user(&web, &user, &err) == status_failed);
    CHECK(error_is(&err, "http error: status code 404 Not Found"));
    struct spt_lyrics lyrics;
    CHECK(spt_relay_lyrics(&relay, STR(T1), &lyrics, &err) == status_failed);
    CHECK(error_is(&err, "lyrics: no session"));
    CHECK(spt_relay_resume(&relay, &err) == status_failed);
    CHECK(error_is(&err, "the relay answered 500 Internal Server Error: boom"));
    // Spotify's wait, passed on
    struct spt_relay_answer answer;
    CHECK(spt_relay_send(&relay, STR("GET"), STR("/v1/me/player/devices"), nullptr, &answer, &err) == status_ok);
    CHECK(answer.status == 429 && answer.has_retry_after && answer.retry_after_s == 7);
    spt_relay_answer_drop(&answer);
    // a POST without a body says so
    CHECK(fake_log_is("GET /v1/me/ [key-one] - \n"
                      "GET /spt/lyrics/" T1 " [key-one] - \n"
                      "POST /spt/resume [key-one] 0 \n"
                      "GET /v1/me/player/devices [key-one] - \n"));
}

static void key_read_again(void) {
    ROUTES({"POST /spt/refresh", 204, ""});
    // the session made a new key: refused once, read again, sent again
    write_key("key-two\n");
    fake.key = "key-two";
    struct error err;
    CHECK(spt_relay_refresh(&relay, &err) == status_ok);
    CHECK(fake_log_is("POST /spt/refresh [key-one] 0 \nPOST /spt/refresh [key-two] 0 \n"));
    // a key that is still refused is the answer
    fake.key = "key-three";
    CHECK(spt_relay_refresh(&relay, &err) == status_failed);
    CHECK(error_is(&err, "the relay answered 401 Unauthorized: a key the relay doesn't know"));
    CHECK(fake_log_is("POST /spt/refresh [key-two] 0 \n"));
    fake.key = "key-two";
}

static void session_endpoints(void) {
    ROUTES({"GET /spt/lyrics/" T1, 200, "[[0,\"first\"],[1500,\"second \\u00e9\"]]"},
           {"GET /spt/lyrics/" T2, 200, "null"},
           {"GET /spt/image?url=https%3A%2F%2Fi.scdn.co%2Fimage%2Fab", 200, "\x89PNG"},
           {"POST /spt/mute", 204, ""});
    struct error err;
    struct spt_lyrics lyrics;
    CHECK(spt_relay_lyrics(&relay, STR(T1), &lyrics, &err) == status_ok);
    CHECK(!lyrics.none && lyrics.lines.len == 2);
    if (lyrics.lines.len == 2) {
        CHECK(lyrics.lines.items[1].start_ms == 1500);
        CHECK(str_eq(buf_str(&lyrics.lines.items[1].words), STR("second \xC3\xA9")));
    }
    decl_drop(&spt_lyrics_decl, &lyrics);
    CHECK(spt_relay_lyrics(&relay, STR(T2), &lyrics, &err) == status_ok);
    CHECK(lyrics.none && lyrics.lines.len == 0);
    decl_drop(&spt_lyrics_decl, &lyrics);
    struct buf image;
    buf_init(&image, alloc_heap());
    CHECK(spt_relay_image(&relay, STR("https://i.scdn.co/image/ab"), &image, &err) == status_ok);
    CHECK(str_eq(buf_str(&image), STR("\x89PNG")));
    buf_drop(&image);
    CHECK(spt_relay_mute(&relay, STR("office"), true, &err) == status_ok);
    CHECK(fake_log_is("GET /spt/lyrics/" T1 " [key-two] - \n"
                      "GET /spt/lyrics/" T2 " [key-two] - \n"
                      "GET /spt/image?url=https%3A%2F%2Fi.scdn.co%2Fimage%2Fab [key-two] - \n"
                      "POST /spt/mute [key-two] 28 {\"pc\":\"office\",\"muted\":true}\n"));
}

// 50 synthetic saved tracks, as a page's items.
static void saved_page(struct buf *out, size_t first, size_t count) {
    buf_put(out, STR("{\"items\":["));
    for (size_t i = 0; i < count; i++) {
        if (i > 0) buf_put_byte(out, ',');
        buf_format(out,
                   "{\"added_at\":\"2024-01-02T03:04:05Z\",\"track\":{\"id\":\"t%021zu\",\"name\":\"Song %zu\","
                   "\"type\":\"track\",\"artists\":[" ARTIST_A "],\"duration_ms\":1000}}",
                   first + i, first + i);
    }
    buf_format(out, "],\"total\":%zu,\"limit\":50,\"offset\":%zu}", (size_t)53, first);
}

static void paging(void) {
    struct buf one, two;
    buf_init(&one, alloc_heap());
    buf_init(&two, alloc_heap());
    saved_page(&one, 0, 50);
    saved_page(&two, 50, 3);
    struct route routes[] = {
        {"GET /v1/me/tracks?market=from_token&limit=50&offset=0", 200, ""},
        {"GET /v1/me/tracks?market=from_token&limit=50&offset=50", 200, ""},
        {"GET /v1/me/tracks?market=from_token&limit=50&offset=100", 200, "{\"items\":[],\"total\":53}"},
    };
    buf_put_byte(&one, 0);
    buf_put_byte(&two, 0);
    routes[0].body = one.ptr;
    routes[1].body = two.ptr;
    fake_routes(routes, 3);
    struct spt_track_list tracks;
    struct error err;
    CHECK(spt_web_saved_tracks(&web, &tracks, &err) == status_ok);
    CHECK(tracks.items.len == 53);
    if (tracks.items.len == 53) CHECK(str_eq(buf_str(&tracks.items.items[52].name), STR("Song 52")));
    decl_drop(&spt_track_list_decl, &tracks);
    // the second batch asks for two pages, as the Rust's did at once
    CHECK(fake_log_is("GET /v1/me/tracks?market=from_token&limit=50&offset=0 [key-two] - \n"
                      "GET /v1/me/tracks?market=from_token&limit=50&offset=50 [key-two] - \n"
                      "GET /v1/me/tracks?market=from_token&limit=50&offset=100 [key-two] - \n"));
    buf_drop(&one);
    buf_drop(&two);
}

static void library_calls(void) {
    ROUTES({"GET /v1/me/following?type=artist", 200,
            "{\"artists\":{\"items\":[" ARTIST_A "],\"next\":\"https://api.spotify.com/v1/me/following?type=artist"
            "&after=0OdUWJ0sBjDrqHygGUXeCF\"}}"},
           {"GET /v1/me/following?type=artist&after=0OdUWJ0sBjDrqHygGUXeCF", 200,
            "{\"artists\":{\"items\":[" ARTIST_B "],\"next\":null}}"},
           {"GET /v1/me/player/recently-played?limit=50", 200,
            "{\"items\":[{\"track\":" TRACK_JSON(T1, "One", ARTIST_A) "},{\"track\":" TRACK_JSON(
                T2, "One", ARTIST_B) "},{\"track\":" TRACK_JSON(T3, "Three", ARTIST_A) "}]}"},
           {"GET /v1/me/player/devices", 200,
            "{\"devices\":[{\"id\":null,\"name\":\"spotify-player\"},{\"id\":\"d1\",\"name\":\"Phone\"},"
            "{\"id\":\"d2\",\"name\":\"spotify-player\"}]}"},
           {"GET /v1/me/library/contains?uris=spotify%3Atrack%3A" T1, 200, "[true]"},
           {"PUT /v1/me/library?uris=spotify%3Aalbum%3A" T1, 200, ""},
           {"DELETE /v1/me/library?uris=spotify%3Aalbum%3A" T1, 200, ""},
           {"GET /v1/browse/categories?locale=EN&limit=50", 200,
            "{\"categories\":{\"items\":[{\"id\":\"pop\",\"name\":\"Pop\",\"icons\":[]}]}}"});
    struct error err;
    struct spt_artist_list artists;
    CHECK(spt_web_followed_artists(&web, &artists, &err) == status_ok);
    CHECK(artists.items.len == 2);
    decl_drop(&spt_artist_list_decl, &artists);
    struct spt_track_list recent;
    CHECK(spt_web_recently_played(&web, &recent, &err) == status_ok);
    CHECK(recent.items.len == 2);
    decl_drop(&spt_track_list_decl, &recent);
    struct buf device;
    buf_init(&device, alloc_heap());
    bool found = false;
    CHECK(spt_web_find_device(&web, STR("spotify-player"), &device, &found, &err) == status_ok);
    CHECK(found && str_eq(buf_str(&device), STR("d2")));
    buf_drop(&device);
    bool contains = false;
    CHECK(spt_web_library_contains(&web, STR("spotify:track:" T1), &contains, &err) == status_ok);
    CHECK(contains);
    CHECK(spt_web_library_add(&web, STR("spotify:album:" T1), &err) == status_ok);
    CHECK(spt_web_library_remove(&web, STR("spotify:album:" T1), &err) == status_ok);
    struct spt_categories categories;
    CHECK(spt_web_browse_categories(&web, &categories, &err) == status_ok);
    CHECK(categories.items.len == 1);
    decl_drop(&spt_categories_decl, &categories);
    CHECK(fake_log_is("GET /v1/me/following?type=artist [key-two] - \n"
                      "GET /v1/me/following?type=artist&after=0OdUWJ0sBjDrqHygGUXeCF [key-two] - \n"
                      "GET /v1/me/player/recently-played?limit=50 [key-two] - \n"
                      "GET /v1/me/player/devices [key-two] - \n"
                      "GET /v1/me/library/contains?uris=spotify%3Atrack%3A" T1 " [key-two] - \n"
                      "PUT /v1/me/library?uris=spotify%3Aalbum%3A" T1 " [key-two] 2 {}\n"
                      "DELETE /v1/me/library?uris=spotify%3Aalbum%3A" T1 " [key-two] 2 {}\n"
                      "GET /v1/browse/categories?locale=EN&limit=50 [key-two] - \n"));
}

static void player(void) {
    ROUTES({"PUT /v1/me/player/play?device_id=d2", 204, ""}, {"PUT /v1/me/player/play", 204, ""},
           {"PUT /v1/me/player/pause", 204, ""}, {"POST /v1/me/player/next", 204, ""},
           {"PUT /v1/me/player/seek?position_ms=61000&device_id=d2", 204, ""},
           {"PUT /v1/me/player/repeat?state=context", 204, ""}, {"PUT /v1/me/player/shuffle?state=true", 204, ""},
           {"PUT /v1/me/player/volume?volume_percent=40", 204, ""},
           {"POST /v1/me/player/queue?uri=spotify:track:" T1, 204, ""});
    struct error err;
    struct spt_playback_start start = {0};
    CHECK(decl_json_read(&spt_playback_start_decl,
                         STR("{\"is_uris\":false,\"context\":{\"Album\":\"" T4 "\"},\"uris\":[],\"offset\":"
                             "\"spotify:track:" T1 "\"}"),
                         &start, alloc_heap(), &err) == status_ok);
    str device = STR("d2");
    CHECK(spt_web_start_playback(&web, &start, &device, &err) == status_ok);
    decl_drop(&spt_playback_start_decl, &start);
    CHECK(decl_json_read(&spt_playback_start_decl,
                         STR("{\"is_uris\":false,\"context\":{\"Tracks\":{\"uri\":\"radio:x\",\"kind\":\"Radio\"}},"
                             "\"uris\":[],\"offset\":null}"),
                         &start, alloc_heap(), &err) == status_ok);
    CHECK(spt_web_start_playback(&web, &start, nullptr, &err) == status_failed);
    CHECK(error_is(&err, "`StartPlayback` request for `tracks` context is not supported"));
    decl_drop(&spt_playback_start_decl, &start);
    CHECK(spt_web_resume(&web, nullptr, &err) == status_ok);
    CHECK(spt_web_pause(&web, nullptr, &err) == status_ok);
    CHECK(spt_web_next(&web, nullptr, &err) == status_ok);
    CHECK(spt_web_seek(&web, 61000, &device, &err) == status_ok);
    CHECK(spt_web_repeat(&web, spt_repeat_context, nullptr, &err) == status_ok);
    CHECK(spt_web_shuffle(&web, true, nullptr, &err) == status_ok);
    CHECK(spt_web_volume(&web, 40, nullptr, &err) == status_ok);
    CHECK(spt_web_add_to_queue(&web, STR("spotify:track:" T1), nullptr, &err) == status_ok);
    CHECK(fake_log_is("PUT /v1/me/player/play?device_id=d2 [key-two] 110 {\"context_uri\":\"spotify:album:" T4
                      "\",\"offset\":{\"uri\":\"spotify:track:" T1 "\"}}\n"
                      "PUT /v1/me/player/play [key-two] 2 {}\n"
                      "PUT /v1/me/player/pause [key-two] 2 {}\n"
                      "POST /v1/me/player/next [key-two] 2 {}\n"
                      "PUT /v1/me/player/seek?position_ms=61000&device_id=d2 [key-two] 2 {}\n"
                      "PUT /v1/me/player/repeat?state=context [key-two] 2 {}\n"
                      "PUT /v1/me/player/shuffle?state=true [key-two] 2 {}\n"
                      "PUT /v1/me/player/volume?volume_percent=40 [key-two] 2 {}\n"
                      "POST /v1/me/player/queue?uri=spotify:track:" T1 " [key-two] 2 {}\n"));
}

static void playlists(void) {
    ROUTES({"DELETE /v1/playlists/" T4 "/items", 200, "{\"snapshot_id\":\"s1\"}"},
           {"POST /v1/playlists/" T4 "/items", 201, "{\"snapshot_id\":\"s2\"}"},
           {"PUT /v1/playlists/" T4 "/items", 200, "{\"snapshot_id\":\"s3\"}"},
           {"POST /v1/me/playlists", 201,
            "{\"id\":\"" T3 "\",\"name\":\"Mix\",\"owner\":{\"id\":\"someone\",\"display_name\":\"Some One\"},"
            "\"snapshot_id\":\"s0\",\"description\":\"for &amp; you\"}"});
    struct error err;
    CHECK(spt_web_playlist_add(&web, STR(T4), STR("spotify:track:" T1), &err) == status_ok);
    str snapshot = STR("s2");
    CHECK(spt_web_playlist_reorder(&web, STR(T4), 5, 2, nullptr, &snapshot, &err) == status_ok);
    struct spt_playlist made;
    CHECK(spt_web_create_playlist(&web, STR("Mix"), false, false, STR("for you"), &made, &err) == status_ok);
    CHECK(str_eq(buf_str(&made.id.id), STR(T3)) && str_eq(buf_str(&made.desc), STR("for & you")));
    decl_drop(&spt_playlist_decl, &made);
    CHECK(fake_log_is("DELETE /v1/playlists/" T4 "/items [key-two] 58 {\"items\":[{\"uri\":\"spotify:track:" T1
                      "\"}]}\n"
                      "POST /v1/playlists/" T4 "/items [key-two] 49 {\"uris\":[\"spotify:track:" T1 "\"]}\n"
                      "PUT /v1/playlists/" T4 "/items [key-two] 54 {\"range_start\":2,\"insert_before\":6,"
                      "\"snapshot_id\":\"s2\"}\n"
                      "POST /v1/me/playlists [key-two] 75 {\"name\":\"Mix\",\"public\":false,\"collaborative\":false,"
                      "\"description\":\"for you\"}\n"));
}

static void radio(void) {
    ROUTES({"GET /spt/radio/spotify:track:" T1, 200, "[\"" T2 "\",\"" T3 "\",\"" T4 "\"]"},
           {"GET /v1/tracks/" T2 "?market=from_token", 200, TRACK_JSON(T2, "Two", ARTIST_A)},
           {"GET /v1/tracks/" T3 "?market=from_token", 404, ""},
           // another release of the seed: the same name and artists
           {"GET /v1/tracks/" T4 "?market=from_token", 200, TRACK_JSON(T4, "One", ARTIST_A)},
           {"GET /v1/tracks/" T1 "?market=from_token", 200, TRACK_JSON(T1, "One", ARTIST_A)});
    struct spt_track_list tracks;
    struct error err;
    CHECK(spt_web_radio_tracks(&web, STR("spotify:track:" T1), &tracks, &err) == status_ok);
    CHECK(tracks.items.len == 2);
    if (tracks.items.len == 2) {
        CHECK(str_eq(buf_str(&tracks.items.items[0].id.id), STR(T1)));
        CHECK(str_eq(buf_str(&tracks.items.items[1].id.id), STR(T2)));
    }
    decl_drop(&spt_track_list_decl, &tracks);
    CHECK(fake_log_is("GET /spt/radio/spotify:track:" T1 " [key-two] - \n"
                      "GET /v1/tracks/" T2 "?market=from_token [key-two] - \n"
                      "GET /v1/tracks/" T3 "?market=from_token [key-two] - \n"
                      "GET /v1/tracks/" T4 "?market=from_token [key-two] - \n"
                      "GET /v1/tracks/" T1 "?market=from_token [key-two] - \n"));
}

#define ALBUM(id, name, date, type)                                                                                    \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"release_date\":\"" date "\","                                          \
    "\"artists\":[],\"added_at\":0,\"typ\":" type "}"

static void album_order(void) {
    struct spt_album_list albums = {0};
    struct error err;
    CHECK(decl_json_read(&spt_album_list_decl,
                         STR("{\"items\":[" ALBUM("a1", "Old", "2001", "\"album\"") "," ALBUM(
                             "a2", "New single", "2020-05-01", "\"single\"") "," ALBUM("a3", "New", "2019", "\"album\"")
                                 "," ALBUM("a4", "Odd", "2030", "null") "]}"),
                         &albums, alloc_heap(), &err) == status_ok);
    spt_artist_albums_order(&albums, false);
    CHECK(str_eq(buf_str(&albums.items.items[0].name), STR("Odd")));
    CHECK(str_eq(buf_str(&albums.items.items[1].name), STR("New single")));
    spt_artist_albums_order(&albums, true);
    CHECK(str_eq(buf_str(&albums.items.items[0].name), STR("New")));
    CHECK(str_eq(buf_str(&albums.items.items[1].name), STR("Old")));
    CHECK(str_eq(buf_str(&albums.items.items[2].name), STR("New single")));
    CHECK(str_eq(buf_str(&albums.items.items[3].name), STR("Odd")));
    decl_drop(&spt_album_list_decl, &albums);
}

// A session out of reach: tried again every interval until the time is up, then the dial's failure.
static void out_of_reach(void) {
    struct platform_tcp_listener l;
    uint16_t port = 0;
    bool in_use = false;
    struct error err;
    CHECK(platform_tcp_listen(0, &l, &port, &in_use, &err) == status_ok);
    platform_tcp_listener_stop(&l);
    platform_tcp_listener_close(&l);
    struct buf base;
    buf_init(&base, alloc_heap());
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)port);
    struct spt_relay gone;
    spt_relay_init(&gone, buf_str(&base), buf_str(&key_path), alloc_heap());
    gone.reconnect_ms = 300;
    gone.reconnect_interval_ms = 100;
    struct spt_web w = {.relay = &gone, .a = alloc_heap()};
    uint64_t start = platform_timer_ms();
    struct buf body;
    buf_init(&body, alloc_heap());
    CHECK(spt_web_get(&w, STR("me/"), &body, &err) == status_failed);
    uint64_t took = platform_timer_ms() - start;
    CHECK(took >= 300 && took < 20000);
    CHECK(strncmp(err.text, "http error: request: ", 21) == 0);
    buf_drop(&body);
    buf_drop(&base);
    spt_relay_drop(&gone);
}

int main(void) {
    addresses();
    fake_start();
    client_start();
    current_user();
    errors();
    key_read_again();
    session_endpoints();
    paging();
    library_calls();
    player();
    playlists();
    radio();
    album_order();
    out_of_reach();
    client_stop();
    fake_stop();
    return check_end("web_api_test");
}

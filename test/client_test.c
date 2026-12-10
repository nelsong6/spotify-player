// The client's requests, against the recorded relay (fake_relay.h): what each sends the session and
// Spotify, and what it puts into the state. The data is synthetic; nothing calls Spotify.
#include "../src/app_state.h"
#include "../src/client.h"

#include "check.h"
#include "fake_relay.h"
#include "platform/core.h"
#include "platform/file.h"

#include <stdio.h>
#include <string.h>

#define ARTIST_A "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}"
#define T1 "1iV5W9uYEdYUVa79Axb7Rh"
#define T2 "2iV5W9uYEdYUVa79Axb7Rh"
#define T4 "4iV5W9uYEdYUVa79Axb7Rh"
#define TRACK_JSON(id, name)                                                                                           \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"type\":\"track\",\"artists\":[" ARTIST_A "],\"duration_ms\":1000,"     \
    "\"explicit\":false}"
#define PLAYLIST_JSON(id, name)                                                                                        \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"collaborative\":false,\"owner\":{\"id\":\"someone\","                 \
    "\"display_name\":\"Some One\"},\"snapshot_id\":\"s0\",\"description\":\"\",\"items\":{\"total\":0}}"
#define DEVICES                                                                                                        \
    "{\"devices\":[{\"id\":\"d1\",\"name\":\"Phone\"},{\"id\":\"d2\",\"name\":\"spotify-player\"}]}"
// A playback of a track on an album with a cover, by an album artist.
#define PLAYBACK_JSON                                                                                                  \
    "{\"device\":{\"id\":\"d2\",\"is_active\":true,\"is_private_session\":false,\"is_restricted\":false,"            \
    "\"name\":\"spotify-player\",\"type\":\"Computer\",\"volume_percent\":40},\"repeat_state\":\"off\","            \
    "\"shuffle_state\":false,\"context\":null,\"timestamp\":1700000000000,\"progress_ms\":1000,"                     \
    "\"is_playing\":true,\"item\":{\"album\":{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"name\":\"Re:cord\","              \
    "\"release_date\":\"2001\",\"artists\":[" ARTIST_A "],\"images\":[{\"url\":\"https://i.scdn.co/image/ab\"}]},"   \
    "\"artists\":[" ARTIST_A "],\"duration_ms\":215000,\"explicit\":false,\"id\":\"" T4 "\",\"name\":\"Song\","     \
    "\"type\":\"track\"},\"currently_playing_type\":\"track\",\"actions\":{\"disallows\":{}}}"

// --- The client under test ---------------------------------------------------------------------------

static struct spt_configs configs;
static struct spt_state state;
static struct spt_client client;

static bool error_is(const struct error *err, const char *expected) {
    bool same = strcmp(err->text, expected) == 0;
    if (!same) (void)fprintf(stderr, "error: %s\nexpected: %s\n", err->text, expected);
    return same;
}

static void client_up(void) {
    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, alloc_heap());
    buf_init(&configs.config_folder, alloc_heap());
    buf_init(&configs.cache_folder, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-client-%llx", (unsigned long long)r);
    platform_path_join(&configs.cache_folder, buf_str(&temp), (str){leaf, (size_t)len});
    buf_drop(&temp);
    struct buf image;
    buf_init(&image, alloc_heap());
    platform_path_join(&image, buf_str(&configs.cache_folder), STR("image"));
    CHECK(platform_dir_create_all(buf_str(&image), &err) == status_ok);
    buf_drop(&image);

    struct buf key_path;
    buf_init(&key_path, alloc_heap());
    spt_relay_key_path(&key_path, spt_session_folder(&configs));
    CHECK(platform_file_write(buf_str(&key_path), STR("key-one"), &err) == status_ok);
    fake.key = "key-one";
    struct buf base;
    buf_init(&base, alloc_heap());
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)fake.port);
    spt_state_init(&state, &configs, alloc_heap());
    spt_client_init_at(&client, &state, buf_str(&base), buf_str(&key_path), alloc_heap());
    buf_drop(&base);
    buf_drop(&key_path);
}

static void client_down(void) {
    spt_client_drop(&client);
    spt_state_drop(&state);
    struct error err;
    CHECK(platform_dir_remove_all(buf_str(&configs.cache_folder), &err) == status_ok);
    spt_app_config_drop(&configs.app);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
}

static bool file_holds(enum spt_file_cache key, const char *needle) {
    struct buf path, text;
    buf_init(&path, alloc_heap());
    buf_init(&text, alloc_heap());
    spt_file_cache_path(&path, key, buf_str(&configs.cache_folder));
    struct error err;
    bool found = platform_file_read(buf_str(&path), &text, &err) == status_ok &&
                 str_find(buf_str(&text), str_from(needle)) < text.len;
    if (!found) (void)fprintf(stderr, "%.*s:\n%.*s\n", (int)path.len, path.ptr, (int)text.len, text.ptr);
    buf_drop(&path);
    buf_drop(&text);
    return found;
}

static struct spt_client_request request_of(enum spt_client_request_kind kind) {
    return (struct spt_client_request){.kind = kind};
}

static struct spt_client_request player_request(enum spt_player_request_kind kind) {
    return (struct spt_client_request){.kind = spt_request_player, .player = {.some = true, .value = {.kind = kind}}};
}

// --- Tests -------------------------------------------------------------------------------------------

static void actions(void) {
    struct spt_client_request r = request_of(spt_request_get_current_user);
    CHECK(spt_client_request_action(&r).len == 0);
    r = request_of(spt_request_follow_session_playback);
    CHECK(spt_client_request_action(&r).len == 0);
    r = request_of(spt_request_get_context);
    CHECK(str_eq(spt_client_request_action(&r), STR("load the page")));
    r = player_request(spt_player_next);
    CHECK(str_eq(spt_client_request_action(&r), STR("skip to the next song")));
    r = player_request(spt_player_toggle_mute);
    CHECK(str_eq(spt_client_request_action(&r), STR("mute")));
}

// The player's requests against a buffered playback: each sent to its device and kept.
static void player(void) {
    ROUTES({"PUT /v1/me/player/repeat?state=track&device_id=d2", 204, ""},
           {"PUT /v1/me/player/repeat?state=context&device_id=d2", 204, ""},
           {"PUT /v1/me/player/repeat?state=off&device_id=d2", 204, ""},
           {"PUT /v1/me/player/volume?volume_percent=0&device_id=d2", 204, ""},
           {"PUT /v1/me/player/volume?volume_percent=40&device_id=d2", 204, ""},
           {"PUT /v1/me/player/pause?device_id=d2", 204, ""});
    struct spt_playback_metadata m = {.has_device_id = true, .has_volume = true, .volume = 40, .is_playing = true};
    buf_init(&m.device_name, alloc_heap());
    buf_init(&m.device_id, alloc_heap());
    buf_put(&m.device_id, STR("d2"));
    bool has = true;
    struct error err;
    struct spt_player_request r = {.kind = spt_player_repeat};
    for (int i = 0; i < 3; i++) CHECK(spt_client_handle_player(&client, &r, &has, &m, &err) == status_ok);
    CHECK(m.repeat_state == spt_repeat_off);
    r.kind = spt_player_toggle_mute;
    CHECK(spt_client_handle_player(&client, &r, &has, &m, &err) == status_ok);
    CHECK(m.has_mute && m.mute_state == 40);
    CHECK(spt_client_handle_player(&client, &r, &has, &m, &err) == status_ok);
    CHECK(!m.has_mute);
    r.kind = spt_player_resume_pause;
    CHECK(spt_client_handle_player(&client, &r, &has, &m, &err) == status_ok);
    CHECK(!m.is_playing);
    // already paused: nothing sent
    r.kind = spt_player_pause;
    CHECK(spt_client_handle_player(&client, &r, &has, &m, &err) == status_ok);
    CHECK(fake_log_is("PUT /v1/me/player/repeat?state=track&device_id=d2 [key-one] 2 {}\n"
                      "PUT /v1/me/player/repeat?state=context&device_id=d2 [key-one] 2 {}\n"
                      "PUT /v1/me/player/repeat?state=off&device_id=d2 [key-one] 2 {}\n"
                      "PUT /v1/me/player/volume?volume_percent=0&device_id=d2 [key-one] 2 {}\n"
                      "PUT /v1/me/player/volume?volume_percent=40&device_id=d2 [key-one] 2 {}\n"
                      "PUT /v1/me/player/pause?device_id=d2 [key-one] 2 {}\n"));
    spt_playback_metadata_drop(&m);
    has = false;
    r.kind = spt_player_next;
    CHECK(spt_client_handle_player(&client, &r, &has, &m, &err) == status_failed);
    CHECK(error_is(&err, "no playback found"));
}

// Nothing of the PC's is loaded: play resumes the session's radio, and a start goes to the session's
// speaker by the config's device name.
static void nothing_loaded(void) {
    ROUTES({"POST /spt/resume", 204, ""}, {"GET /v1/me/player/devices", 200, DEVICES},
           {"PUT /v1/me/player/play?device_id=d2", 204, ""});
    struct error err;
    struct spt_client_request r = player_request(spt_player_resume_pause);
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    r = player_request(spt_player_start_playback);
    r.player.value.start.some = true;
    struct spt_context_id *album = &r.player.value.start.value.context;
    album->album.some = true;
    buf_init(&album->album.value.id, alloc_heap());
    buf_put(&album->album.value.id, STR(T4));
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    CHECK(state.session.session.context_uri.some &&
          str_eq(buf_str(&state.session.session.context_uri.value), STR("spotify:album:" T4)));
    decl_drop(&spt_client_request_decl, &r);
    CHECK(fake_log_is("POST /spt/resume [key-one] 0 \n"
                      "GET /v1/me/player/devices [key-one] - \n"
                      "PUT /v1/me/player/play?device_id=d2 [key-one] 54 {\"context_uri\":\"spotify:album:" T4
                      "\"}\n"));
    // no speaker of that name
    ROUTES({"GET /v1/me/player/devices", 200, "{\"devices\":[]}"});
    r = player_request(spt_player_start_playback);
    r.player.value.start.some = true;
    CHECK(spt_client_handle(&client, &r, &err) == status_failed);
    CHECK(error_is(&err, "no Spotify device to play on"));
    decl_drop(&spt_client_request_decl, &r);
}

static void library(void) {
    ROUTES({"GET /v1/me/", 200, "{\"id\":\"someone\",\"display_name\":\"Some One\",\"type\":\"user\"}"},
           {"GET /v1/me/playlists?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[" PLAYLIST_JSON(T1, "First") "," PLAYLIST_JSON(T2, "Second") "],\"total\":2}"},
           {"POST /v1/me/playlists", 201, PLAYLIST_JSON(T4, "Made")});
    struct error err;
    struct spt_client_request r = request_of(spt_request_get_current_user);
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    CHECK(state.data.user_data.user.some);
    r = request_of(spt_request_get_user_playlists);
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    CHECK(state.data.user_data.playlists.len == 2);
    CHECK(file_holds(spt_file_cache_playlists, "Second"));
    r = request_of(spt_request_create_playlist);
    buf_init(&r.text, alloc_heap());
    buf_put(&r.text, STR("Made"));
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    decl_drop(&spt_client_request_decl, &r);
    CHECK(state.data.user_data.playlists.len == 3);
    CHECK(str_eq(buf_str(&state.data.user_data.playlists.items[0].playlist.value.name), STR("Made")));
}

static void contexts(void) {
    ROUTES({"GET /v1/me/tracks?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[{\"added_at\":\"2024-01-01T00:00:00Z\",\"track\":" TRACK_JSON(T1, "Liked") "}],"
            "\"total\":1}"});
    struct error err;
    struct spt_client_request r = request_of(spt_request_get_context);
    r.context.some = true;
    r.context.value.tracks.some = true;
    buf_init(&r.context.value.tracks.value.uri, alloc_heap());
    buf_put(&r.context.value.tracks.value.uri, STR(SPT_USER_LIKED_TRACKS_URI));
    buf_init(&r.context.value.tracks.value.kind, alloc_heap());
    buf_put(&r.context.value.tracks.value.kind, STR("Liked Tracks"));
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    CHECK(spt_cache_get(&state.data.caches.context, STR(SPT_USER_LIKED_TRACKS_URI), platform_timer_ms()) != nullptr);
    CHECK(spt_user_data_is_liked_uri(&state.data.user_data, STR("spotify:track:" T1)));
    CHECK(file_holds(spt_file_cache_saved_tracks, "Liked"));
    buf_clear(&r.context.value.tracks.value.uri);
    buf_put(&r.context.value.tracks.value.uri, STR("odd:tracks"));
    CHECK(spt_client_handle(&client, &r, &err) == status_failed);
    CHECK(error_is(&err, "unsupported Tracks context: odd:tracks"));
    decl_drop(&spt_client_request_decl, &r);
}

// A one-pixel PPM: a cover the ASCII cover's decoder reads.
#define COVER_PPM "P6\n1 1\n255\n\xc8(("

// The session's playback comes in: set, buffered, and a new song's cover kept in the cache folder
// and decoded into memory.
static void follow(void) {
    ROUTES({"GET /spt/image?url=https%3A%2F%2Fi.scdn.co%2Fimage%2Fab", 200, COVER_PPM},
           {"GET /v1/artists/0OdUWJ0sBjDrqHygGUXeCF", 200,
            "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\",\"genres\":[\"pop\"]}"});
    struct error err;
    struct spt_client_request r = request_of(spt_request_follow_session_playback);
    r.playback.some = true;
    r.playback.value.playback.some = true;
    buf_init(&r.playback.value.playback.value, alloc_heap());
    buf_put(&r.playback.value.playback.value, STR(PLAYBACK_JSON));
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    CHECK(state.player.has_playback && state.player.has_buffered && state.player.buffered.is_playing);
    CHECK(spt_cache_get(&state.data.caches.genres, STR("Band"), platform_timer_ms()) != nullptr);
    struct buf path, bytes;
    buf_init(&path, alloc_heap());
    buf_init(&bytes, alloc_heap());
    struct buf folder;
    buf_init(&folder, alloc_heap());
    platform_path_join(&folder, buf_str(&configs.cache_folder), STR("image"));
    // the `:` of "Re:cord" is left out
    platform_path_join(&path, buf_str(&folder), STR("Record-Band-cover-0sNOF9.jpg"));
    buf_drop(&folder);
    CHECK(platform_file_read(buf_str(&path), &bytes, &err) == status_ok && str_eq(buf_str(&bytes), STR(COVER_PPM)));
    const struct spt_cover_image *cover =
        spt_cache_get(&state.data.caches.images, STR("https://i.scdn.co/image/ab"), platform_timer_ms());
    CHECK(cover != nullptr && cover->width == 1 && cover->height == 1 && str_eq(buf_str(&cover->rgb), STR("\xc8((")));
    buf_drop(&path);
    buf_drop(&bytes);
    CHECK(fake_log_is("GET /spt/image?url=https%3A%2F%2Fi.scdn.co%2Fimage%2Fab [key-one] - \n"
                      "GET /v1/artists/0OdUWJ0sBjDrqHygGUXeCF [key-one] - \n"));
    // the same song again: nothing fetched; the session left off, so nothing is buffered
    r.playback.value.left_off = true;
    CHECK(spt_client_handle(&client, &r, &err) == status_ok);
    CHECK(state.player.has_playback && !state.player.has_buffered);
    CHECK(fake_log_is(""));
    decl_drop(&spt_client_request_decl, &r);
}

// The loop: a failed request a person asked for shows why for a while, and the tracker keeps it.
static void request_loop(void) {
    ROUTES({"GET /v1/playlists/" T1 "?market=from_token", 404, ""});
    struct error err;
    CHECK(spt_client_start(&client, 2, &err) == status_ok);
    struct spt_client_request r = request_of(spt_request_get_context);
    r.context.some = true;
    r.context.value.playlist.some = true;
    buf_init(&r.context.value.playlist.value.id, alloc_heap());
    buf_put(&r.context.value.playlist.value.id, STR(T1));
    spt_client_send(&client, &r);
    spt_client_stop(&client);
    struct buf text;
    buf_init(&text, alloc_heap());
    CHECK(spt_problem_get(spt_problem_command, &text));
    CHECK(str_eq(buf_str(&text), STR("Couldn't load the page: status code 404 Not Found")));
    if (!str_eq(buf_str(&text), STR("Couldn't load the page: status code 404 Not Found"))) {
        (void)fprintf(stderr, "problem: %.*s\n", (int)text.len, text.ptr);
    }
    buf_drop(&text);
    spt_problem_clear(spt_problem_command);
    CHECK(state.requests.in_flight_len == 0 && state.requests.failure_len == 1);
}

// The page watcher: a playlist page asks for its playlist once, and the library loads the first
// time it's seen once the screen has settled.
static void page_events(void) {
    ROUTES({"GET /v1/playlists/" T2 "?market=from_token", 200, PLAYLIST_JSON(T2, "Second")},
           {"GET /v1/playlists/" T2 "/items?market=from_token&limit=50&offset=0", 200, "{\"items\":[]}"},
           {"GET /v1/me/playlists?market=from_token&limit=50&offset=0", 200, "{\"items\":[],\"total\":0}"},
           {"GET /v1/me/albums?market=from_token&limit=50&offset=0", 200, "{\"items\":[],\"total\":0}"},
           {"GET /v1/me/following?type=artist", 200, "{\"artists\":{\"items\":[],\"next\":null}}"});
    struct error err;
    // the library page is first: not loaded before the screen settles
    spt_client_page_events(&client, false, false, 1000);
    CHECK(spt_client_start(&client, 1, &err) == status_ok);
    struct spt_context_id id = {.playlist = {.some = true}};
    buf_init(&id.playlist.value.id, alloc_heap());
    buf_put(&id.playlist.value.id, STR(T2));
    struct spt_page page;
    spt_state_lock(&state);
    spt_page_new_context(&page, true, &id, alloc_heap());
    spt_ui_new_page(&state.ui, &page);
    spt_state_unlock(&state);
    decl_drop(&spt_context_id_decl, &id);
    spt_client_page_events(&client, true, false, 1000);
    spt_client_stop(&client);
    CHECK(spt_client_start(&client, 1, &err) == status_ok);
    // cached now: not asked again
    spt_client_page_events(&client, true, false, 9000);
    spt_state_lock(&state);
    struct spt_page *top = spt_ui_current_page(&state.ui);
    CHECK(top->context.some && top->context.value.id.some);
    state.ui.screen.history.len--;
    decl_drop(&spt_page_decl, &state.ui.screen.history.items[state.ui.screen.history.len]);
    spt_state_unlock(&state);
    spt_client_page_events(&client, true, false, 9100);
    spt_client_page_events(&client, true, false, 9200);
    spt_client_stop(&client);
    CHECK(fake_log_is("GET /v1/playlists/" T2 "?market=from_token [key-one] - \n"
                      "GET /v1/playlists/" T2 "/items?market=from_token&limit=50&offset=0 [key-one] - \n"
                      "GET /v1/me/playlists?market=from_token&limit=50&offset=0 [key-one] - \n"
                      "GET /v1/me/albums?market=from_token&limit=50&offset=0 [key-one] - \n"
                      "GET /v1/me/following?type=artist [key-one] - \n"));
}

int main(void) {
    fake_start();
    client_up();
    actions();
    player();
    nothing_loaded();
    library();
    contexts();
    follow();
    request_loop();
    page_events();
    client_down();
    fake_stop();
    spt_problems_finish();
    return check_end("client_test");
}

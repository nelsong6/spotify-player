// The command line (cli/*): the requests as serde_json writes them, clap's table, the socket's
// handlers against the recorded relay (fake_relay.h), and a subcommand reaching a socket. The data is
// synthetic; nothing calls Spotify. The home folder is a temporary one, so the imports' files (under
// the default cache folder, as the Rust kept them) never touch a real one.
#include "../src/cli.h"

#include "check.h"
#include "fake_relay.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/system.h"

#include <stdio.h>
#include <string.h>

#define ARTIST_A "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}"
#define T1 "1iV5W9uYEdYUVa79Axb7Rh"
#define T2 "2iV5W9uYEdYUVa79Axb7Rh"
#define T4 "4iV5W9uYEdYUVa79Axb7Rh"
#define P1 "37i9dQZF1DXcBWIGoYBM5M"
#define P2 "47i9dQZF1DXcBWIGoYBM5M"
#define TRACK_JSON(id, name)                                                                                           \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"type\":\"track\",\"artists\":[" ARTIST_A "],\"duration_ms\":1000,"     \
    "\"explicit\":false}"
#define PLAYLIST_JSON(id, name, total)                                                                                 \
    "{\"id\":\"" id "\",\"name\":\"" name "\",\"collaborative\":false,\"owner\":{\"id\":\"someone\","                 \
    "\"display_name\":\"Some One\"},\"snapshot_id\":\"s0\",\"description\":\"\",\"items\":{\"total\":" #total "}}"
#define ME_JSON "{\"id\":\"someone\",\"display_name\":\"Some One\",\"type\":\"user\"}"
#define DEVICES "{\"devices\":[{\"id\":\"d1\",\"name\":\"Phone\"},{\"id\":\"d2\",\"name\":\"spotify-player\"}]}"
#define PLAYBACK_JSON                                                                                                  \
    "{\"device\":{\"id\":\"d2\",\"is_active\":true,\"is_private_session\":false,\"is_restricted\":false,"            \
    "\"name\":\"spotify-player\",\"type\":\"Computer\",\"volume_percent\":40},\"repeat_state\":\"off\","            \
    "\"shuffle_state\":false,\"context\":null,\"timestamp\":1700000000000,\"progress_ms\":1000,"                     \
    "\"is_playing\":true,\"item\":" TRACK_JSON(T4, "Song") ",\"currently_playing_type\":\"track\","                \
    "\"actions\":{\"disallows\":{}}}"
#define PLAYBACK_ROUTE "GET /v1/me/player?additional_types=track,episode"

// --- Set up ------------------------------------------------------------------------------------------

static struct spt_configs configs;
static struct spt_client client;
static struct buf home;

static bool text_is(str got, const char *expected) {
    bool same = str_eq(got, str_from(expected));
    if (!same) (void)fprintf(stderr, "got:\n%.*s\n---- expected:\n%s\n----\n", (int)got.len, got.ptr, expected);
    return same;
}

static bool error_is(const struct error *err, const char *expected) {
    return text_is(str_from(err->text), expected);
}

// Whether what came since the last check holds text (the log is kept).
static bool fake_log_has(const char *text) {
    platform_mutex_lock(&fake.lock);
    bool has = str_find(buf_str(&fake.log), str_from(text)) < fake.log.len;
    if (!has) (void)fprintf(stderr, "requests:\n%.*s---- lack: %s\n", (int)fake.log.len, fake.log.ptr, text);
    platform_mutex_unlock(&fake.lock);
    return has;
}

// A loopback UDP port nothing holds now.
static uint16_t free_port(void) {
    struct platform_udp u;
    uint16_t port = 0;
    bool in_use = false;
    struct error err;
    CHECK(platform_udp_bind(0, &u, &port, &in_use, &err) == status_ok);
    platform_udp_close(&u);
    return port;
}

static void cli_up(void) {
    buf_init(&home, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-cli-%llx", (unsigned long long)r);
    platform_path_join(&home, buf_str(&temp), (str){leaf, (size_t)len});
    buf_drop(&temp);
    // the default folders are the home folder's
    platform_env_set(platform_env_home, buf_str(&home));
    platform_env_set(platform_env_userprofile, buf_str(&home));

    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, alloc_heap());
    configs.app.client_port = free_port();
    buf_init(&configs.config_folder, alloc_heap());
    buf_init(&configs.cache_folder, alloc_heap());
    platform_path_join(&configs.cache_folder, buf_str(&home), STR("cache"));
    CHECK(platform_dir_create_all(buf_str(&configs.cache_folder), &err) == status_ok);

    struct buf key_path, base;
    buf_init(&key_path, alloc_heap());
    buf_init(&base, alloc_heap());
    spt_relay_key_path(&key_path, spt_session_folder(&configs));
    CHECK(platform_file_write(buf_str(&key_path), STR("key-one"), &err) == status_ok);
    fake.key = "key-one";
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)fake.port);
    spt_client_init_at(&client, nullptr, buf_str(&base), buf_str(&key_path), alloc_heap());
    buf_drop(&base);
    buf_drop(&key_path);
}

static void cli_down(void) {
    spt_client_drop(&client);
    struct error err;
    CHECK(platform_dir_remove_all(buf_str(&home), &err) == status_ok);
    spt_app_config_drop(&configs.app);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
    buf_drop(&home);
}

// --- The wire ----------------------------------------------------------------------------------------

// r written as expected, and read back to the same text.
static bool wire_is(const struct spt_cli_request *r, const char *expected) {
    struct buf out, again;
    buf_init(&out, alloc_heap());
    buf_init(&again, alloc_heap());
    spt_cli_request_write(r, &out);
    bool same = text_is(buf_str(&out), expected);
    struct spt_cli_request back;
    spt_cli_request_init(&back, alloc_heap());
    struct error err;
    if (spt_cli_request_read(buf_str(&out), &back, &err) != status_ok) {
        (void)fprintf(stderr, "read back: %s\n", err.text);
        same = false;
    } else {
        spt_cli_request_write(&back, &again);
        same = text_is(buf_str(&again), expected) && same;
    }
    spt_cli_request_drop(&back);
    buf_drop(&out);
    buf_drop(&again);
    return same;
}

static void the_wire_is_serdes(void) {
    struct spt_cli_request r;
    spt_cli_request_init(&r, alloc_heap());
    r.kind = spt_cli_get_key;
    r.key = spt_cli_key_user_followed_artists;
    CHECK(wire_is(&r, "{\"Get\":{\"Key\":\"UserFollowedArtists\"}}"));

    r.kind = spt_cli_get_item;
    r.item_type = spt_cli_item_track;
    r.has_target = true;
    buf_put(&r.target.text, STR("x"));
    CHECK(wire_is(&r, "{\"Get\":{\"Item\":[\"Track\",{\"Id\":\"x\"}]}}"));
    r.target.is_name = true;
    CHECK(wire_is(&r, "{\"Get\":{\"Item\":[\"Track\",{\"Name\":\"x\"}]}}"));

    r.kind = spt_cli_playback;
    r.playback = spt_cli_play_pause;
    CHECK(wire_is(&r, "{\"Playback\":\"PlayPause\"}"));
    r.playback = spt_cli_volume;
    r.number = -5;
    r.flag = true;
    CHECK(wire_is(&r, "{\"Playback\":{\"Volume\":{\"percent\":-5,\"is_offset\":true}}}"));
    r.playback = spt_cli_seek;
    CHECK(wire_is(&r, "{\"Playback\":{\"Seek\":-5}}"));
    r.playback = spt_cli_start_radio;
    r.item_type = spt_cli_item_playlist;
    CHECK(wire_is(&r, "{\"Playback\":{\"StartRadio\":[\"Playlist\",{\"Name\":\"x\"},true]}}"));
    r.playback = spt_cli_start_context;
    r.item_type = spt_cli_item_album;
    CHECK(wire_is(&r, "{\"Playback\":{\"StartContext\":{\"context_type\":\"Album\",\"id_or_name\":{\"Name\":\"x\"},"
                      "\"shuffle\":true}}}"));
    r.playback = spt_cli_start_liked_tracks;
    r.number = 200;
    CHECK(wire_is(&r, "{\"Playback\":{\"StartLikedTracks\":{\"limit\":200,\"random\":true}}}"));

    r.kind = spt_cli_like;
    CHECK(wire_is(&r, "{\"Like\":{\"unlike\":true}}"));
    r.kind = spt_cli_lyrics;
    r.has_target = false;
    CHECK(wire_is(&r, "{\"Lyrics\":{\"id_or_name\":null}}"));
    r.kind = spt_cli_quit;
    CHECK(wire_is(&r, "\"Quit\""));
    r.kind = spt_cli_search;
    buf_put(&r.text, STR("a \"b\""));
    CHECK(wire_is(&r, "{\"Search\":{\"query\":\"a \\\"b\\\"\"}}"));

    r.kind = spt_cli_playlist;
    r.playlist = spt_cli_playlist_list;
    CHECK(wire_is(&r, "{\"Playlist\":\"List\"}"));
    r.playlist = spt_cli_playlist_sync;
    r.has_id = false;
    r.flag = false;
    CHECK(wire_is(&r, "{\"Playlist\":{\"Sync\":{\"id\":null,\"delete\":false}}}"));
    r.playlist = spt_cli_playlist_edit;
    r.has_id = true;
    buf_put(&r.id, STR(P1));
    r.has_track = true;
    buf_put(&r.track, STR(T1));
    CHECK(wire_is(&r, "{\"Playlist\":{\"Edit\":{\"action\":\"Add\",\"playlist_id\":\"" P1 "\",\"track_id\":\"" T1
                      "\",\"album_id\":null}}}"));
    r.playlist = spt_cli_playlist_import;
    buf_put(&r.to, STR(P2));
    CHECK(wire_is(&r, "{\"Playlist\":{\"Import\":{\"from\":\"" P1 "\",\"to\":\"" P2 "\",\"delete\":false}}}"));
    spt_cli_request_drop(&r);

    // rspotify reads an id from its URI too
    spt_cli_request_init(&r, alloc_heap());
    struct error err;
    CHECK(spt_cli_request_read(STR("{\"Playlist\":{\"Delete\":{\"id\":\"spotify:playlist:" P1 "\"}}}"), &r, &err) ==
          status_ok);
    CHECK(r.kind == spt_cli_playlist && r.playlist == spt_cli_playlist_delete && text_is(buf_str(&r.id), P1));
    spt_cli_request_drop(&r);
    spt_cli_request_init(&r, alloc_heap());
    CHECK(spt_cli_request_read(STR("{\"Get\":{\"Nothing\":1}}"), &r, &err) == status_failed);
    CHECK(spt_cli_request_read(STR("{\"Get\""), &r, &err) == status_failed);
    spt_cli_request_drop(&r);

    // a Response is its bytes as numbers
    struct buf json, data;
    buf_init(&json, alloc_heap());
    buf_init(&data, alloc_heap());
    spt_cli_response_write(true, STR("hi"), &json);
    CHECK(text_is(buf_str(&json), "{\"Ok\":[104,105]}"));
    bool ok = false;
    CHECK(spt_cli_response_read(STR("{\"Err\":[110,111]}"), &ok, &data, &err) == status_ok);
    CHECK(!ok && text_is(buf_str(&data), "no"));
    CHECK(spt_cli_response_read(STR("{\"Ok\":[300]}"), &ok, &data, &err) == status_failed);
    buf_drop(&json);
    buf_drop(&data);
}

// --- The command line --------------------------------------------------------------------------------

#define PARSE(line, ...)                                                                                               \
    do {                                                                                                               \
        static const str args_[] = {__VA_ARGS__};                                                                      \
        struct error parse_err_;                                                                                       \
        CHECK(spt_cli_parse(sizeof args_ / sizeof args_[0], args_, (line), alloc_heap(), &parse_err_) == status_ok);  \
    } while (0)

static void the_command_line_is_clap_s(void) {
    struct spt_cli_line line;
    PARSE(&line, STR("playback"), STR("volume"), STR("--offset"), STR("10"));
    CHECK(!line.exit && line.command == spt_cli_cmd_volume && line.values.number == 10 && line.values.offset);
    struct buf expected;
    buf_init(&expected, alloc_heap());
    platform_path_join(&expected, buf_str(&home), STR(".cache/spotify-player"));
    CHECK(str_eq(buf_str(&line.cache_folder), buf_str(&expected)));
    buf_clear(&expected);
    platform_path_join(&expected, buf_str(&home), STR(".config/spotify-player"));
    CHECK(str_eq(buf_str(&line.config_folder), buf_str(&expected)));
    buf_drop(&expected);
    spt_cli_line_drop(&line);

    PARSE(&line, STR("-c"), STR("conf"), STR("-o"), STR("theme=dracula"), STR("-o"), STR("a=b"), STR("features"));
    CHECK(line.command == spt_cli_cmd_features && text_is(buf_str(&line.config_folder), "conf"));
    CHECK(line.values.overrides.len == 2 && str_eq(line.values.overrides.items[1], STR("a=b")));
    spt_cli_line_drop(&line);

    // no subcommand: the app
    PARSE(&line, STR("-t"), STR("dark"));
    CHECK(!line.exit && line.command == spt_cli_none && str_eq(line.values.theme, STR("dark")));
    spt_cli_line_drop(&line);

    PARSE(&line, STR("playback"), STR("volume"), STR("150"));
    CHECK(line.exit && line.to_stderr && line.code == 2);
    CHECK(text_is(buf_str(&line.text), "error: invalid value '150' for '<percent>': 150 is not in -100..=100\n\n"
                                        "For more information, try '--help'.\n"));
    spt_cli_line_drop(&line);

    PARSE(&line, STR("get"), STR("item"), STR("track"));
    CHECK(line.exit && line.code == 2);
    CHECK(text_is(buf_str(&line.text), "error: the following required arguments were not provided:\n"
                                        "  <--id <ID>|--name <NAME>>\n\nFor more information, try '--help'.\n"));
    spt_cli_line_drop(&line);

    PARSE(&line, STR("get"), STR("item"), STR("track"), STR("--id"), STR("a"), STR("--name"), STR("b"));
    CHECK(line.exit && line.to_stderr && line.code == 2);
    spt_cli_line_drop(&line);

    PARSE(&line, STR("get"), STR("key"), STR("everything"));
    CHECK(line.exit && line.to_stderr && line.code == 2);
    spt_cli_line_drop(&line);

    PARSE(&line, STR("playlist"), STR("new"), STR(""));
    CHECK(line.exit && line.code == 2 && str_find(buf_str(&line.text), STR("'[name]'")) < line.text.len);
    spt_cli_line_drop(&line);

    PARSE(&line, STR("playlist"), STR("edit"), STR("add"), STR(P1));
    CHECK(line.exit && line.code == 2 &&
          str_find(buf_str(&line.text), STR("<--track-id <TRACK_ID>|--album-id <ALBUM_ID>>")) < line.text.len);
    spt_cli_line_drop(&line);

    // lyrics' id or name is optional
    PARSE(&line, STR("lyrics"));
    CHECK(!line.exit && line.command == spt_cli_cmd_lyrics);
    spt_cli_line_drop(&line);

    PARSE(&line, STR("--version"));
    CHECK(line.exit && !line.to_stderr && line.code == 0 && text_is(buf_str(&line.text), "spotify_player dev\n"));
    spt_cli_line_drop(&line);

    PARSE(&line, STR("playlist"), STR("import"), STR("--help"));
    CHECK(line.exit && line.code == 0 &&
          str_find(buf_str(&line.text), STR("only imports new tracks since last import.\n")) < line.text.len);
    spt_cli_line_drop(&line);

    PARSE(&line, STR("--help"));
    CHECK(line.exit && line.code == 0 &&
          str_find(buf_str(&line.text), STR("A Spotify player in the terminal with full feature parity")) <
              line.text.len);
    spt_cli_line_drop(&line);
}

// A subcommand's output for a command line.
STATUS static enum status run_line(struct spt_cli_output *out, struct error *err, size_t count, const str *args) {
    struct spt_cli_line line;
    CHECK(spt_cli_parse(count, args, &line, alloc_heap(), err) == status_ok);
    CHECK(!line.exit);
    spt_cli_output_init(out, alloc_heap());
    enum status result = spt_cli_handle_subcommand(&line, &configs, out, alloc_heap(), err);
    spt_cli_line_drop(&line);
    return result;
}

#define RUN(out, err, ...)                                                                                             \
    run_line((out), (err), sizeof (const str[]){__VA_ARGS__} / sizeof(str), (const str[]){__VA_ARGS__})

static void features_and_authenticate_need_no_spt(void) {
    struct spt_cli_output out;
    struct error err;
    CHECK(RUN(&out, &err, STR("features")) == status_ok);
    CHECK(text_is(buf_str(&out.out), "Compile-time features:\n  \xE2\x9C\x97 streaming\n  \xE2\x9C\x93 cast\n"
                                     "  \xE2\x9C\x93 ascii-cover\n  \xE2\x9C\x93 media-control\n  \xE2\x9C\x97 image\n"
                                     "  \xE2\x9C\x97 ratatui-image\n  \xE2\x9C\x97 sixel\n  \xE2\x9C\x97 pixelate\n"
                                     "  \xE2\x9C\x97 notify\n  \xE2\x9C\x97 fzf\n"));
    spt_cli_output_drop(&out);
    CHECK(RUN(&out, &err, STR("authenticate")) == status_ok);
    CHECK(out.code == 0 && str_find(buf_str(&out.out), STR("relay")) < out.out.len);
    spt_cli_output_drop(&out);
}

// --- The handlers ------------------------------------------------------------------------------------

static struct spt_cli_server server;

STATUS static enum status handle(const struct spt_cli_request *r, struct buf *data, struct error *err) {
    buf_clear(data);
    return spt_cli_handle_request(&server, r, data, err);
}

static void requests_ask_spotify_through_the_relay(void) {
    server = (struct spt_cli_server){.a = alloc_heap(), .configs = &configs, .client = &client};
    struct spt_cli_request r;
    spt_cli_request_init(&r, alloc_heap());
    struct buf data;
    buf_init(&data, alloc_heap());
    struct error err;

    // devices: Spotify's list as it came
    ROUTES({"GET /v1/me/player/devices", 200, DEVICES});
    r.kind = spt_cli_get_key;
    r.key = spt_cli_key_devices;
    CHECK(handle(&r, &data, &err) == status_ok);
    CHECK(text_is(buf_str(&data), "[{\"id\":\"d1\",\"name\":\"Phone\"},{\"id\":\"d2\",\"name\":\"spotify-player\"}]"));
    // no playback: null
    ROUTES({PLAYBACK_ROUTE, 204, ""});
    r.key = spt_cli_key_playback;
    CHECK(handle(&r, &data, &err) == status_ok && text_is(buf_str(&data), "null"));
    r.key = spt_cli_key_app;
    CHECK(handle(&r, &data, &err) == status_failed && error_is(&err, "no running app to read the state of"));

    // an item by a name nothing matches, or by an id that isn't one
    ROUTES({"GET /v1/search?q=zz+top&type=track", 200, "{\"tracks\":{\"items\":[]}}"});
    r.kind = spt_cli_get_item;
    r.item_type = spt_cli_item_track;
    r.has_target = true;
    r.target.is_name = true;
    buf_put(&r.target.text, STR("zz top"));
    CHECK(handle(&r, &data, &err) == status_failed && error_is(&err, "Cannot find track with name='zz top'"));
    CHECK(fake_log_is("GET /v1/search?q=zz+top&type=track [key-one] - \n"));
    r.target.is_name = false;
    buf_clear(&r.target.text);
    buf_put(&r.target.text, STR("not-an-id"));
    CHECK(handle(&r, &data, &err) == status_failed && error_is(&err, "InvalidId"));
    buf_clear(&r.target.text);
    buf_put(&r.target.text, STR(T4));
    ROUTES({"GET /v1/tracks/" T4 "?market=from_token", 200, TRACK_JSON(T4, "Song")});
    CHECK(handle(&r, &data, &err) == status_ok && str_find(buf_str(&data), STR("\"name\":\"Song\"")) < data.len);

    // lyrics of a track, by its id
    ROUTES({"GET /v1/tracks/" T4 "?market=from_token", 200, TRACK_JSON(T4, "Song")},
           {"GET /spt/lyrics/" T4, 200, "[[0,\"first\"],[1500,\"second\"]]"});
    r.kind = spt_cli_lyrics;
    CHECK(handle(&r, &data, &err) == status_ok && text_is(buf_str(&data), "Song - Band\n\nfirst\nsecond\n"));
    // of the track playing: none plays
    ROUTES({PLAYBACK_ROUTE, 204, ""});
    r.has_target = false;
    CHECK(handle(&r, &data, &err) == status_failed && error_is(&err, "No active playback"));

    // like: nothing plays, nothing liked
    r.kind = spt_cli_like;
    r.flag = false;
    CHECK(handle(&r, &data, &err) == status_ok);
    CHECK(fake_log_is(PLAYBACK_ROUTE " [key-one] - \n" PLAYBACK_ROUTE " [key-one] - \n"));
    ROUTES({PLAYBACK_ROUTE, 200, PLAYBACK_JSON},
           {"PUT /v1/me/library?uris=spotify%3Atrack%3A" T4, 200, ""});
    CHECK(handle(&r, &data, &err) == status_ok);
    CHECK(fake_log_has("PUT /v1/me/library?uris=spotify%3Atrack%3A" T4));

    // a volume offset adds as the Rust's i8 did: 40 + 100 wraps, so 0
    ROUTES({PLAYBACK_ROUTE, 200, PLAYBACK_JSON}, {"GET /v1/me/player/devices", 200, DEVICES},
           {"PUT /v1/me/player/volume?volume_percent=0&device_id=d2", 204, ""});
    r.kind = spt_cli_playback;
    r.playback = spt_cli_volume;
    r.number = 100;
    r.flag = true;
    CHECK(handle(&r, &data, &err) == status_ok);
    CHECK(fake_log_has("PUT /v1/me/player/volume?volume_percent=0&device_id=d2"));
    r.flag = false;
    r.number = -3;
    CHECK(handle(&r, &data, &err) == status_failed &&
          error_is(&err, "out of range integral type conversion attempted"));
    ROUTES({PLAYBACK_ROUTE, 204, ""});
    r.number = 30;
    CHECK(handle(&r, &data, &err) == status_failed && error_is(&err, "no active playback found!"));
    r.playback = spt_cli_seek;
    CHECK(handle(&r, &data, &err) == status_failed && error_is(&err, "no active playback found!"));
    ROUTES({PLAYBACK_ROUTE, 200, PLAYBACK_JSON},
           {"PUT /v1/me/player/seek?position_ms=1500&device_id=d2", 204, ""});
    r.number = 500;
    CHECK(handle(&r, &data, &err) == status_ok);
    CHECK(fake_log_has("PUT /v1/me/player/seek?position_ms=1500&device_id=d2"));

    // a radio seeded with a random song needs a playlist
    ROUTES({PLAYBACK_ROUTE, 204, ""});
    r.playback = spt_cli_start_radio;
    r.item_type = spt_cli_item_track;
    r.flag = true;
    r.has_target = true;
    CHECK(handle(&r, &data, &err) == status_failed && error_is(&err, "--random-song needs a playlist"));

    // quit with no app: the subcommand ends quietly
    r.kind = spt_cli_quit;
    CHECK(handle(&r, &data, &err) == status_ok && atomic_load(&server.quit));
    atomic_store(&server.quit, false);

    spt_cli_request_drop(&r);
    buf_drop(&data);
}

static void playlist_commands_say_what_they_did(void) {
    struct spt_cli_request r;
    spt_cli_request_init(&r, alloc_heap());
    r.kind = spt_cli_playlist;
    struct buf data;
    buf_init(&data, alloc_heap());
    struct error err;

    ROUTES({"GET /v1/me/", 200, ME_JSON},
           {"GET /v1/me/playlists?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[" PLAYLIST_JSON(P1, "First", 0) "," PLAYLIST_JSON(P2, "Second", 0) "],\"total\":2}"},
           {"POST /v1/me/playlists", 201, PLAYLIST_JSON(P2, "Made", 0)},
           {"GET /v1/me/library/contains?uris=spotify%3Aplaylist%3A" P1, 200, "[false]"},
           {"POST /v1/playlists/" P1 "/items", 201, "{\"snapshot_id\":\"s1\"}"},
           {"DELETE /v1/playlists/" P1 "/items", 200, "{\"snapshot_id\":\"s2\"}"},
           {"GET /v1/albums/" T1, 200,
            "{\"name\":\"Record\",\"tracks\":{\"items\":[{\"id\":\"" T1 "\"},{\"id\":null},{\"id\":\"" T2 "\"}]}}"});
    r.playlist = spt_cli_playlist_list;
    CHECK(handle(&r, &data, &err) == status_ok && text_is(buf_str(&data), P1 ": First\n" P2 ": Second"));
    CHECK(fake_log_has("GET /v1/me/ [key-one]"));

    r.playlist = spt_cli_playlist_new;
    buf_put(&r.text, STR("Made"));
    CHECK(handle(&r, &data, &err) == status_ok &&
          text_is(buf_str(&data), "Playlist 'Made' with id 'spotify:playlist:" P2 "' was created."));

    r.playlist = spt_cli_playlist_delete;
    r.has_id = true;
    buf_put(&r.id, STR(P1));
    CHECK(handle(&r, &data, &err) == status_ok &&
          text_is(buf_str(&data), "Playlist 'spotify:playlist:" P1 "' was not followed by the user, nothing to be "
                                  "done."));

    r.playlist = spt_cli_playlist_edit;
    r.has_track = true;
    buf_put(&r.track, STR(T1));
    CHECK(handle(&r, &data, &err) == status_ok &&
          text_is(buf_str(&data), "Track '" T1 "' added to playlist '" P1 "'"));
    CHECK(fake_log_has("{\"uris\":[\"spotify:track:" T1 "\"]}"));
    r.has_track = false;
    r.has_album = true;
    buf_put(&r.album, STR(T1));
    r.is_delete = true;
    CHECK(handle(&r, &data, &err) == status_ok &&
          text_is(buf_str(&data), "Album 'Record' (2 tracks) removed from playlist '" P1 "'"));
    CHECK(fake_log_has("{\"items\":[{\"uri\":\"spotify:track:" T1 "\"},{\"uri\":\"spotify:track:" T2 "\"}]}"));
    r.has_album = false;
    CHECK(handle(&r, &data, &err) == status_failed &&
          error_is(&err, "Either track_id or album_id must be provided"));

    // no imports yet: nothing to sync
    r.playlist = spt_cli_playlist_sync;
    r.has_id = false;
    CHECK(handle(&r, &data, &err) == status_failed);

    // an import, then another once a track left the source
    ROUTES({"GET /v1/me/", 200, ME_JSON}, {"GET /v1/playlists/" P1 "?market=from_token", 200,
                                           PLAYLIST_JSON(P1, "First", 2)},
           {"GET /v1/playlists/" P1 "/items?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[{\"item\":" TRACK_JSON(T1, "One") "},{\"item\":" TRACK_JSON(T2, "Two") "}]}"},
           {"GET /v1/playlists/" P2 "?market=from_token", 200, PLAYLIST_JSON(P2, "Second", 1)},
           {"GET /v1/playlists/" P2 "/items?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[{\"item\":" TRACK_JSON(T2, "Two") "}]}"},
           {"POST /v1/playlists/" P2 "/items", 201, "{\"snapshot_id\":\"s1\"}"});
    r.playlist = spt_cli_playlist_import;
    r.has_id = true;
    buf_clear(&r.id);
    buf_put(&r.id, STR(P1));
    buf_put(&r.to, STR(P2));
    r.flag = true;
    CHECK(handle(&r, &data, &err) == status_ok &&
          text_is(buf_str(&data), "Importing from " P1 ":First to " P2 ":Second...\n"
                                  "New tracks imported to Second: \n    " T1 ": One\n"));
    struct buf file, saved;
    buf_init(&file, alloc_heap());
    buf_init(&saved, alloc_heap());
    platform_path_join(&file, buf_str(&home), STR(".cache/spotify-player/imports/" P2 "/" P1));
    CHECK(platform_file_read(buf_str(&file), &saved, &err) == status_ok);
    CHECK(text_is(buf_str(&saved), "[{\"id\":\"" T1 "\",\"name\":\"One\"},{\"id\":\"" T2 "\",\"name\":\"Two\"}]"));

    ROUTES({"GET /v1/me/", 200, ME_JSON}, {"GET /v1/playlists/" P1 "?market=from_token", 200,
                                           PLAYLIST_JSON(P1, "First", 1)},
           {"GET /v1/playlists/" P1 "/items?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[{\"item\":" TRACK_JSON(T2, "Two") "}]}"},
           {"GET /v1/playlists/" P2 "?market=from_token", 200, PLAYLIST_JSON(P2, "Second", 2)},
           {"GET /v1/playlists/" P2 "/items?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[{\"item\":" TRACK_JSON(T1, "One") "},{\"item\":" TRACK_JSON(T2, "Two") "}]}"},
           {"DELETE /v1/playlists/" P2 "/items", 200, "{\"snapshot_id\":\"s2\"}"});
    CHECK(handle(&r, &data, &err) == status_ok &&
          text_is(buf_str(&data), "Importing from " P1 ":First to " P2 ":Second...\n"
                                  "Tracks deleted from First: \n\n    " T1 ": One\n"
                                  "New tracks imported to Second: \n"));
    CHECK(fake_log_has("{\"items\":[{\"uri\":\"spotify:track:" T1 "\"}]}"));

    // a sync of a playlist no longer followed deletes its imports
    ROUTES({"GET /v1/me/", 200, ME_JSON}, {"GET /v1/me/library/contains?uris=spotify%3Aplaylist%3A" P2, 200,
                                           "[false]"});
    r.playlist = spt_cli_playlist_sync;
    r.has_id = false;
    CHECK(handle(&r, &data, &err) == status_ok &&
          text_is(buf_str(&data), "Not following playlist '" P2 "'. Deleted its import data in the cache "
                                  "folder...\n"));
    CHECK(!platform_file_exists(buf_str(&file)));

    buf_drop(&file);
    buf_drop(&saved);
    buf_drop(&data);
    spt_cli_request_drop(&r);
}

// --- The socket --------------------------------------------------------------------------------------

static void a_subcommand_reaches_the_open_socket(void) {
    struct error err;
    struct spt_cli_server open = {0};
    CHECK(spt_cli_server_start(&open, &configs, &client, nullptr, configs.app.client_port, alloc_heap(), &err) ==
          status_ok);

    ROUTES({"GET /v1/me/", 200, ME_JSON},
           {"GET /v1/me/playlists?market=from_token&limit=50&offset=0", 200,
            "{\"items\":[" PLAYLIST_JSON(P1, "First", 0) "],\"total\":1}"});
    struct spt_cli_output out;
    CHECK(RUN(&out, &err, STR("playlist"), STR("list")) == status_ok);
    CHECK(out.code == 0 && text_is(buf_str(&out.out), P1 ": First\n"));
    spt_cli_output_drop(&out);

    // a failure is the answer's: on stderr, exit 1
    ROUTES({"GET /v1/search?q=zz&type=track", 200, "{\"tracks\":{\"items\":[]}}"});
    CHECK(RUN(&out, &err, STR("get"), STR("item"), STR("track"), STR("--name"), STR("zz")) == status_ok);
    CHECK(out.code == 1 && text_is(buf_str(&out.err), "Bad request: Cannot find track with name='zz'\n"));
    spt_cli_output_drop(&out);

    // an answer longer than a datagram comes in pieces; "\n" escapes become line breaks
    static char line[3001];
    memset(line, 'a', sizeof line - 1);
    struct buf lyrics;
    buf_init(&lyrics, alloc_heap());
    buf_format(&lyrics, "[[0,\"%s\"],[1,\"x\\\\ny\"]]", line);
    struct route routes[] = {{"GET /v1/tracks/" T4 "?market=from_token", 200, TRACK_JSON(T4, "Song")},
                             {"GET /spt/lyrics/" T4, 200, lyrics.ptr}};
    buf_put_byte(&lyrics, '\0');
    routes[1].body = lyrics.ptr;
    fake_routes(routes, 2);
    CHECK(RUN(&out, &err, STR("lyrics"), STR("--id"), STR(T4)) == status_ok);
    CHECK(out.code == 0 && out.out.len == strlen("Song - Band\n\n") + 3000 + strlen("\nx\ny\n\n"));
    CHECK(str_find(buf_str(&out.out), STR("\nx\ny\n\n")) < out.out.len);
    spt_cli_output_drop(&out);
    buf_drop(&lyrics);

    spt_cli_server_stop(&open);
    spt_cli_server_stop(&open);

    // nothing on the port: the subcommand answers itself, and its quit ends it quietly
    CHECK(RUN(&out, &err, STR("quit")) == status_ok);
    CHECK(out.code == 0 && out.out.len == 0 && out.err.len == 0);
    spt_cli_output_drop(&out);
}

int main(void) {
    fake_start();
    cli_up();
    the_wire_is_serdes();
    the_command_line_is_clap_s();
    features_and_authenticate_need_no_spt();
    requests_ask_spotify_through_the_relay();
    playlist_commands_say_what_they_did();
    a_subcommand_reaches_the_open_socket();
    cli_down();
    fake_stop();
    spt_problems_finish();
    return check_end("cli_test");
}

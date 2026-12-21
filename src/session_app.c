// The session app on a lease (SES-1020's P12): spotify-player 0.25.8's streaming.rs (new_connection and its player
// events), with its start (lib.rs's start_app, session half) and listeners.rs's pause, as ix runs them: by the PC
// holding the session's lease, in ix.exe, in place of spt-session's slots, handover.rs and release.rs.
//
// Threads: the member's (the lease told, never waited on there), the app's control thread (the lease's acts: the
// session started and stopped, the lease released), Spirc's (librespot_spirc_run), and the player events' thread
// (the plays reported and recorded, the quiet moments told to the control thread). Nothing polls.
//
// The last session (last_session.c) follows the lease as a record: the holder records where its player is as each
// play, pause, seek and song's end is told, before the quiet moment that hands the lease over is; the PC that takes
// the lease loads it into Spirc, at the same track and place, playing or paused as it was. Once a run stops, what
// its shutdown's pause says is not recorded, so the place stays the one it was handed over at.
//
// Following Spotify (follow.c): the cluster Spotify pushes to the dealer is read by a thread of its own, which
// follows it as follow.rs does, moves the radio's place on when Spotify plays inside it while followed, and sets a
// second player playing along with a followed device, into the same sink; the radio's own player starting stops it.
//
// The cast (cast_serve.c, P13): both players write to its sink, and it serves the PCs over their link while the
// session runs here; once it stops here (a lease lost or handed over), every PC's stream ends and the PCs ask the
// next holder. The PCs it says play aloud are the heard ones (spt_session_app_heard).
//
// Not here yet (the P12b report's "What P13 needs"): the session's Web API calls (rspotify's PKCE client),
// keeper.rs's kept playlists, and the volume kept (save_volume).
#include "session_app.h"

#include "base/codec.h"
#include "cast_serve.h"
#include "follow.h"
#include "history.h"
#include "last_session.h"
#include "house.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "play_report.h"
#include "utils.h"

#include <secrets/declare.h>

DECL_DESCRIBE(spt_stored_credentials, SPT_STORED_CREDENTIALS_FIELDS);

// The stored credentials, kept by the session app (ix/secrets' list: spotify-player/credentials).
#define SPT_SESSION_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(spt_session, "spotify-player", SPT_SESSION_SECRETS);

// --- The lease

enum spt_session_act spt_session_lease_told(struct spt_session_lease *l, const struct house_pc_lease *now) {
    l->holds = now->holds;
    l->handing = now->handing;
    if (!l->holds) {
        if (l->running) {
            l->running = false;
            return spt_session_act_stop;
        }
        return spt_session_act_none;
    }
    if (!l->running) {
        if (l->handing) {
            return spt_session_act_release;
        }
        l->running = true;
        l->quiet = true; // nothing plays yet
        return spt_session_act_start;
    }
    if (l->handing && l->quiet) {
        l->running = false;
        return spt_session_act_hand;
    }
    return spt_session_act_none;
}

enum spt_session_act spt_session_lease_quiet(struct spt_session_lease *l, bool quiet) {
    l->quiet = quiet;
    if (quiet && l->running && l->holds && l->handing) {
        l->running = false;
        return spt_session_act_hand;
    }
    return spt_session_act_none;
}

bool spt_session_quiet_of(const struct librespot_player_event *e, bool *quiet) {
    switch (e->kind) {
    case librespot_player_end_of_track:
    case librespot_player_unavailable:
    case librespot_player_paused:
    case librespot_player_stopped:
        *quiet = true;
        return true;
    case librespot_player_loading:
    case librespot_player_playing:
        *quiet = false;
        return true;
    case librespot_player_play_request_id_changed:
    case librespot_player_preloading:
    case librespot_player_time_to_preload_next_track:
    case librespot_player_volume_changed:
    case librespot_player_position_correction:
    case librespot_player_seeked:
    case librespot_player_track_changed:
    case librespot_player_session_connected:
    case librespot_player_session_disconnected:
    case librespot_player_session_client_changed:
    case librespot_player_shuffle_changed:
    case librespot_player_repeat_changed:
    case librespot_player_auto_play_changed:
    case librespot_player_filter_explicit_content_changed:
        return false;
    }
    return false;
}

bool spt_session_unheard(bool playing, bool heard_known, size_t heard_count) {
    return playing && heard_known && heard_count == 0;
}

// --- The stored credentials

STATUS enum status spt_credentials_read(str json, struct librespot_credentials *out, struct error *err) {
    struct spt_stored_credentials stored = {};
    if (decl_json_read(&spt_stored_credentials_decl, json, &stored, out->auth_data.a, err) != status_ok) {
        return status_failed;
    }
    enum status result = status_ok;
    buf_clear(&out->username);
    buf_put(&out->username, buf_str(&stored.username));
    out->auth_type = (int32_t)stored.auth_type;
    buf_clear(&out->auth_data);
    if (!base64_decode(&out->auth_data, base64_standard, buf_str(&stored.auth_data))) {
        error_set(err, "the stored credentials' auth_data isn't base64");
        result = status_failed;
    }
    decl_drop(&spt_stored_credentials_decl, &stored);
    return result;
}

void spt_credentials_write(const struct librespot_credentials *c, struct buf *out) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("username"));
    decl_json_string(&w, buf_str(&c->username));
    decl_json_key(&w, STR("auth_type"));
    struct buf number;
    buf_init(&number, c->auth_data.a);
    buf_format(&number, "%d", (int)c->auth_type);
    decl_json_raw(&w, buf_str(&number));
    buf_drop(&number);
    decl_json_key(&w, STR("auth_data"));
    struct buf data;
    buf_init(&data, c->auth_data.a);
    base64_encode(&data, base64_standard, buf_str(&c->auth_data));
    decl_json_string(&w, buf_str(&data));
    buf_drop(&data);
    decl_json_object_end(&w);
}

// --- The app

enum app_msg_kind : uint8_t {
    app_msg_lease,
    app_msg_quiet,
    app_msg_heard,
    app_msg_follow,
    app_msg_end,
};

struct app_msg {
    enum app_msg_kind kind;
    struct house_pc_lease lease; // its holder not kept
    bool quiet;
};

// One session, from the lease's start to its stop.
struct app_run {
    struct spt_session_app *app;
    struct buf device_id, session_id;
    struct librespot_http *http;
    struct librespot_session *session;
    struct librespot_dealer *dealer;
    struct librespot_softmixer mixer;
    struct librespot_player *player;
    struct platform_queue *spirc_events, *events;
    struct librespot_spirc *spirc;
    struct platform_thread *spirc_thread, *events_thread;
    struct spt_play_report_post post;
    struct spt_play_report report;
    struct spt_history history;
    // The last session's place, the events thread's: the state last recorded, and the item's URI.
    enum spt_rec_session_state place_state;
    struct buf place_uri;
    bool ending; // under the app's lock: the run is stopping, so nothing more is recorded
    // Following Spotify (follow.c), under the app's lock: what the cluster says plays, and the player playing along
    // with another device. The cluster's updates come in a queue of their own, read by a thread of their own.
    struct spt_follow follow;
    struct spt_along along;
    struct librespot_player *along_player;
    struct platform_queue *cluster;
    struct platform_thread *follow_thread;
};

struct spt_session_app {
    struct allocator *a;
    struct spt_session_app_config config;
    struct buf device_name, release, client_id;
    struct house_host *host;
    uint64_t watch;
    struct platform_queue *control;
    struct platform_thread *control_thread;
    struct spt_session_lease lease; // the control thread's
    struct app_run *run;            // the control thread's
    // Who plays it aloud (the PCs' names, set from any thread), and whether the session plays.
    struct platform_mutex lock;
    bool playing;
    bool heard_known;
    struct strs heard;
    struct alloc_arena heard_arena;
    // The cast, served to the PCs over their link while the session runs here (cast_serve.h).
    struct spt_cast_server *cast;
};

static void app_told(void *ctx, struct house_node *node, str service, const struct house_pc_lease *now) {
    (void)node;
    (void)service;
    struct spt_session_app *app = ctx;
    struct app_msg m = {.kind = app_msg_lease, .lease = *now};
    m.lease.holder = STR("");
    (void)platform_queue_send(app->control, &m);
}

// 16 random bytes in hex: a fresh device id each start, as today (a lease move is a device change in Spotify's eyes).
static void app_random_hex(struct buf *out) {
    uint8_t bytes[16] = {};
    struct error err;
    if (platform_random(bytes, sizeof bytes, &err) != status_ok) {
        spt_log(spt_log_warn, "The OS gave no random bytes for the session's ids: %s", error_text(&err).ptr);
    }
    hex_encode(out, (str){(const char *)bytes, sizeof bytes});
}

// The heard PCs, copied for a play's record: the caller drops the list (its strings in arena).
static bool app_heard(struct spt_session_app *app, struct strs *copy, struct alloc_arena *arena) {
    platform_mutex_lock(&app->lock);
    bool known = app->heard_known;
    for (size_t i = 0; i < app->heard.len; i++) {
        strs_push(copy, alloc_str(&arena->allocator, app->heard.items[i]));
    }
    platform_mutex_unlock(&app->lock);
    return known;
}

static void app_pause(struct app_run *r, const char *why) {
    struct error err;
    spt_log(spt_log_info, "%s; pausing", why);
    if (librespot_spirc_command(r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_pause}, &err) !=
        status_ok) {
        spt_log(spt_log_warn, "The session couldn't pause: %s", error_text(&err).ptr);
    }
}

// The player's events, as streaming.rs's player_event_task takes them.
static void app_events_run(void *arg) {
    struct app_run *r = arg;
    struct spt_session_app *app = r->app;
    struct librespot_player_event e;
    while (platform_queue_recv(r->events, &e)) {
        struct alloc_arena arena;
        alloc_arena_init(&arena, app->a);
        struct strs heard;
        strs_init(&heard, &arena.allocator);
        bool known = app_heard(app, &heard, &arena);
        // what the playback plays from, its continue mode and its radio: the last session's, when the song is its
        struct spt_history_describe describe = {.heard_by = heard.items, .heard_count = heard.len};
        struct spt_rec_last_session saved;
        uint64_t version = 0;
        struct error why;
        if (spt_rec_last_session_get(app->host, &arena.allocator, STR(SPT_LAST_SESSION_KEY), &saved, &version, &why) ==
                status_ok &&
            version != 0) {
            struct buf track;
            buf_init(&track, &arena.allocator);
            librespot_spotify_uri_write(&e.track_id, &track);
            if (spt_last_session_holds(&saved, buf_str(&track))) {
                spt_last_session_describe(&saved, buf_str(&track), &describe);
            }
        }
        platform_mutex_lock(&app->lock);
        describe.following = r->follow.following;
        // radio_started: the radio's own player started, so the one playing along stops at once
        const bool along = e.kind == librespot_player_playing && r->along.active;
        if (along) {
            spt_along_stopped(&r->along);
        }
        platform_mutex_unlock(&app->lock);
        if (along) {
            librespot_player_stop(r->along_player);
        }
        spt_play_report_handle(&r->report, &e, describe.context_uri);
        spt_history_handle(&r->history, &e, &describe);
        // where the session is, recorded (and waited for) before a quiet moment can hand the lease over
        struct spt_last_place place;
        if (spt_last_place_of(&e, r->place_state, &r->place_uri, &place)) {
            platform_mutex_lock(&app->lock);
            const bool ending = r->ending;
            platform_mutex_unlock(&app->lock);
            struct error err;
            if (!ending) {
                r->place_state = place.state;
                if (spt_last_session_record_place(app->host, &arena.allocator, &place, &err) != status_ok) {
                    spt_log(spt_log_warn, "The last session's place wasn't recorded: %s", error_text(&err).ptr);
                }
            }
        }
        bool quiet = false;
        if (spt_session_quiet_of(&e, &quiet)) {
            platform_mutex_lock(&app->lock);
            app->playing = !quiet;
            platform_mutex_unlock(&app->lock);
            struct app_msg m = {.kind = app_msg_quiet, .quiet = quiet};
            (void)platform_queue_send(app->control, &m);
        }
        if (e.kind == librespot_player_playing && spt_session_unheard(true, known, heard.len)) {
            app_pause(r, "No PC plays the session aloud");
        }
        alloc_arena_finish(&arena);
        librespot_player_event_drop(&e);
    }
}

// What a play-along step says, done to the player playing along.
static void app_along_do(struct app_run *r, const struct spt_along_do *d) {
    if (d->stop) {
        librespot_player_stop(r->along_player);
    }
    if (d->load) {
        struct librespot_spotify_uri track;
        struct error err;
        if (librespot_spotify_uri_read(d->track_uri, &track, &err) != status_ok) {
            spt_log(spt_log_warn, "Can't play along with %.*s: %s", (int)d->track_uri.len, d->track_uri.ptr,
                    error_text(&err).ptr);
            librespot_player_stop(r->along_player);
            spt_along_stopped(&r->along);
            return;
        }
        librespot_player_load(r->along_player, &track, d->play, d->position_ms);
        return;
    }
    if (d->seek) {
        librespot_player_seek(r->along_player, d->position_ms);
    }
    if (d->play) {
        librespot_player_play(r->along_player);
    }
    if (d->pause) {
        librespot_player_pause(r->along_player);
    }
}

// follow.rs's watch and play_along: each cluster Spotify pushes, followed, the radio's place moved on when Spotify
// plays inside it while the session follows, and the player playing along set to the followed device.
static void app_follow_run(void *arg) {
    struct app_run *r = arg;
    struct spt_session_app *app = r->app;
    struct librespot_dealer_item it;
    while (platform_queue_recv(r->cluster, &it)) {
        if (it.message != nullptr) {
            struct alloc_arena arena;
            alloc_arena_init(&arena, app->a);
            struct librespot_cluster_view v;
            bool plays = false;
            struct error err;
            if (librespot_cluster_read(it.message, &arena.allocator, &v, &plays, &err) != status_ok) {
                spt_log(spt_log_warn, "Failed to read Spotify's connect state: %s", error_text(&err).ptr);
            } else if (plays) {
                struct spt_rec_last_session saved;
                uint64_t version = 0;
                const bool have = spt_rec_last_session_get(app->host, &arena.allocator, STR(SPT_LAST_SESSION_KEY),
                                                           &saved, &version, &err) == status_ok &&
                                  version != 0;
                const int64_t now = platform_unix_ms();
                struct spt_last_place place;
                struct spt_along_do d;
                platform_mutex_lock(&app->lock);
                const bool record = spt_follow_handle(&r->follow, &v, buf_str(&app->device_name),
                                                      have ? &saved : nullptr, now, &place) &&
                                    !r->ending;
                if (record) {
                    place.current_uri = alloc_str(&arena.allocator, place.current_uri);
                }
                spt_along_step(&r->along, &r->follow, buf_str(&app->device_name), now, &d);
                if (d.load) {
                    d.track_uri = alloc_str(&arena.allocator, d.track_uri);
                }
                platform_mutex_unlock(&app->lock);
                if (record && spt_last_session_record_place(app->host, &arena.allocator, &place, &err) != status_ok) {
                    spt_log(spt_log_warn, "The radio's place wasn't moved on: %s", error_text(&err).ptr);
                }
                app_along_do(r, &d);
            }
            alloc_arena_finish(&arena);
        }
        librespot_dealer_message_free(it.message);
        librespot_dealer_request_free(it.request);
    }
}

static void app_spirc_run(void *arg) {
    struct app_run *r = arg;
    librespot_spirc_run(r->spirc);
}

static void app_volume_kept(void *ctx, uint16_t volume) {
    (void)ctx;
    // ix/save is this PC's, and the next holder may be another PC: where the volume goes is the hub's (the report)
    spt_log(spt_log_info, "The session's volume is %u", (unsigned)volume);
}

static void app_run_free(struct app_run *r) {
    if (r->cluster != nullptr) {
        platform_queue_close(r->cluster); // the dealer sends no more: the follow thread ends once it is empty
        if (r->follow_thread != nullptr) {
            platform_thread_join(r->follow_thread);
        }
        platform_queue_unref(r->cluster);
    }
    if (r->spirc != nullptr) {
        librespot_spirc_free(r->spirc);
    }
    if (r->along_player != nullptr) {
        librespot_player_free(r->along_player);
    }
    if (r->player != nullptr) {
        librespot_player_free(r->player); // closes the events' queue: their thread ends
    }
    if (r->events_thread != nullptr) {
        platform_thread_join(r->events_thread);
    }
    spt_history_stop(&r->history);
    if (r->events != nullptr) {
        platform_queue_unref(r->events);
    }
    if (r->spirc_events != nullptr) {
        platform_queue_unref(r->spirc_events);
    }
    if (r->dealer != nullptr) {
        librespot_dealer_free(r->dealer);
    }
    if (r->http != nullptr) {
        librespot_http_connected(r->http, nullptr, nullptr);
        librespot_http_stop(r->http);
    }
    if (r->session != nullptr) {
        librespot_session_close(r->session);
    }
    if (r->http != nullptr) {
        librespot_http_free(r->http);
    }
    spt_history_drop(&r->history);
    spt_play_report_drop(&r->report);
    spt_along_drop(&r->along);
    spt_follow_drop(&r->follow);
    buf_drop(&r->place_uri);
    buf_drop(&r->session_id);
    buf_drop(&r->device_id);
    ALLOC_DROP(r->app->a, r, 1);
}

// The last session, loaded into Spirc where the PC before left it (restore_session, at each lease taken): the same
// track and place, playing or paused as it was, and on to the next song when its own had played out.
static void app_resume(struct spt_session_app *app, struct app_run *r) {
    struct spt_rec_last_session saved;
    uint64_t version = 0;
    struct error err;
    if (spt_rec_last_session_get(app->host, app->a, STR(SPT_LAST_SESSION_KEY), &saved, &version, &err) != status_ok) {
        spt_log(spt_log_warn, "The last session couldn't be read, so nothing resumes: %s", error_text(&err).ptr);
        return;
    }
    struct librespot_load_request load;
    bool then_next = false;
    if (version != 0 && spt_last_session_resume(&saved, &load, &then_next)) {
        const str at = saved.has_current_uri ? saved.current_uri : STR("its start");
        spt_log(spt_log_info, "Resuming the last session at %.*s, %u ms, %s", (int)at.len, at.ptr, (unsigned)load.seek_to,
                then_next ? "on to the next song" : load.start_playing ? "playing" : "paused");
        r->place_state = saved.state;
        enum status st = librespot_spirc_command(r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_load,
                                                                                         .load = &load},
                                                 &err);
        if (st == status_ok && then_next) {
            st = librespot_spirc_command(r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_next}, &err);
        }
        if (st != status_ok) {
            spt_log(spt_log_warn, "The last session wasn't resumed: %s", error_text(&err).ptr);
        }
    }
    spt_rec_last_session_clear(app->a, &saved);
}

// lib.rs's start_app, session half, and new_connection: signed in, and playing as the Connect device.
STATUS static enum status app_run_start(struct spt_session_app *app, struct app_run **out, struct error *err) {
    struct allocator *a = app->a;
    struct app_run *r = ALLOC_ZEROED(a, struct app_run, 1);
    r->app = app;
    buf_init(&r->device_id, a);
    buf_init(&r->session_id, a);
    buf_init(&r->place_uri, a);
    spt_follow_init(&r->follow, a);
    spt_along_init(&r->along, a);
    app_random_hex(&r->device_id);
    app_random_hex(&r->session_id);
    spt_history_init(&r->history, a, app->host, buf_str(&app->release));
    r->post = (struct spt_play_report_post){.limit_ms = 10000, .a = a};
    spt_play_report_init(&r->report, a, buf_str(&r->device_id),
                         (struct spt_play_report_send){.ctx = &r->post, .send = spt_play_report_post});

    struct librespot_credentials stored, reusable;
    librespot_credentials_init(&stored, a);
    librespot_credentials_init(&reusable, a);
    struct secrets_value value;
    enum status result = secrets_read(spt_session_secret_credentials, &value, err);
    if (result == status_ok && value.text.len == 0) {
        error_set(err, "there are no stored credentials (spotify-player/credentials)");
        result = status_failed;
    }
    if (result == status_ok) {
        result = spt_credentials_read(buf_str(&value.text), &stored, err);
    }
    secrets_value_drop(&value);

    if (result == status_ok) {
        const struct librespot_http_config http = {.device_id = buf_str(&r->device_id),
                                                   .client_id = buf_str(&app->client_id),
                                                   .stand_in = app->config.http_stand_in};
        r->http = librespot_http_new(&http);
        // the access points apresolve gives, in its order, as connect_with_retry tries them
        struct buf hosts[3];
        struct librespot_access_point points[3] = {};
        size_t count = 0;
        for (size_t i = 0; i < 3; i++) {
            buf_init(&hosts[i], a);
        }
        for (; count < 3 && result == status_ok; count++) {
            result = librespot_apresolve(r->http, librespot_endpoint_accesspoint, &hosts[count], &points[count].port,
                                         err);
        }
        if (result == status_ok) {
            for (size_t i = 0; i < count; i++) {
                points[i].host = buf_str(&hosts[i]);
            }
            const struct librespot_session_config session = {.device_id = buf_str(&r->device_id),
                                                             .stand_in = app->config.ap_stand_in};
            result = librespot_session_connect(&session, points, count, &stored, &r->session, &reusable, err);
        }
        for (size_t i = 0; i < 3; i++) {
            buf_drop(&hosts[i]);
        }
    }
    if (result == status_ok) {
        // the new credentials kept in place of the ones given, as Cache::save_credentials keeps them
        struct buf json;
        buf_init(&json, a);
        spt_credentials_write(&reusable, &json);
        struct error why;
        if (secrets_write(spt_session_secret_credentials, buf_str(&json), 0, &why) != status_ok) {
            spt_log(spt_log_warn, "The session's new credentials weren't kept: %s", error_text(&why).ptr);
        }
        buf_drop(&json);
        struct buf token;
        buf_init(&token, a);
        result = librespot_client_token(r->http, &token, err);
        if (result == status_ok) {
            librespot_http_connected(r->http, r->session, &reusable);
            buf_clear(&token);
            result = librespot_login5_auth_token(r->http, &token, err);
        }
        buf_drop(&token);
    }
    librespot_credentials_drop(&reusable);
    librespot_credentials_drop(&stored);

    if (result == status_ok) {
        r->post.session = r->session;
        const struct librespot_dealer_config dealer = {.http = r->http, .stand_in = app->config.dealer_stand_in};
        r->dealer = librespot_dealer_new(&dealer);
        librespot_softmixer_init(&r->mixer);
        librespot_softmixer_set_volume(&r->mixer, app->config.initial_volume);
        const struct librespot_player_config player = {.session = r->session,
                                                       .http = r->http,
                                                       .bitrate = librespot_bitrate_320,
                                                       .mixer = &r->mixer,
                                                       .sink = spt_cast_server_sink(app->cast),
                                                       .a = a};
        r->player = librespot_player_new(&player);
        r->spirc_events = platform_queue_new(a, sizeof(struct librespot_player_event));
        r->events = platform_queue_new(a, sizeof(struct librespot_player_event));
        librespot_player_events(r->player, r->spirc_events);
        librespot_player_events(r->player, r->events);
        struct librespot_spirc_config spirc = {.connect = librespot_connect_config_default(),
                                               .http = r->http,
                                               .dealer = r->dealer,
                                               .session = r->session,
                                               .player = librespot_spirc_player_of(r->player),
                                               .player_events = r->spirc_events,
                                               .mixer = &r->mixer,
                                               .save_volume = {.ctx = app, .save = app_volume_kept},
                                               .device_id = buf_str(&r->device_id),
                                               .session_id = buf_str(&r->session_id),
                                               .client_id = buf_str(&app->client_id),
                                               .a = a};
        spirc.connect.name = buf_str(&app->device_name);
        spirc.connect.initial_volume = app->config.initial_volume;
        result = librespot_spirc_new(&spirc, &r->spirc, err);
    }
    if (result == status_ok) {
        app_resume(app, r); // queued for Spirc's loop, before the threads that read the place start
        // the player playing along with a followed device, into the same sink (only one of them plays at a time)
        const struct librespot_player_config along = {.session = r->session,
                                                      .http = r->http,
                                                      .bitrate = librespot_bitrate_320,
                                                      .mixer = &r->mixer,
                                                      .sink = spt_cast_server_sink(app->cast),
                                                      .a = a};
        r->along_player = librespot_player_new(&along);
        r->cluster = platform_queue_new(a, sizeof(struct librespot_dealer_item));
        result = librespot_dealer_listen_for(r->dealer, STR("hm://connect-state/v1/cluster"), r->cluster, 0, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_follow_run, r, 0, "spt session follow", &r->follow_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_events_run, r, 0, "spt session events", &r->events_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_spirc_run, r, 0, "spt session spirc", &r->spirc_thread, err);
    }
    if (result != status_ok) {
        app_run_free(r);
        return status_failed;
    }
    spt_log(spt_log_info, "The session plays here as %.*s", (int)buf_str(&app->device_name).len,
            buf_str(&app->device_name).ptr);
    *out = r;
    return status_ok;
}

// Stops at once: Spirc shut down (paused, disconnected, its state deleted), then everything let go.
static void app_run_stop(struct app_run *r) {
    platform_mutex_lock(&r->app->lock);
    r->ending = true;
    platform_mutex_unlock(&r->app->lock);
    struct error err;
    if (librespot_spirc_command(r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_shutdown}, &err) !=
        status_ok) {
        spt_log(spt_log_warn, "The session's Spirc didn't take its shutdown: %s", error_text(&err).ptr);
        librespot_session_shutdown(r->session); // its loop ends at its next event
        librespot_dealer_close(r->dealer);
    }
    platform_thread_join(r->spirc_thread);
    app_run_free(r);
    spt_log(spt_log_info, "The session stopped here");
}

static void app_release_on(void *ctx, struct house_node *node) {
    struct error *err = ctx;
    if (house_node_release(node, STR(SPT_SESSION_SERVICE), err) != status_ok) {
        spt_log(spt_log_warn, "The session's lease wasn't handed over: %s", error_text(err).ptr);
    }
}

static void app_act(struct spt_session_app *app, enum spt_session_act act) {
    struct error err;
    switch (act) {
    case spt_session_act_none:
        return;
    case spt_session_act_start:
        if (app_run_start(app, &app->run, &err) != status_ok) {
            app->run = nullptr;
            app->lease.running = false;
            spt_log(spt_log_error, "The session didn't start: %s", error_text(&err).ptr);
        } else {
            spt_cast_server_live(app->cast, true);
        }
        return;
    case spt_session_act_stop:
    case spt_session_act_hand:
        if (app->run != nullptr) {
            spt_cast_server_live(app->cast, false); // the PCs' streams end: they ask the next holder
            app_run_stop(app->run);
            app->run = nullptr;
        }
        if (act == spt_session_act_stop) {
            return;
        }
        break;
    case spt_session_act_release:
        break;
    }
    struct error why = {};
    if (house_host_call(app->host, app_release_on, &why, &err) != status_ok) {
        spt_log(spt_log_warn, "The session's lease wasn't handed over: %s", error_text(&err).ptr);
    }
}

static void app_control_run(void *arg) {
    struct spt_session_app *app = arg;
    struct app_msg m;
    while (platform_queue_recv(app->control, &m)) {
        switch (m.kind) {
        case app_msg_lease:
            app_act(app, spt_session_lease_told(&app->lease, &m.lease));
            break;
        case app_msg_quiet:
            if (app->run != nullptr) {
                app_act(app, spt_session_lease_quiet(&app->lease, m.quiet));
            }
            break;
        case app_msg_heard:
            if (app->run != nullptr) {
                platform_mutex_lock(&app->lock);
                bool unheard = spt_session_unheard(app->playing, app->heard_known, app->heard.len);
                platform_mutex_unlock(&app->lock);
                if (unheard) {
                    app_pause(app->run, "No PC plays the session aloud now");
                }
            }
            break;
        case app_msg_follow:
            if (app->run != nullptr) {
                platform_mutex_lock(&app->lock);
                spt_follow_start(&app->run->follow);
                platform_mutex_unlock(&app->lock);
                spt_log(spt_log_info, "The session follows Spotify, as a PC asked");
            }
            break;
        case app_msg_end:
            if (app->run != nullptr) {
                spt_cast_server_live(app->cast, false);
                app_run_stop(app->run);
                app->run = nullptr;
            }
            return;
        }
    }
}

struct app_place {
    const struct spt_session_app_config *config;
    enum status result;
    struct error err;
};

static void app_placed(void *ctx, const struct house_outcome *outcome) {
    (void)ctx;
    if (outcome->result != HOUSE_DONE) {
        spt_log(spt_log_warn, "The house didn't place the session: %.*s", (int)outcome->why.len, outcome->why.ptr);
    }
}

static void app_place_on(void *ctx, struct house_node *node) {
    struct app_place *p = ctx;
    const struct house_service service = {.name = STR(SPT_SESSION_SERVICE),
                                          .app = STR("spotify-player"),
                                          .prefer = p->config->prefer,
                                          .prefer_count = p->config->prefer_count,
                                          .never = p->config->never,
                                          .never_count = p->config->never_count,
                                          .quiet = true};
    p->result = house_node_place(node, &service, app_placed, nullptr, &p->err);
}

// The cast's PCs playing it aloud, as they change.
static void app_cast_heard(void *ctx, const str *pcs, size_t count) { spt_session_app_heard(ctx, pcs, count); }

// A PC asks the session to follow Spotify rather than drive it (`F`): a call to the lease's holder over the PCs'
// link, where screen/session.rs took it on the screen's port. Refused by a PC the session doesn't run on.
STATUS static enum status app_follow_asked(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    struct spt_session_app *app = ctx;
    if (!spt_cast_server_is_live(app->cast)) {
        error_set(err, "this PC doesn't hold the session");
        return status_failed;
    }
    spt_log(spt_log_info, "%.*s asks the session to follow Spotify", (int)q->from.len, q->from.ptr);
    struct app_msg m = {.kind = app_msg_follow};
    (void)platform_queue_send(app->control, &m);
    return status_ok;
}

STATUS enum status spt_session_app_start(const struct spt_session_app_config *config, struct spt_session_app **out,
                                         struct error *err) {
    struct house_host *host = house_pc_host(30000, err);
    if (host == nullptr) {
        return status_failed;
    }
    if (spt_history_declare(host, err) != status_ok) {
        return status_failed;
    }
    struct app_place place = {.config = config, .result = status_ok};
    if (house_host_call(host, app_place_on, &place, err) != status_ok) {
        return status_failed;
    }
    if (place.result != status_ok) {
        *err = place.err;
        return status_failed;
    }
    struct allocator *a = config->a;
    struct spt_session_app *app = ALLOC_ZEROED(a, struct spt_session_app, 1);
    app->a = a;
    app->config = *config;
    app->host = host;
    buf_init(&app->device_name, a);
    buf_put(&app->device_name, config->device_name);
    buf_init(&app->release, a);
    buf_put(&app->release, config->release);
    buf_init(&app->client_id, a);
    buf_put(&app->client_id, config->client_id);
    platform_mutex_init(&app->lock);
    alloc_arena_init(&app->heard_arena, a);
    strs_init(&app->heard, a);
    app->control = platform_queue_new(a, sizeof(struct app_msg));
    const struct spt_cast_server_config cast = {.a = a, .link = config->link, .heard = app_cast_heard, .ctx = app};
    if (spt_cast_server_start(&cast, &app->cast, err) != status_ok ||
        platform_thread_start(app_control_run, app, 0, "spt session", &app->control_thread, err) != status_ok ||
        house_pc_lease_watch(STR(SPT_SESSION_SERVICE), app_told, app, &app->watch, err) != status_ok) {
        if (app->control_thread != nullptr) {
            struct app_msg m = {.kind = app_msg_end};
            (void)platform_queue_send(app->control, &m);
            platform_thread_join(app->control_thread);
        }
        if (app->cast != nullptr) {
            spt_cast_server_end(app->cast);
        }
        platform_queue_unref(app->control);
        strs_drop(&app->heard);
        alloc_arena_finish(&app->heard_arena);
        platform_mutex_finish(&app->lock);
        buf_drop(&app->client_id);
        buf_drop(&app->release);
        buf_drop(&app->device_name);
        ALLOC_DROP(a, app, 1);
        return status_failed;
    }
    authclient_link_answer(config->link, STR(SPT_SESSION_FOLLOW_KIND), app_follow_asked, app);
    *out = app;
    return status_ok;
}

void spt_session_app_heard(struct spt_session_app *app, const str *pcs, size_t count) {
    platform_mutex_lock(&app->lock);
    app->heard_known = true;
    alloc_arena_finish(&app->heard_arena);
    app->heard.len = 0;
    for (size_t i = 0; i < count; i++) {
        strs_push(&app->heard, alloc_str(&app->heard_arena.allocator, pcs[i]));
    }
    platform_mutex_unlock(&app->lock);
    // listeners.rs: the last PC playing it aloud stopped: the control thread pauses a session that plays
    struct app_msg m = {.kind = app_msg_heard};
    (void)platform_queue_send(app->control, &m);
}

void spt_session_app_end(struct spt_session_app *app) {
    authclient_link_answer(app->config.link, STR(SPT_SESSION_FOLLOW_KIND), nullptr, nullptr);
    house_pc_lease_unwatch(app->watch);
    struct app_msg m = {.kind = app_msg_end};
    (void)platform_queue_send(app->control, &m);
    platform_thread_join(app->control_thread);
    spt_cast_server_end(app->cast);
    platform_queue_unref(app->control);
    strs_drop(&app->heard);
    alloc_arena_finish(&app->heard_arena);
    platform_mutex_finish(&app->lock);
    buf_drop(&app->client_id);
    buf_drop(&app->release);
    buf_drop(&app->device_name);
    ALLOC_DROP(app->a, app, 1);
}

STATUS enum status spt_session_follow_ask(struct authclient_link *link, str holder, struct error *err) {
    if (link == nullptr) {
        error_set(err, "this ix has no link to the PCs");
        return status_failed;
    }
    if (holder.len == 0) {
        error_set(err, "no PC holds the session");
        return status_failed;
    }
    struct authclient_link_call call = {.pc = holder, .kind = STR(SPT_SESSION_FOLLOW_KIND), .timeout_ms = 5000};
    return authclient_link_ask(link, &call, err);
}

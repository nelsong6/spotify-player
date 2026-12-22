// The session app on a job of the backend's (SES-1020's P12): spotify-player 0.25.8's streaming.rs (new_connection and
// its player events), with its start (lib.rs's start_app, session half) and listeners.rs's pause, as ix runs them: by the
// one PC the backend gives the job to, in ix.exe, in place of spt-session's slots, handover.rs and release.rs.
//
// Threads: the job's (spt_session_app_run: it says start and stop, and waits for neither longer than it may), the app's
// control thread (the session started, stopped and let go), Spirc's (librespot_spirc_run), and the player events' thread
// (the plays reported and recorded, where the session is recorded). Nothing polls.
//
// The last session (last_session.c) follows the job as a record: the PC the session runs on records where its player is
// as each play, pause, seek and song's end is told, and as the session stops; the PC that is given the job next loads it
// into Spirc, at the same track and place, playing or paused as it was. What the stop's own pause says is not recorded,
// so the place and the state stay those it was stopped in.
//
// Asked for the job, the session goes on until its song is over or paused (not_yet.c), and a release waits for that too.
// Once stopped it ends within HOUSE_BACKEND_JOB_END_MS, a song's end or not. The music stops first; what is still
// asked of the database or of Spotify by then is cut short, and what the app then has left to let go, it lets go of with
// nothing playing and nothing more written.
//
// Following Spotify (follow.c): the cluster Spotify pushes to the dealer is read by a thread of its own, which
// follows it as follow.rs does, moves the radio's place on when Spotify plays inside it while followed, and sets a
// second player playing along with a followed device, into the same sink; the radio's own player starting stops it.
//
// Not here yet (the P12b report's "What P13 needs"): the session's Web API calls (rspotify's PKCE client),
// keeper.rs's kept playlists, and the volume kept (save_volume).
#include "session_app.h"

#include "asks.h"
#include "base/codec.h"
#include "brought.h"
#include "follow.h"
#include "history.h"
#include "last_session.h"
#include "not_yet.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "play_report.h"
#include "utils.h"

#include <house_backend_pc.h>
#include <secrets/declare.h>

DECL_DESCRIBE(spt_stored_credentials, SPT_STORED_CREDENTIALS_FIELDS);

// The stored credentials, kept by the session app (ix/secrets' list: spotify-player/credentials).
#define SPT_SESSION_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(spt_session, "spotify-player", SPT_SESSION_SECRETS);

// --- What a player event says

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

// How long the session has to stop of itself before what it waits for is cut short, and how long the job's run waits in
// all: within HOUSE_BACKEND_JOB_END_MS.
enum : uint64_t { APP_STOP_MS = 700, APP_END_MS = 900 };
static_assert(APP_STOP_MS < APP_END_MS && APP_END_MS < HOUSE_BACKEND_JOB_END_MS);
// A start that a stop found before it could play is waited for by nobody: it is cut, and lets go of itself unplayed
// (app_sure).
// A session that didn't start is tried again after a second, doubling to a minute.
enum : uint64_t { APP_AGAIN_FIRST_MS = 1000, APP_AGAIN_MAX_MS = 60000 };

enum app_msg_kind : uint8_t {
    app_msg_start,
    app_msg_stop,
    app_msg_heard,
    app_msg_end,
};

struct app_msg {
    enum app_msg_kind kind;
    uint64_t turn; // start and stop: whose
};

// One session, from its start to its stop.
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
    struct retry_stop *asks; // stopped to cut short what it asks of the database
    // Where the session is, as last recorded, under the app's lock: its item in place_uri, and when that was; the state
    // before anything was recorded is the one it resumed in.
    struct spt_last_place place;
    struct buf place_uri;
    uint64_t place_ms;
    bool placed;
    bool ending; // under the app's lock: the run is stopping, so nothing more is recorded but where it stops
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
    struct platform_queue *control;
    struct platform_thread *control_thread;
    struct app_run *run; // the control thread's
    struct platform_mutex lock; // guards what follows
    // The job's turns, each a start and a stop: the one that is to run (0: none), the last there was, the last whose start
    // came to an end, and whether it runs, and the last whose stop did; and the last that may have played (app_sure).
    uint64_t want, turn, started, stopped, sure;
    bool runs;
    bool over; // ix ends
    struct retry_ready *told; // as those change
    // What a stop cuts short of the session's, from its start until it is let go.
    struct librespot_http *cut_http;
    struct retry_stop *cut_asks;
    struct app_run *cut_run; // once it plays, until its Spirc has ended
    struct spt_not_yet not_yet; // whether a song plays that a stop would cut; its own lock
    uint64_t moved;             // how often that changed
    // Who plays it aloud (the PCs' names, set from any thread), and whether the session plays.
    bool playing;
    bool heard_known;
    struct strs heard;
    struct alloc_arena heard_arena;
};

// 16 random bytes in hex: a fresh device id each start, as today (a move is a device change in Spotify's eyes).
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

// What the players do changed: the job's run looks at not_yet again.
static void app_moved(struct spt_session_app *app) {
    platform_mutex_lock(&app->lock);
    app->moved++;
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told);
}

// Where the session is, under the app's lock.
static void app_placed(struct app_run *r, const struct spt_last_place *place) {
    buf_clear(&r->place_uri);
    buf_put(&r->place_uri, place->current_uri);
    r->place = *place;
    r->place.current_uri = buf_str(&r->place_uri);
    r->place_ms = platform_timer_ms();
    r->placed = true;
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
        bool found = false;
        struct error why;
        if (spt_last_session_read(&arena.allocator, &saved, &found, r->asks, &why) == status_ok && found) {
            struct buf track;
            buf_init(&track, &arena.allocator);
            librespot_spotify_uri_write(&e.track_id, &track);
            if (spt_last_session_holds(&saved, buf_str(&track))) {
                spt_last_session_describe(&saved, buf_str(&track), &describe);
            }
        }
        platform_mutex_lock(&app->lock);
        describe.following = r->follow.following;
        const enum spt_rec_session_state was = r->place.state;
        // radio_started: the radio's own player started, so the one playing along stops at once
        const bool along = e.kind == librespot_player_playing && r->along.active;
        if (along) {
            spt_along_stopped(&r->along);
        }
        platform_mutex_unlock(&app->lock);
        spt_not_yet_event(&app->not_yet, &e, platform_timer_ms());
        if (along) {
            librespot_player_stop(r->along_player);
            spt_not_yet_along(&app->not_yet, false, platform_timer_ms());
        }
        app_moved(app);
        spt_play_report_handle(&r->report, &e, describe.context_uri);
        spt_history_handle(&r->history, &e, &describe);
        struct spt_last_place place;
        struct buf uri;
        buf_init(&uri, &arena.allocator);
        if (spt_last_place_of(&e, was, &uri, &place)) {
            platform_mutex_lock(&app->lock);
            const bool ending = r->ending;
            if (!ending) {
                app_placed(r, &place);
            }
            platform_mutex_unlock(&app->lock);
            struct error err;
            if (!ending && spt_last_session_record_place(&place, r->asks, &err) != status_ok) {
                spt_log(spt_log_warn, "The last session's place wasn't recorded: %s", error_text(&err).ptr);
            }
        }
        bool quiet = false;
        if (spt_session_quiet_of(&e, &quiet)) {
            platform_mutex_lock(&app->lock);
            app->playing = !quiet;
            platform_mutex_unlock(&app->lock);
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
    struct spt_not_yet *n = &r->app->not_yet;
    if (d->stop) {
        librespot_player_stop(r->along_player);
        spt_not_yet_along(n, false, platform_timer_ms());
    }
    if (d->load) {
        struct librespot_spotify_uri track;
        struct error err;
        if (librespot_spotify_uri_read(d->track_uri, &track, &err) != status_ok) {
            spt_log(spt_log_warn, "Can't play along with %.*s: %s", (int)d->track_uri.len, d->track_uri.ptr,
                    error_text(&err).ptr);
            librespot_player_stop(r->along_player);
            spt_along_stopped(&r->along);
            spt_not_yet_along(n, false, platform_timer_ms());
            return;
        }
        librespot_player_load(r->along_player, &track, d->play, d->position_ms);
        spt_not_yet_along_loads(n, d->play, platform_timer_ms());
        return;
    }
    if (d->seek) {
        librespot_player_seek(r->along_player, d->position_ms);
    }
    if (d->play) {
        librespot_player_play(r->along_player);
        spt_not_yet_along(n, true, platform_timer_ms());
    }
    if (d->pause) {
        librespot_player_pause(r->along_player);
        spt_not_yet_along(n, false, platform_timer_ms());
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
                bool have = false;
                if (spt_last_session_read(&arena.allocator, &saved, &have, r->asks, &err) != status_ok) {
                    have = false;
                }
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
                if (record && spt_last_session_record_place(&place, r->asks, &err) != status_ok) {
                    spt_log(spt_log_warn, "The radio's place wasn't moved on: %s", error_text(&err).ptr);
                }
                app_along_do(r, &d);
                app_moved(app);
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
    platform_mutex_lock(&r->app->lock);
    r->app->cut_run = nullptr;
    r->app->playing = false;
    platform_mutex_unlock(&r->app->lock);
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
    platform_mutex_lock(&r->app->lock); // nothing is left to cut short
    r->app->cut_http = nullptr;
    r->app->cut_asks = nullptr;
    platform_mutex_unlock(&r->app->lock);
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
    retry_stop_free(r->asks);
    ALLOC_DROP(r->app->a, r, 1);
}

// The last session, loaded into Spirc where the PC before left it (restore_session, at each start): the same
// track and place, playing or paused as it was, and on to the next song when its own had played out.
static void app_resume(struct spt_session_app *app, struct app_run *r) {
    struct spt_rec_last_session saved;
    bool found = false;
    struct error err;
    if (spt_last_session_read(app->a, &saved, &found, r->asks, &err) != status_ok) {
        spt_log(spt_log_warn, "The last session couldn't be read, so nothing resumes: %s", error_text(&err).ptr);
        return;
    }
    struct librespot_load_request load;
    bool then_next = false;
    if (found && spt_last_session_resume(&saved, &load, &then_next)) {
        const str at = saved.has_current_uri ? saved.current_uri : STR("its start");
        spt_log(spt_log_info, "Resuming the last session at %.*s, %u ms, %s", (int)at.len, at.ptr, (unsigned)load.seek_to,
                then_next ? "on to the next song" : load.start_playing ? "playing" : "paused");
        platform_mutex_lock(&app->lock);
        r->place.state = saved.state;
        platform_mutex_unlock(&app->lock);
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
    lang_clear(app->a, &spt_rec_last_session_desc, &saved);
}

// Whether the session is still to run for turn; fails when it isn't.
STATUS static enum status app_wanted(struct spt_session_app *app, uint64_t turn, struct error *err) {
    platform_mutex_lock(&app->lock);
    const bool wanted = app->want == turn;
    platform_mutex_unlock(&app->lock);
    if (!wanted) {
        error_set(err, "it was stopped while it started");
    }
    return wanted ? status_ok : status_failed;
}

// The last look before it may play: from here a stop has something to stop, and waits for it.
STATUS static enum status app_sure(struct spt_session_app *app, uint64_t turn, struct error *err) {
    platform_mutex_lock(&app->lock);
    if (app->want == turn) {
        app->sure = turn;
    }
    platform_mutex_unlock(&app->lock);
    return app_wanted(app, turn, err);
}

// lib.rs's start_app, session half, and new_connection: signed in, and playing as the Connect device. A stop meanwhile
// cuts its calls to Spotify short, but the login to the access point, which takes as long as it takes.
STATUS static enum status app_run_start(struct spt_session_app *app, uint64_t turn, struct app_run **out,
                                        struct error *err) {
    if (!spt_brought_is()) {
        error_set(err, "the plays from before aren't in spotify-player's database yet");
        return status_failed;
    }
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
    r->asks = retry_stop_new();
    spt_history_init(&r->history, a, r->asks, buf_str(&app->release));
    r->post = (struct spt_play_report_post){.limit_ms = 10000, .a = a};
    spt_play_report_init(&r->report, a, buf_str(&r->device_id),
                         (struct spt_play_report_send){.ctx = &r->post, .send = spt_play_report_post});

    if (app->config.sink.write == nullptr) {
        error_set(err, "the session has nowhere to play: no sink for its PCM (the cast's, P13)");
        app_run_free(r);
        return status_failed;
    }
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
        platform_mutex_lock(&app->lock);
        app->cut_http = r->http;
        app->cut_asks = r->asks;
        platform_mutex_unlock(&app->lock);
        result = app_wanted(app, turn, err); // looked at once a stop would cut it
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
            result = app_wanted(app, turn, err);
        }
        if (result == status_ok) {
            for (size_t i = 0; i < count; i++) {
                points[i].host = buf_str(&hosts[i]);
            }
            const struct librespot_session_config session = {.device_id = buf_str(&r->device_id),
                                                             .stand_in = app->config.ap_stand_in,
                                                             .stop = r->asks};
            result = librespot_session_connect(&session, points, count, &stored, &r->session, &reusable, err);
        }
        for (size_t i = 0; i < 3; i++) {
            buf_drop(&hosts[i]);
        }
    }
    if (result == status_ok) {
        result = app_wanted(app, turn, err);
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
                                                       .sink = app->config.sink,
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
        result = app_sure(app, turn, err);
    }
    if (result == status_ok) {
        app_resume(app, r); // queued for Spirc's loop, before the threads that read the place start
        // the player playing along with a followed device, into the same sink (only one of them plays at a time)
        const struct librespot_player_config along = {.session = r->session,
                                                      .http = r->http,
                                                      .bitrate = librespot_bitrate_320,
                                                      .mixer = &r->mixer,
                                                      .sink = app->config.sink,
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
    platform_mutex_lock(&app->lock);
    app->cut_run = r;
    platform_mutex_unlock(&app->lock);
    *out = r;
    return status_ok;
}

// Stops at once: the music, then where it was recorded while Spirc shuts down (disconnected, its state deleted), then
// everything let go.
static void app_run_stop(struct app_run *r) {
    struct spt_session_app *app = r->app;
    struct buf uri;
    buf_init(&uri, app->a);
    platform_mutex_lock(&app->lock);
    r->ending = true;
    // One that paused or played out was recorded as it did.
    const bool place = r->placed && r->place.state == spt_rec_session_playing;
    struct spt_last_place at = spt_last_place_later(&r->place, platform_timer_ms() - r->place_ms);
    buf_put(&uri, at.current_uri);
    at.current_uri = buf_str(&uri);
    const bool along = r->along.active;
    spt_along_stopped(&r->along);
    platform_mutex_unlock(&app->lock);
    if (place) {
        librespot_player_pause(r->player);
    }
    if (along) {
        librespot_player_stop(r->along_player);
    }
    struct error err;
    if (librespot_spirc_command(r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_shutdown}, &err) !=
        status_ok) {
        spt_log(spt_log_warn, "The session's Spirc didn't take its shutdown: %s", error_text(&err).ptr);
        librespot_session_shutdown(r->session); // its loop ends at its next event
        librespot_dealer_close(r->dealer);
    }
    if (place && spt_last_session_record_place(&at, r->asks, &err) != status_ok) {
        spt_log(spt_log_warn, "Where the session stopped wasn't recorded: %s", error_text(&err).ptr);
    }
    buf_drop(&uri);
    platform_thread_join(r->spirc_thread);
    app_run_free(r);
    spt_log(spt_log_info, "The session stopped here");
}

// The control thread's: turn's session started, unless its stop came first.
static void app_start(struct spt_session_app *app, uint64_t turn) {
    struct error err;
    enum status st = app_wanted(app, turn, &err);
    const bool wanted = st == status_ok;
    if (wanted) {
        st = app_run_start(app, turn, &app->run, &err);
    }
    if (st != status_ok) {
        app->run = nullptr;
    }
    if (wanted && st != status_ok) {
        spt_log(spt_log_error, "The session didn't start: %s", error_text(&err).ptr);
    }
    platform_mutex_lock(&app->lock);
    app->started = turn;
    app->runs = st == status_ok;
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told);
}

static void app_stop(struct spt_session_app *app, uint64_t turn) {
    if (app->run != nullptr) {
        app_run_stop(app->run);
        app->run = nullptr;
    }
    platform_mutex_lock(&app->lock);
    app->stopped = turn;
    app->runs = false;
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told);
}

static void app_control_run(void *arg) {
    struct spt_session_app *app = arg;
    struct app_msg m;
    while (platform_queue_recv(app->control, &m)) {
        switch (m.kind) {
        case app_msg_start:
            app_start(app, m.turn);
            break;
        case app_msg_stop:
            app_stop(app, m.turn);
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
        case app_msg_end:
            return;
        }
    }
}

// --- The job

// One turn of the job, as its waits look at it.
struct app_turn {
    struct spt_session_app *app;
    uint64_t turn;
};

static bool app_turn_started(void *ctx) {
    const struct app_turn *t = ctx;
    platform_mutex_lock(&t->app->lock);
    const bool is = t->app->started == t->turn || t->app->over;
    platform_mutex_unlock(&t->app->lock);
    return is;
}

static bool app_turn_stopped(void *ctx) {
    const struct app_turn *t = ctx;
    platform_mutex_lock(&t->app->lock);
    const bool is = t->app->stopped == t->turn;
    platform_mutex_unlock(&t->app->lock);
    return is;
}

static bool app_over(void *ctx) {
    struct spt_session_app *app = ctx;
    platform_mutex_lock(&app->lock);
    const bool is = app->over;
    platform_mutex_unlock(&app->lock);
    return is;
}

static void app_cut(struct spt_session_app *app) {
    platform_mutex_lock(&app->lock);
    if (app->cut_asks != nullptr) {
        retry_stop_now(app->cut_asks);
        librespot_http_stop(app->cut_http);
    }
    if (app->cut_run != nullptr) {
        // a Spirc that hasn't had its connection takes no shutdown: its session ended, any order ends its loop
        struct error err;
        librespot_session_shutdown(app->cut_run->session);
        (void)librespot_spirc_command(app->cut_run->spirc,
                                      &(struct librespot_spirc_order){.kind = librespot_spirc_pause}, &err);
    }
    platform_mutex_unlock(&app->lock);
}

// Ends the turn that runs, waiting APP_END_MS at most, or (job) not at all for a start that will never play. A start under
// way is cut short at once. Whether it had ended by then.
static bool app_turn_end(struct app_turn *t, bool job) {
    struct spt_session_app *app = t->app;
    const uint64_t from = platform_timer_ms();
    platform_mutex_lock(&app->lock);
    app->want = 0;
    const bool starting = app->started != t->turn;
    const bool never = starting && app->sure != t->turn;
    platform_mutex_unlock(&app->lock);
    if (starting) {
        app_cut(app);
    }
    (void)platform_queue_send(app->control, &(struct app_msg){.kind = app_msg_stop, .turn = t->turn});
    if (never && job) {
        return false;
    }
    const str what = STR("the music session's stop");
    struct error err;
    if (retry_ready_wait_until(app->told, what, from + APP_STOP_MS, nullptr, app_turn_stopped, t, &err) == status_ok) {
        return true;
    }
    app_cut(app);
    if (retry_ready_wait_until(app->told, what, from + APP_END_MS, nullptr, app_turn_stopped, t, &err) != status_ok) {
        spt_log(spt_log_warn, "The session plays here no more, but isn't let go of yet: %s", error_text(&err).ptr);
        return false;
    }
    return true;
}

// As the session's run waits for its end: what its players do.
struct app_look {
    struct spt_session_app *app;
    uint64_t seen;
};

static bool app_looks(void *ctx) {
    const struct app_look *l = ctx;
    platform_mutex_lock(&l->app->lock);
    const bool is = l->app->over || l->app->moved != l->seen;
    platform_mutex_unlock(&l->app->lock);
    return is;
}

// The session runs, until stop or ix's end; meanwhile its World is told as a song plays that a restart would take.
static void app_plays(struct spt_session_app *app, struct retry_stop *stop) {
    struct app_look l = {.app = app};
    while (!retry_stopped(stop) && !app_over(app)) {
        platform_mutex_lock(&app->lock);
        l.seen = app->moved;
        platform_mutex_unlock(&app->lock);
        const uint64_t next = spt_not_yet_tell(&app->not_yet, platform_timer_ms());
        struct error ended; // looked at again above
        (void)retry_ready_wait_until(app->told, STR("the end of the music session"), next, stop, app_looks, &l, &ended);
    }
}

bool spt_session_app_may_end(void *ctx, uint64_t asked_ms) {
    struct spt_session_app *app = ctx;
    return spt_not_yet_may_end(&app->not_yet, asked_ms);
}

void spt_session_app_run(void *ctx, struct retry_stop *stop) {
    struct spt_session_app *app = ctx;
    struct retry_pace pace = {.first_ms = APP_AGAIN_FIRST_MS, .max_ms = APP_AGAIN_MAX_MS};
    struct error ended; // a wait that a stop or its time ended: looked at again below
    while (!retry_stopped(stop)) {
        struct app_turn t = {.app = app};
        platform_mutex_lock(&app->lock);
        if (app->over) {
            platform_mutex_unlock(&app->lock);
            return;
        }
        t.turn = app->want = ++app->turn;
        platform_mutex_unlock(&app->lock);
        (void)platform_queue_send(app->control, &(struct app_msg){.kind = app_msg_start, .turn = t.turn});
        (void)retry_ready_wait(app->told, STR("the music session's start"), retry_no_limit, stop, app_turn_started, &t,
                               &ended);
        platform_mutex_lock(&app->lock);
        const bool failed = app->started == t.turn && !app->runs;
        platform_mutex_unlock(&app->lock);
        if (failed) {
            retry_pace_failed(&pace);
            (void)retry_ready_wait_until(app->told, STR("the music session's next try"), pace.at_ms, stop, app_over,
                                         app, &ended);
            continue;
        }
        app_plays(app, stop);
        (void)app_turn_end(&t, true);
        spt_not_yet_over(&app->not_yet, platform_timer_ms());
        (void)spt_not_yet_tell(&app->not_yet, platform_timer_ms());
    }
}

enum status spt_session_app_new(const struct spt_session_app_config *config, struct spt_session_app **out,
                                struct error *err) {
    struct allocator *kept = alloc_process();
    struct spt_session_app *app = ALLOC_ZEROED(kept, struct spt_session_app, 1);
    app->a = config->a;
    app->config = *config;
    buf_init(&app->device_name, kept);
    buf_put(&app->device_name, config->device_name);
    buf_init(&app->release, kept);
    buf_put(&app->release, config->release);
    buf_init(&app->client_id, kept);
    buf_put(&app->client_id, config->client_id);
    platform_mutex_init(&app->lock);
    spt_not_yet_init(&app->not_yet, config->world);
    alloc_arena_init(&app->heard_arena, kept);
    strs_init(&app->heard, kept);
    app->told = retry_ready_new_on(kept);
    app->control = platform_queue_new(kept, sizeof(struct app_msg));
    *out = app;
    return platform_thread_start(app_control_run, app, 0, "spt session", &app->control_thread, err);
}

enum status spt_session_app_start(const struct spt_session_app_config *config, struct spt_session_app **out,
                                  struct error *err) {
    if (spt_session_app_new(config, out, err) != status_ok) {
        return status_failed;
    }
    const struct house_backend_job job = {
        .name = HOUSE_BACKEND_JOB_SPOTIFY, .run = spt_session_app_run, .may_end = spt_session_app_may_end, .ctx = *out};
    return house_backend_pc_job(&job, err);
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
    platform_mutex_lock(&app->lock);
    app->over = true;
    struct app_turn t = {.app = app, .turn = app->turn};
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told); // the job's run, if there is one, ends its turn
    const bool stopped = t.turn == 0 || app_turn_end(&t, false);
    (void)platform_queue_send(app->control, &(struct app_msg){.kind = app_msg_end});
    if (stopped) {
        platform_thread_join(app->control_thread);
    } else {
        platform_thread_detach(app->control_thread); // it ends with ix: a login that nothing cuts short
    }
}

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
// The relay and the shared screen (relay_serve.c, screen_serve.c, P13) are served the same way; what the PCs are shown
// of the playback is made here from the player's events (session_shown.c), by a thread of its own.
//
// A session that didn't start, or whose connection ended, starts again while the lease is kept, 1 s later and then
// twice as long each time, a minute at most (ix/retry's pace).
//
// Once the playback runs out, the next radio (radio_next.c), by a thread of its own: 3 s after a song's end with
// nothing playing, or as a session handed over between songs turns out to have had no next one.
//
// The kept playlists (keeper.c) are looked at as the session starts and every ten minutes, by a thread of its own.
#include "session_app.h"

#include "base/codec.h"
#include "cast_serve.h"
#include "follow.h"
#include "history.h"
#include "last_session.h"
#include "house.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "problem.h"
#include "radio_next.h"
#include "play_report.h"
#include "relay_serve.h"
#include "relay_spotify.h"
#include "screen_serve.h"
#include "screen_wire.h"
#include "session_shown.h"
#include "utils.h"
#include "web_session.h"

#include <secrets/declare.h>

DECL_DESCRIBE(spt_stored_credentials, SPT_STORED_CREDENTIALS_FIELDS);

// The stored credentials, kept by the session app (ix/secrets' list: spotify-player/credentials).
#define SPT_SESSION_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(spt_session, "spotify-player", SPT_SESSION_SECRETS);

// auth.rs's SPOTIFY_CLIENT_ID, which the session is as config.rs's session_config has it: Spotify's desktop client,
// whose stored credentials these are. The account's own app's id is for the Web API alone.
#define APP_SESSION_CLIENT_ID "65b708073fc0480ea92a077233ca87bd"

// The shared screen's record (spotify-player.screen): the one there is.
#define APP_SCREEN_KEY "shared"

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

bool spt_session_lease_waits(const struct spt_session_lease *l) { return l->holds && !l->running && !l->handing; }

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
    app_msg_resume,
    app_msg_over,
    app_msg_end,
};

// What a PC asks the session, answered by the control thread: the asker waits on done for how it went.
struct app_ask {
    struct platform_queue *done; // enum status
    struct error *err;
};

struct app_msg {
    enum app_msg_kind kind;
    struct house_pc_lease lease; // its holder not kept
    bool quiet;
    struct app_ask *ask; // app_msg_resume's, the asker's, who waits
    uint64_t run;        // app_msg_over's: which run's connection ended (app_run.number)
};

// One session, from the lease's start to its stop.
struct app_run {
    struct spt_session_app *app;
    uint64_t number;     // one more than the run's before
    uint64_t started_ms; // platform_timer_ms
    struct buf device_id, session_id;
    struct librespot_http *http;
    struct retry_stop *stop; // ends what waits on its behalf: a request's turn, a rate limit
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
    // What the PCs are shown (session_shown.h): the player's own state, under the app's lock, how many times what they
    // are shown has changed, and the thread that makes it anew, told by shown_ready.
    struct spt_shown shown;
    uint64_t shown_changes;
    bool shown_ending;
    struct retry_ready *shown_ready;
    struct platform_thread *shown_thread;
    // The songs that ended, for the thread that goes on to the next radio when nothing follows one; and whether the
    // song resumed had played out (under the app's lock): then a stop, not a song's end, says nothing follows it.
    struct platform_queue *ended;
    struct platform_thread *next_thread;
    struct platform_thread *keeper_thread;
    bool resumed_ended;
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
    struct app_run *starting;       // the run being started, for app_start_stop: under the lock, as over is
    bool over;                      // the app ends: nothing starts any more
    // A session that didn't start, or whose connection ended while the lease is still this PC's, starts again at this
    // pace, for as long as the lease lasts: the control thread's. A run that lasted starts the pace afresh.
    struct retry_pace again;
    uint64_t runs;
    // Who plays it aloud (the PCs' names, set from any thread), and whether the session plays.
    struct platform_mutex lock, problems_lock;
    bool playing;
    bool heard_known;
    struct strs heard;
    struct alloc_arena heard_arena;
    // The cast, served to the PCs over their link while the session runs here (cast_serve.h).
    struct spt_cast_server *cast;
    // The shared screen, served to the PCs the same way (screen_serve.h).
    struct spt_screen_server *screen;
    // The relay's requests, answered while the session runs here (relay_serve.h). web is the run they go on, nullptr
    // while none runs, and web_calls how many are on it: both under the lock, web_idle told as one ends.
    // Every request, the session's own and the PCs', goes through the one budget, which outlasts a run.
    struct spt_budget *budget;
    struct spt_relay_hooks relay;
    struct app_run *web;
    size_t web_calls;
    struct retry_ready *web_idle;
};

// The run being started tries no more, from any thread: the lease has gone, or the app ends. Without it a PC whose
// network is down would hold up its ix's end, or the lease's next holder's turn, by the minutes the tries take.
static void app_start_stop(struct spt_session_app *app, bool over) {
    platform_mutex_lock(&app->lock);
    if (over) app->over = true;
    if (app->starting != nullptr) {
        retry_stop_now(app->starting->stop);
        if (app->starting->http != nullptr) librespot_http_stop(app->starting->http);
    }
    platform_mutex_unlock(&app->lock);
}

static void app_told(void *ctx, struct house_node *node, str service, const struct house_pc_lease *now) {
    (void)node;
    (void)service;
    struct spt_session_app *app = ctx;
    struct app_msg m = {.kind = app_msg_lease, .lease = *now};
    m.lease.holder = STR("");
    (void)platform_queue_send(app->control, &m);
    if (!now->holds) app_start_stop(app, false);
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

// --- What the PCs are shown of the playback (screen/session.rs's snapshot), made anew at each change

// With the app's lock not held.
static void app_shown_changed(struct app_run *r) {
    platform_mutex_lock(&r->app->lock);
    r->shown_changes++;
    platform_mutex_unlock(&r->app->lock);
    retry_ready_tell(r->shown_ready);
}

// A song played out, or the one resumed already had and nothing came after it: the next radio's thread looks whether
// something plays after it (continue_after_end).
static void app_ended(struct app_run *r, const struct librespot_player_event *e) {
    platform_mutex_lock(&r->app->lock);
    const bool stopped = e->kind == librespot_player_stopped && r->resumed_ended;
    if (stopped || e->kind == librespot_player_playing) r->resumed_ended = false;
    platform_mutex_unlock(&r->app->lock);
    if (stopped || e->kind == librespot_player_end_of_track) (void)platform_queue_send(r->ended, &e->track_id);
}

// The player's events, as streaming.rs's player_event_task takes them.
static void app_events_run(void *arg) {
    struct app_run *r = arg;
    struct spt_session_app *app = r->app;
    struct librespot_player_event e;
    while (platform_queue_recv(r->events, &e)) {
        // how far a song that stops as it plays had come: the player's own word for it doesn't say
        const int64_t now = platform_unix_ms();
        platform_mutex_lock(&app->lock);
        const bool cut = e.kind == librespot_player_stopped && r->shown.is_playing &&
                         r->place_state == spt_rec_session_playing;
        const int64_t cut_at = cut ? r->shown.position_ms + (now - r->shown.at_ms) : 0;
        const bool shown = spt_shown_told(&r->shown, &e, now);
        platform_mutex_unlock(&app->lock);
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
        struct spt_last_place place = {
            .state = r->place_state, .progress_ms = cut_at, .current_uri = buf_str(&r->place_uri)};
        if (spt_last_place_of(&e, r->place_state, &r->place_uri, &place) || (cut && r->place_uri.len > 0)) {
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
        if (e.kind == librespot_player_playing) spt_session_problem_clear(spt_problem_radio_stopped);
        app_ended(r, &e);
        if (shown) app_shown_changed(r); // once the last session's place is recorded: where it left off is read there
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
                app_shown_changed(r);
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
    // a shutdown the control thread asked for, which it is past, or the connection's own end
    struct app_msg m = {.kind = app_msg_over, .run = r->number};
    (void)platform_queue_send(r->app->control, &m);
}

static void app_volume_kept(void *ctx, uint16_t volume) {
    (void)ctx;
    // ix/save is this PC's, and the next holder may be another PC: where the volume goes is the hub's (the report)
    spt_log(spt_log_info, "The session's volume is %u", (unsigned)volume);
}

static bool app_web_idle(void *ctx) {
    struct spt_session_app *app = ctx;
    platform_mutex_lock(&app->lock);
    const bool idle = app->web_calls == 0;
    platform_mutex_unlock(&app->lock);
    return idle;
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
    retry_stop_now(r->stop);
    if (r->ended != nullptr) platform_queue_close(r->ended); // the events, its sender, have ended
    if (r->http != nullptr) {
        librespot_http_connected(r->http, nullptr, nullptr);
        librespot_http_stop(r->http);
        platform_mutex_lock(&r->app->lock);
        r->shown_ending = true;
        platform_mutex_unlock(&r->app->lock);
        retry_ready_tell(r->shown_ready);
        if (r->shown_thread != nullptr) {
            platform_thread_join(r->shown_thread);
        }
        if (r->session != nullptr) {
            librespot_session_shutdown(r->session); // and what waits on the session's own connection
        }
        if (r->next_thread != nullptr) {
            platform_thread_join(r->next_thread);
        }
        if (r->keeper_thread != nullptr) {
            platform_thread_join(r->keeper_thread);
        }
        // the relay's calls on both, ended by that, are out of them before they are freed
        struct error waited;
        while (retry_ready_wait(r->app->web_idle, STR("the relay's calls to end"), 10000, nullptr, app_web_idle,
                                r->app, &waited) != status_ok) {
            spt_log(spt_log_warn, "%s", waited.text);
        }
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
    spt_shown_drop(&r->shown);
    retry_ready_free(r->shown_ready);
    if (r->ended != nullptr) platform_queue_unref(r->ended);
    retry_stop_free(r->stop);
    buf_drop(&r->place_uri);
    buf_drop(&r->session_id);
    buf_drop(&r->device_id);
    ALLOC_DROP(r->app->a, r, 1);
}

// What the run's Web API requests go through.
static struct spt_web_session app_web(const struct app_run *r) {
    return (struct spt_web_session){
        .http = r->http, .client_id = buf_str(&r->app->client_id), .budget = r->app->budget, .stop = r->stop};
}

// A song's details as the Web API gives them, asked for once while it is the song shown (*uri and *json keep it): a
// track's from the player's own metadata (track_from_player), which costs none of the Web API's rate limit, an
// episode's from the Web API; nothing when Spotify doesn't say.
static bool app_shown_song(struct app_run *r, str track_uri, struct buf *uri, struct buf *json) {
    if (json->len > 0 && str_eq(buf_str(uri), track_uri)) return true;
    struct allocator *a = r->app->a;
    struct buf endpoint, answer;
    buf_init(&endpoint, a);
    buf_init(&answer, a);
    buf_clear(uri);
    buf_clear(json);
    bool got = false;
    if (spt_shown_endpoint(track_uri, &endpoint)) {
        struct error err;
        struct librespot_spotify_uri id;
        enum status said = librespot_spotify_uri_read(track_uri, &id, &err);
        if (said == status_ok && id.kind == librespot_uri_track) {
            said = librespot_track_web_json(r->http, &id, &answer, &err);
        } else if (said == status_ok) {
            const struct spt_web_session web = app_web(r);
            struct librespot_web_refusal refusal;
            said = spt_web_session_call(&web, STR("GET"), buf_str(&endpoint), false, STR(""), &answer, &refusal, &err);
        }
        if (said == status_ok && spt_shown_compact(buf_str(&answer), json, a, &err) == status_ok) {
            buf_put(uri, track_uri);
            got = true;
        } else {
            buf_clear(json);
            spt_log(spt_log_warn, "Failed to get the song %.*s: %s", (int)track_uri.len, track_uri.ptr,
                    error_text(&err).ptr);
        }
    }
    buf_drop(&answer);
    buf_drop(&endpoint);
    return got;
}

// The queue on the session's own player; nothing when Spotify doesn't say. Refused for the rate limit, nothing yet:
// *again_ms is when to ask again (platform_timer_ms), else 0. It never waits here, so what plays is shown meanwhile.
static void app_shown_queue(struct app_run *r, struct buf *queue, uint64_t *again_ms) {
    struct buf answer;
    buf_init(&answer, r->app->a);
    struct error err;
    struct librespot_web_refusal refusal;
    struct spt_web_session web = app_web(r);
    web.at_once = true;
    buf_clear(queue);
    *again_ms = 0;
    if (spt_web_session_call(&web, STR("GET"), STR("me/player/queue"), false, STR(""), &answer, &refusal, &err) !=
            status_ok ||
        spt_shown_compact(buf_str(&answer), queue, r->app->a, &err) != status_ok) {
        buf_clear(queue);
        if (refusal.status == 429) {
            *again_ms = platform_timer_ms() + spt_web_held_s(refusal.has_retry_after, refusal.retry_after_s) * 1000;
        }
        spt_log(spt_log_warn, "Failed to get the queue: %s", error_text(&err).ptr);
    }
    buf_drop(&answer);
}

// What the thread keeps from one change to the next.
struct app_shown {
    struct buf song_uri, song; // the last song's details
    struct buf queue_uri, queue; // the queue, and the song it was asked for at
    bool queue_shuffle;
    uint64_t queue_again_ms; // when a queue refused for the rate limit is asked for again; 0: it isn't
};

// snapshot: what Spotify plays while the session follows it; else the session's own song; else where it left off.
static void app_shown_make(struct app_run *r, struct app_shown *k) {
    struct spt_session_app *app = r->app;
    struct alloc_arena arena;
    alloc_arena_init(&arena, app->a);
    struct allocator *a = &arena.allocator;
    const int64_t now = platform_unix_ms();
    struct spt_shown_playback p = {.device_name = buf_str(&app->device_name)};
    struct spt_session_playback out = {.at_ms = now};
    str track_uri = STR("");
    platform_mutex_lock(&app->lock);
    out.following = r->follow.following;
    const bool remote = out.following && r->follow.has_remote;
    if (remote) {
        const struct spt_remote *m = &r->follow.remote;
        track_uri = alloc_str(a, buf_str(&m->track_uri));
        p.context_uri = alloc_str(a, buf_str(&m->context_uri));
        p.device_name = alloc_str(a, buf_str(&m->device));
        p.progress_ms = m->position_ms + (m->is_playing && now > m->at_ms ? now - m->at_ms : 0);
        p.has_volume = m->has_volume;
        p.volume_percent = m->volume;
        p.is_playing = m->is_playing;
    }
    const struct spt_shown *s = &r->shown;
    const str own_uri = alloc_str(a, buf_str(&s->track_uri));
    const bool own_playing = s->is_playing, shuffle = s->shuffle;
    const bool repeat_context = s->repeat_context, repeat_track = s->repeat_track;
    const int64_t own_at = s->position_ms + (own_playing && now > s->at_ms ? now - s->at_ms : 0);
    platform_mutex_unlock(&app->lock);

    bool own = false;
    if (!out.following) {
        struct spt_rec_last_session saved;
        uint64_t version = 0;
        struct error err;
        const bool have = spt_rec_last_session_get(app->host, a, STR(SPT_LAST_SESSION_KEY), &saved, &version, &err) ==
                              status_ok &&
                          version != 0;
        // the session's own player plays the session, or the session is where it left off
        own = own_uri.len > 0 && have && spt_last_session_holds(&saved, own_uri);
        out.left_off = !own;
        track_uri = own ? own_uri : have && saved.has_current_uri ? saved.current_uri : STR("");
        p.context_uri = have && saved.has_context_uri ? saved.context_uri : STR("");
        p.progress_ms = own ? own_at : have ? saved.progress_ms : 0;
        p.is_playing = own && own_playing;
        p.shuffle = own && shuffle;
        p.repeat_context = own && repeat_context;
        p.repeat_track = own && repeat_track;
        p.device_id = buf_str(&r->device_id);
        p.has_volume = true;
        p.volume_percent = spt_shown_volume_percent(librespot_softmixer_volume(&r->mixer));
    }
    if (track_uri.len > 0 && app_shown_song(r, track_uri, &k->song_uri, &k->song)) {
        p.item_json = buf_str(&k->song);
        buf_init(&out.playback.value, a);
        out.playback.some = true;
        spt_shown_playback_write(&p, now, &out.playback.value);
    }
    if (own && out.playback.some) {
        const bool again = k->queue_again_ms == 0 || platform_timer_ms() >= k->queue_again_ms;
        if ((k->queue.len == 0 && again) || !str_eq(buf_str(&k->queue_uri), own_uri) || k->queue_shuffle != shuffle) {
            app_shown_queue(r, &k->queue, &k->queue_again_ms);
            buf_clear(&k->queue_uri);
            buf_put(&k->queue_uri, own_uri);
            k->queue_shuffle = shuffle;
        }
        out.queue.some = k->queue.len > 0;
        out.queue.value = k->queue; // borrowed: out is only written
    }
    struct buf json;
    buf_init(&json, a);
    decl_json_write(&spt_session_playback_decl, &out, decl_json_compact, &json);
    spt_screen_server_playback(app->screen, buf_str(&json));
    alloc_arena_finish(&arena);
}

struct app_shown_wait {
    struct app_run *r;
    uint64_t seen;
};

static bool app_shown_due(void *ctx) {
    const struct app_shown_wait *w = ctx;
    platform_mutex_lock(&w->r->app->lock);
    const bool due = w->r->shown_ending || w->r->shown_changes != w->seen;
    platform_mutex_unlock(&w->r->app->lock);
    return due;
}

static void app_shown_run(void *arg) {
    struct app_run *r = arg;
    struct allocator *a = r->app->a;
    struct app_shown_wait w = {.r = r};
    struct app_shown k = {0};
    buf_init(&k.song_uri, a);
    buf_init(&k.song, a);
    buf_init(&k.queue_uri, a);
    buf_init(&k.queue, a);
    for (;;) {
        struct error waited;
        uint64_t limit = 60000;
        if (k.queue_again_ms != 0) {
            const uint64_t now = platform_timer_ms();
            const uint64_t left = k.queue_again_ms > now ? k.queue_again_ms - now : 1;
            if (left < limit) limit = left;
        }
        (void)retry_ready_wait(r->shown_ready, STR("the playback's next change"), limit, nullptr, app_shown_due, &w,
                               &waited);
        const bool again = k.queue_again_ms != 0 && platform_timer_ms() >= k.queue_again_ms;
        platform_mutex_lock(&r->app->lock);
        const bool ending = r->shown_ending, changed = again || r->shown_changes != w.seen;
        w.seen = r->shown_changes; // a change during the making is made again
        platform_mutex_unlock(&r->app->lock);
        if (ending) break;
        if (changed) app_shown_make(r, &k);
    }
    buf_drop(&k.song_uri);
    buf_drop(&k.song);
    buf_drop(&k.queue_uri);
    buf_drop(&k.queue);
}

// --- The next radio (radio_next.h)

static enum spt_next_now app_next_now(void *ctx) {
    struct app_run *r = ctx;
    if (retry_stopped(r->stop)) return spt_next_over;
    platform_mutex_lock(&r->app->lock);
    const bool playing = r->app->playing;
    platform_mutex_unlock(&r->app->lock);
    return playing ? spt_next_playing : spt_next_silent;
}

STATUS static enum status app_next_web(void *ctx, str endpoint, struct buf *out, struct error *err) {
    const struct spt_web_session web = app_web(ctx);
    return spt_web_session_accepted(&web, STR("GET"), endpoint, false, STR(""), out, err);
}

STATUS static enum status app_next_song(void *ctx, const struct librespot_spotify_uri *track, struct buf *out,
                                        struct error *err) {
    const struct app_run *r = ctx;
    return librespot_track_web_json(r->http, track, out, err);
}

STATUS static enum status app_next_ids(void *ctx, str seed_uri, struct buf *out, struct error *err) {
    const struct app_run *r = ctx;
    return spt_relay_spotify_radio(r->session, seed_uri, out, err);
}

STATUS static enum status app_next_load(void *ctx, const struct librespot_load_request *load, struct error *err) {
    const struct app_run *r = ctx;
    enum status st = status_ok;
    platform_mutex_lock(&r->app->lock);
    // Spirc goes only once ending is said. The radio is recorded: a PC that takes the session starts it.
    if (!r->ending) {
        st = librespot_spirc_command(r->spirc,
                                     &(struct librespot_spirc_order){.kind = librespot_spirc_load, .load = load}, err);
    }
    platform_mutex_unlock(&r->app->lock);
    return st;
}

static void app_next_run(void *arg) {
    struct app_run *r = arg;
    const struct spt_next_from from = {.a = r->app->a,
                                       .host = r->app->host,
                                       .ctx = r,
                                       .now = app_next_now,
                                       .web = app_next_web,
                                       .song = app_next_song,
                                       .radio = app_next_ids,
                                       .load = app_next_load};
    struct librespot_spotify_uri ended;
    while (platform_queue_recv(r->ended, &ended)) {
        // the player starts the next song right away when there is one
        if (!retry_pause(r->stop, SPT_NEXT_AFTER_MS)) continue;
        struct buf uri;
        buf_init(&uri, r->app->a);
        librespot_spotify_uri_write(&ended, &uri);
        struct error err;
        if (spt_next_radio(&from, buf_str(&uri), &err) != status_ok && !retry_stopped(r->stop)) {
            spt_log(spt_log_warn, "Failed to continue after the playback ran out: %s", error_text(&err).ptr);
            struct buf text;
            buf_init(&text, r->app->a);
            buf_format(&text, "The radio stopped: the next song didn't start (%s)", error_text(&err).ptr);
            spt_session_problem_set(spt_problem_radio_stopped, buf_str(&text));
            buf_drop(&text);
        }
        buf_drop(&uri);
    }
}

// --- The kept playlists (keeper.h)

STATUS static enum status app_keeper_web(void *ctx, str method, str endpoint, bool has_body, str body, struct buf *out,
                                         struct error *err) {
    const struct spt_web_session web = app_web(ctx);
    return spt_web_session_accepted(&web, method, endpoint, has_body, body, out, err);
}

static bool app_keeper_followed(void *ctx, struct buf *context_uri, struct buf *song_uri) {
    struct app_run *r = ctx;
    platform_mutex_lock(&r->app->lock);
    const struct spt_remote *m = &r->follow.remote;
    const bool followed = r->follow.following && r->follow.has_remote && m->context_uri.len > 0;
    if (followed) {
        buf_put(context_uri, buf_str(&m->context_uri));
        buf_put(song_uri, buf_str(&m->track_uri));
    }
    platform_mutex_unlock(&r->app->lock);
    return followed;
}

static bool app_keeper_over(void *ctx) {
    const struct app_run *r = ctx;
    return retry_stopped(r->stop);
}

static void app_keeper_run(void *arg) {
    struct app_run *r = arg;
    const struct spt_keeper_from from = {.a = r->app->a,
                                         .host = r->app->host,
                                         .ctx = r,
                                         .web = app_keeper_web,
                                         .radio = app_next_ids,
                                         .followed = app_keeper_followed,
                                         .over = app_keeper_over};
    do {
        struct error err;
        if (spt_keeper_pass(&from, r->app->config.kept, r->app->config.kept_count, &err) == status_ok) {
            spt_session_problem_clear(spt_problem_keeper);
        } else if (!retry_stopped(r->stop)) {
            spt_log(spt_log_warn, "Failed to keep playlists: %s", err.text);
            struct buf text;
            buf_init(&text, r->app->a);
            buf_format(&text, "Kept playlists aren't refilling: %s", err.text);
            spt_session_problem_set(spt_problem_keeper, buf_str(&text));
            buf_drop(&text);
        }
    } while (retry_pause(r->stop, SPT_KEEPER_EVERY_MS));
}

// The last session, loaded into Spirc where the PC before left it (restore_session, at each lease taken): the same
// track and place, playing or paused as it was, and on to the next song when its own had played out.
//
// play: a PC asked for it (/spt/resume), so it plays, and fails when there is nothing to resume.
STATUS static enum status app_resume(struct spt_session_app *app, struct app_run *r, bool play, struct error *err) {
    struct spt_rec_last_session saved;
    uint64_t version = 0;
    struct error why;
    if (spt_rec_last_session_get(app->host, app->a, STR(SPT_LAST_SESSION_KEY), &saved, &version, &why) != status_ok) {
        error_set(err, "the last session couldn't be read, so nothing resumes: %s", why.text);
        return status_failed;
    }
    enum status st = status_ok;
    struct librespot_load_request load;
    bool then_next = false;
    if (version != 0 && spt_last_session_resume(&saved, &load, &then_next)) {
        if (play) load.start_playing = true;
        const str at = saved.has_current_uri ? saved.current_uri : STR("its start");
        spt_log(spt_log_info, "Resuming the last session at %.*s, %u ms, %s", (int)at.len, at.ptr,
                (unsigned)load.seek_to, then_next ? "on to the next song" : load.start_playing ? "playing" : "paused");
        if (!play) r->place_state = saved.state; // the events thread, which keeps it, has not started yet
        st = librespot_spirc_command(
            r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_load, .load = &load}, err);
        if (st == status_ok && then_next) {
            platform_mutex_lock(&app->lock);
            r->resumed_ended = true;
            platform_mutex_unlock(&app->lock);
            st = librespot_spirc_command(r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_next}, err);
        }
    } else if (play) {
        error_set(err, "nothing to resume");
        st = status_failed;
    }
    spt_rec_last_session_clear(app->a, &saved);
    return st;
}

// lib.rs's start_app, session half, and new_connection: signed in, and playing as the Connect device.
STATUS static enum status app_run_start(struct spt_session_app *app, struct app_run **out, struct error *err) {
    struct allocator *a = app->a;
    struct app_run *r = ALLOC_ZEROED(a, struct app_run, 1);
    r->app = app;
    r->number = ++app->runs;
    r->started_ms = platform_timer_ms();
    platform_mutex_lock(&app->lock);
    app->playing = false;
    platform_mutex_unlock(&app->lock);
    buf_init(&r->device_id, a);
    buf_init(&r->session_id, a);
    buf_init(&r->place_uri, a);
    spt_follow_init(&r->follow, a);
    spt_along_init(&r->along, a);
    spt_shown_init(&r->shown, a);
    r->shown_ready = retry_ready_new_on(a);
    r->stop = retry_stop_new();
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
                                                   .client_id = STR(APP_SESSION_CLIENT_ID),
                                                   .stand_in = app->config.http_stand_in};
        struct librespot_http *made = librespot_http_new(&http);
        platform_mutex_lock(&app->lock);
        r->http = made;
        app->starting = r;
        if (app->over) {
            retry_stop_now(r->stop);
            librespot_http_stop(made);
        }
        platform_mutex_unlock(&app->lock);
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
                                                             .stand_in = app->config.ap_stand_in,
                                                             .stop = r->stop};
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
                                               .client_id = STR(APP_SESSION_CLIENT_ID),
                                               .a = a};
        spirc.connect.name = buf_str(&app->device_name);
        spirc.connect.initial_volume = app->config.initial_volume;
        result = librespot_spirc_new(&spirc, &r->spirc, err);
    }
    if (result == status_ok) {
        // queued for Spirc's loop, before the threads that read the place start
        if (app_resume(app, r, false, err) != status_ok) {
            spt_log(spt_log_warn, "The last session wasn't resumed: %s", err->text);
        }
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
        r->ended = platform_queue_new(a, sizeof(struct librespot_spotify_uri));
        result = platform_thread_start(app_next_run, r, 0, "spt session next", &r->next_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_events_run, r, 0, "spt session events", &r->events_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_shown_run, r, 0, "spt session shown", &r->shown_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_spirc_run, r, 0, "spt session spirc", &r->spirc_thread, err);
    }
    if (result == status_ok && app->config.kept_count > 0) {
        result = platform_thread_start(app_keeper_run, r, 0, "spt session keeper", &r->keeper_thread, err);
    }
    platform_mutex_lock(&app->lock);
    app->starting = nullptr;
    platform_mutex_unlock(&app->lock);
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
    retry_stop_now(r->stop);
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

// How long a session has to last for its end to be the first of a new trouble, not the same one again.
#define APP_LASTED_MS ((uint64_t)5 * 60 * 1000)

// The next try to start waits its turn; the lease stays this PC's.
static void app_again(struct spt_session_app *app) {
    app->run = nullptr;
    app->lease.running = false;
    retry_pace_failed(&app->again);
}

// No new Web API call of the relay's goes on this run's sign-in: a PC's is answered that it isn't here.
static void app_web_off(struct spt_session_app *app) {
    platform_mutex_lock(&app->lock);
    app->web = nullptr;
    platform_mutex_unlock(&app->lock);
}

// The run, if one there is, stopped, and nothing of it served any more: the PCs' streams end, and they ask the next
// holder.
static void app_run_end(struct spt_session_app *app) {
    if (app->run == nullptr) return;
    spt_screen_server_live(app->screen, false);
    app_web_off(app);
    spt_cast_server_live(app->cast, false);
    app_run_stop(app->run);
    app->run = nullptr;
}

static void app_act(struct spt_session_app *app, enum spt_session_act act) {
    struct error err;
    switch (act) {
    case spt_session_act_none:
        return;
    case spt_session_act_start:
        if (!retry_pace_due(&app->again)) {
            app->lease.running = false; // the lease told again meanwhile: the pace says when
            return;
        }
        if (app_run_start(app, &app->run, &err) != status_ok) {
            app_again(app);
            spt_log(spt_log_error, "The session didn't start, and is tried again: %s", error_text(&err).ptr);
        } else {
            platform_mutex_lock(&app->lock);
            app->web = app->run;
            platform_mutex_unlock(&app->lock);
            // the screen first: the cast tells it its PCs
            spt_screen_server_live(app->screen, true);
            spt_cast_server_live(app->cast, true);
            app_shown_changed(app->run);
        }
        return;
    case spt_session_act_stop:
    case spt_session_act_hand:
        app_run_end(app);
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
    for (;;) {
        if (spt_session_lease_waits(&app->lease)) {
            const enum retry_recv got = retry_queue_recv_until(app->control, &m, app->again.at_ms, nullptr);
            if (got == retry_recv_time_up) {
                app_act(app, spt_session_lease_told(&app->lease, &(struct house_pc_lease){.holds = true}));
                continue;
            }
            if (got != retry_recv_got) return;
        } else if (!platform_queue_recv(app->control, &m)) {
            return;
        }
        switch (m.kind) {
        case app_msg_lease:
            if (!m.lease.holds) {
                retry_pace_worked(&app->again); // a lease taken anew starts at once
                spt_budget_refresh(app->budget); // what the PC that takes it changes isn't in the answers kept here
            }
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
                app_shown_changed(app->run);
                spt_log(spt_log_info, "The session follows Spotify, as a PC asked");
            }
            break;
        case app_msg_resume: {
            enum status st = status_failed;
            if (app->run != nullptr) {
                st = app_resume(app, app->run, true, m.ask->err);
            } else {
                error_set(m.ask->err, SPT_CAST_NOT_HERE);
            }
            (void)platform_queue_send(m.ask->done, &st);
            break;
        }
        case app_msg_over:
            if (app->run != nullptr && app->run->number == m.run) {
                spt_log(spt_log_warn, "The session's connection ended; it starts again");
                if (platform_timer_ms() - app->run->started_ms >= APP_LASTED_MS) retry_pace_worked(&app->again);
                app_run_end(app);
                app_again(app);
                if (app->lease.handing) app_act(app, spt_session_act_release);
            }
            break;
        case app_msg_end:
            app_run_end(app);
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

// The PCs playing it, as they change, for every PC's list.
static void app_cast_pcs(void *ctx, const struct spt_cast_pc *pcs, size_t count) {
    struct spt_session_app *app = ctx;
    spt_screen_server_pcs(app->screen, pcs, count);
}

// The session's problems, as they change, for every PC's window (problem.h).
static void app_problems(void *ctx) {
    struct spt_session_app *app = ctx;
    platform_mutex_lock(&app->problems_lock); // one at a time, so the last one told is the newest list
    if (app->screen != nullptr) {
        struct spt_problems now = {0};
        spt_session_problems_current(&now, app->a);
        spt_screen_server_problems(app->screen, &now);
    }
    platform_mutex_unlock(&app->problems_lock);
}

// The screen as the house keeps it (spotify-player.screen), for whichever PC holds the lease.
STATUS static enum status app_screen_load(void *ctx, struct buf *out, struct error *err) {
    struct spt_session_app *app = ctx;
    struct spt_rec_screen kept;
    uint64_t version = 0;
    if (spt_rec_screen_get(app->host, app->a, STR(APP_SCREEN_KEY), &kept, &version, err) != status_ok) {
        return status_failed;
    }
    if (version != 0) buf_put(out, kept.screen_json);
    spt_rec_screen_clear(app->a, &kept);
    return status_ok;
}

static bool app_screen_edit(void *ctx, struct spt_rec_screen *record, bool found) {
    const str *screen = ctx;
    if (found && str_eq(record->screen_json, *screen)) return false;
    record->screen_json = *screen;
    return true;
}

STATUS static enum status app_screen_keep(void *ctx, str screen_json, struct error *err) {
    struct spt_session_app *app = ctx;
    return spt_rec_screen_update(app->host, app->a, STR(APP_SCREEN_KEY), app_screen_edit, &screen_json, err);
}

// The cast's PCs playing it aloud, as they change.
static void app_cast_heard(void *ctx, const str *pcs, size_t count) { spt_session_app_heard(ctx, pcs, count); }

// --- The relay's requests (relay_serve.h), each on its call's own thread

static bool app_relay_live(void *ctx) {
    struct spt_session_app *app = ctx;
    return spt_cast_server_is_live(app->cast);
}

// A PC started a playback (PUT me/player/play with a context or tracks): the last session is that one from here on,
// as state/session.rs's record_start wrote it for every slot. A play without either resumes, and starts none.
static void app_started(struct spt_session_app *app, str json) {
    struct alloc_arena arena;
    alloc_arena_init(&arena, app->a);
    struct decl_json_doc doc;
    struct error err;
    if (decl_json_parse(json, &doc, &arena.allocator, &err) != status_ok) {
        spt_log(spt_log_warn, "The playback a PC started doesn't read, so it isn't kept: %s", error_text(&err).ptr);
        alloc_arena_finish(&arena);
        return;
    }
    struct strs uris;
    strs_init(&uris, &arena.allocator);
    struct spt_last_start start = {0};
    const struct decl_json root = decl_json_root(&doc);
    struct decl_json_items it = decl_json_items(decl_json_get(root, STR("uris")));
    str key, uri;
    struct decl_json item;
    while (decl_json_next(&it, &key, &item)) {
        if (decl_json_str_of(item, &uri)) strs_push(&uris, uri);
    }
    start.is_tracks = uris.len > 0;
    start.uris = uris.items;
    start.uri_count = uris.len;
    if (start.is_tracks || decl_json_str_of(decl_json_get(root, STR("context_uri")), &start.context_uri)) {
        if (spt_last_session_record_start(app->host, &arena.allocator, &start, &err) != status_ok) {
            spt_log(spt_log_warn, "The playback a PC started wasn't kept: %s", error_text(&err).ptr);
        }
    }
    strs_drop(&uris);
    decl_json_doc_drop(&doc);
    alloc_arena_finish(&arena);
}

// The run the PCs' requests go on, held until app_web_done: nullptr, saying so, when the session isn't here. Several
// go on it at once, and it isn't freed while one does (app_run_free).
static struct app_run *app_web_run(struct spt_session_app *app, struct error *err) {
    platform_mutex_lock(&app->lock);
    struct app_run *r = app->web;
    if (r != nullptr) app->web_calls++;
    platform_mutex_unlock(&app->lock);
    if (r == nullptr) error_set(err, SPT_CAST_NOT_HERE);
    return r;
}

static void app_web_done(struct spt_session_app *app) {
    platform_mutex_lock(&app->lock);
    app->web_calls--;
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->web_idle);
}

// A PC's Web API request, on the session's token.
STATUS static enum status app_relay_web(void *ctx, str method, str endpoint, const str *json, struct buf *out,
                                        struct librespot_web_refusal *refusal, struct error *err) {
    struct spt_session_app *app = ctx;
    struct app_run *r = app_web_run(app, err);
    if (r == nullptr) return status_failed;
    // one without a body that isn't a GET still has one, empty: Spotify wants its length
    const bool body = json != nullptr || !str_eq(method, STR("GET"));
    const struct spt_web_session web = app_web(r);
    enum status st =
        spt_web_session_call(&web, method, endpoint, body, json != nullptr ? *json : STR(""), out, refusal, err);
    if (st == status_ok && json != nullptr && str_eq(method, STR("PUT")) &&
        str_starts_with(endpoint, STR("me/player/play"))) {
        app_started(app, *json);
        app_shown_changed(r);
    }
    app_web_done(app);
    return st;
}

// refresh_library, asked of the session by a PC (R).
static void app_relay_refresh(void *ctx) {
    struct spt_session_app *app = ctx;
    spt_log(spt_log_info, "A PC asks for the library anew");
    spt_budget_refresh(app->budget);
}

STATUS static enum status app_relay_lyrics(void *ctx, str track_id, struct buf *out, struct error *err) {
    struct app_run *r = app_web_run(ctx, err);
    if (r == nullptr) return status_failed;
    enum status st = spt_relay_spotify_lyrics(r->http, track_id, out, err);
    app_web_done(ctx);
    return st;
}

STATUS static enum status app_relay_radio(void *ctx, str seed_uri, struct buf *out, struct error *err) {
    struct app_run *r = app_web_run(ctx, err);
    if (r == nullptr) return status_failed;
    enum status st = spt_relay_spotify_radio(r->session, seed_uri, out, err);
    app_web_done(ctx);
    return st;
}

STATUS static enum status app_relay_image(void *ctx, str query, struct buf *out, struct error *err) {
    struct app_run *r = app_web_run(ctx, err);
    if (r == nullptr) return status_failed;
    enum status st = spt_relay_spotify_image(r->http, query, out, err);
    app_web_done(ctx);
    return st;
}

static bool app_relay_mute(void *ctx, str pc, bool muted) {
    struct spt_session_app *app = ctx;
    return spt_cast_server_mute(app->cast, pc, muted);
}

// The control thread resumes, which owns the run; the PC waits for how it went.
STATUS static enum status app_relay_resume(void *ctx, struct error *err) {
    struct spt_session_app *app = ctx;
    struct app_ask ask = {.done = platform_queue_new(app->a, sizeof(enum status)), .err = err};
    struct app_msg m = {.kind = app_msg_resume, .ask = &ask};
    enum status st = status_failed;
    if (!platform_queue_send(app->control, &m)) {
        error_set(err, SPT_CAST_NOT_HERE);
    } else if (!platform_queue_recv(ask.done, &st)) {
        error_set(err, SPT_CAST_NOT_HERE);
        st = status_failed;
    }
    platform_queue_unref(ask.done);
    return st;
}

// A PC asks the session to follow Spotify rather than drive it (`F`): a call to the lease's holder over the PCs'
// link, where screen/session.rs took it on the screen's port. Refused by a PC the session doesn't run on.
STATUS static enum status app_follow_asked(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    struct spt_session_app *app = ctx;
    if (!spt_cast_server_is_live(app->cast)) {
        error_set(err, SPT_CAST_NOT_HERE);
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
    app->again = (struct retry_pace){.first_ms = 1000, .max_ms = 60'000};
    buf_init(&app->device_name, a);
    buf_put(&app->device_name, config->device_name);
    buf_init(&app->release, a);
    buf_put(&app->release, config->release);
    buf_init(&app->client_id, a);
    buf_put(&app->client_id, config->client_id);
    platform_mutex_init(&app->lock);
    platform_mutex_init(&app->problems_lock);
    alloc_arena_init(&app->heard_arena, a);
    strs_init(&app->heard, a);
    app->control = platform_queue_new(a, sizeof(struct app_msg));
    app->web_idle = retry_ready_new_on(a);
    app->budget = spt_budget_new(a, config->pace != nullptr ? config->pace : &spt_budget_pace_spotify);
    const struct spt_cast_server_config cast = {
        .a = a, .link = config->link, .pcs = app_cast_pcs, .heard = app_cast_heard, .ctx = app};
    const struct spt_screen_server_config screen = {
        .a = a, .link = config->link, .ctx = app, .load = app_screen_load, .keep = app_screen_keep};
    spt_session_problems_watch(app_problems, app);
    // the screen first: the cast tells it its PCs
    if (spt_screen_server_start(&screen, &app->screen, err) != status_ok ||
        spt_cast_server_start(&cast, &app->cast, err) != status_ok ||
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
        spt_session_problems_watch(nullptr, nullptr);
        if (app->screen != nullptr) {
            spt_screen_server_end(app->screen);
        }
        platform_queue_unref(app->control);
        spt_budget_free(app->budget);
        retry_ready_free(app->web_idle);
        strs_drop(&app->heard);
        alloc_arena_finish(&app->heard_arena);
        platform_mutex_finish(&app->problems_lock);
        platform_mutex_finish(&app->lock);
        buf_drop(&app->client_id);
        buf_drop(&app->release);
        buf_drop(&app->device_name);
        ALLOC_DROP(a, app, 1);
        return status_failed;
    }
    authclient_link_answer(config->link, STR(SPT_SESSION_FOLLOW_KIND), app_follow_asked, app);
    app->relay = (struct spt_relay_hooks){.a = a,
                                          .ctx = app,
                                          .live = app_relay_live,
                                          .web = app_relay_web,
                                          .refresh = app_relay_refresh,
                                          .mute = app_relay_mute,
                                          .resume = app_relay_resume,
                                          .lyrics = app_relay_lyrics,
                                          .radio = app_relay_radio,
                                          .image = app_relay_image};
    spt_relay_serve(config->link, &app->relay);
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
    // first, while the control thread still answers what a PC asked
    spt_relay_unserve(app->config.link);
    authclient_link_answer(app->config.link, STR(SPT_SESSION_FOLLOW_KIND), nullptr, nullptr);
    house_pc_lease_unwatch(app->watch);
    struct app_msg m = {.kind = app_msg_end};
    (void)platform_queue_send(app->control, &m);
    app_start_stop(app, true);
    platform_thread_join(app->control_thread);
    spt_cast_server_end(app->cast);
    spt_session_problems_finish();
    spt_session_problems_watch(nullptr, nullptr);
    spt_screen_server_end(app->screen);
    platform_queue_unref(app->control);
    spt_budget_free(app->budget);
    retry_ready_free(app->web_idle);
    strs_drop(&app->heard);
    alloc_arena_finish(&app->heard_arena);
    platform_mutex_finish(&app->problems_lock);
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

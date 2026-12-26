// The session app on a job of the backend's (SES-1020's P12): spotify-player 0.25.8's streaming.rs (new_connection and
// its player events), with its start (lib.rs's start_app, session half) and listeners.rs's pause, as ix runs them: by the
// one PC the backend gives the job to, in ix.exe, in place of spt-session's slots, handover.rs and release.rs.
//
// Threads: the job's (spt_session_app_run: it says start and stop, and waits for neither longer than it may), the app's
// control thread (the session started, stopped and let go), Spirc's (librespot_spirc_run), the player events' (the plays
// reported and recorded, where the session is recorded), and one each for what the PCs are shown, for the next radio and
// for the kept playlists. Nothing polls.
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
// follows it as follow.rs does, and moves the radio's place on when Spotify plays inside it while followed.
//
// What the PCs reach of it is served over their own link while the session runs here: its sound (cast_serve.c), the shared
// screen (screen_serve.c) and their requests to Spotify (relay_serve.c), all on the one budget (budget.c). A PC the
// session isn't on says so, and is asked no more.
//
// A session that didn't start, or whose connection ended, starts again while the job is this PC's: after a second, then
// twice as long each time, a minute at most (ix/retry's pace).
//
// Once the playback runs out, the next radio (radio_next.c): 3 s after a song's end with nothing playing, or as a
// session that moved between songs turns out to have had no next one. The kept playlists (keeper.c) are looked at as the
// session starts and every ten minutes.
//
// The volume, and what was asked of Spotify's Web API, are kept in spotify-player's database for the next one (Carried).
//
// Stopped while a song plays, the session has first sent the PCs the next seconds of it (cast_serve.h's spt_cast_rest):
// they play on, and the next one goes on where they are, so a release or a new vote of the backend's isn't heard.

#include "session_app.h"

#include "asks.h"
#include "base/codec.h"
#include "brought.h"
#include "cast_os.h"
#include "cast_serve.h"
#include "follow.h"
#include "history.h"
#include "last_session.h"
#include "not_yet.h"
#include "platform/core.h"
#include "platform/secret.h"
#include "platform/thread.h"
#include "play_report.h"
#include "problem.h"
#include "radio_next.h"
#include "relay_serve.h"
#include "relay_spotify.h"
#include "screen_serve.h"
#include "screen_wire.h"
#include "session_shown.h"
#include "utils.h"
#include "sign_in.h"
#include "web_session.h"

#include <house_backend_pc.h>
#include <secrets/declare.h>
#include <string.h>

DECL_DESCRIBE(spt_stored_credentials, SPT_STORED_CREDENTIALS_FIELDS);

// The stored credentials, kept by the session app (ix/secrets' list: spotify-player/credentials).
#define SPT_SESSION_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(spt_session, "spotify-player", SPT_SESSION_SECRETS);

// auth.rs's SPOTIFY_CLIENT_ID, which the session is as config.rs's session_config has it: Spotify's desktop client,
// whose stored credentials these are. The account's own app's id is for the Web API alone.
#define APP_SESSION_CLIENT_ID "65b708073fc0480ea92a077233ca87bd"

// --- What a player event says

bool spt_session_quiet_of(const struct librespot_player_event *e, bool *quiet) {
    switch (e->kind) {
    case librespot_player_unavailable:
        *quiet = true;
        return e->track; // the one after the song playing: that plays on
    case librespot_player_end_of_track:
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
// A session that didn't start, or whose connection ended, is tried again after a second, doubling to a minute; one that
// lasted long enough starts that afresh.
enum : uint64_t { APP_AGAIN_FIRST_MS = 1000, APP_AGAIN_MAX_MS = 60000, APP_LASTED_MS = 300000 };
// Not so where Spotify itself has said no to the sign-in this often: then each time is this long after the last, as an
// account whose sign-in is refused every minute for days may be locked for it. librespot's words for such a no, and for the
// one that is an access point's alone.
enum : uint64_t { APP_REFUSED_AGAIN_MS = 600000 };
#define APP_REFUSALS 10U
#define APP_REFUSED "Login failed with reason:"
#define APP_REFUSED_HERE "Login failed with reason: Try another access point"

enum app_msg_kind : uint8_t {
    app_msg_start,
    app_msg_stop,
    app_msg_heard,
    app_msg_follow,
    app_msg_resume,
    app_msg_steer,
    app_msg_end,
};

// What a PC asks the session, answered by the control thread: the asker waits on done for how it went.
struct app_ask {
    struct platform_queue *done; // enum status
    str what;                    // app_msg_steer's (spt_steer's), and how it went
    enum spt_steered how;
    uint64_t until_ms; // on platform_timer_ms(), 0 for none: nothing is done after it, as nobody waits for it any more
    struct error *err;
};

struct app_msg {
    enum app_msg_kind kind;
    uint64_t turn;       // start and stop: whose
    struct app_ask *ask; // app_msg_resume's and app_msg_steer's, the asker's, who waits
};

// Where a session that stopped while a song played has left the PCs, for the next one.
struct app_rest {
    struct spt_cast_rest cast;
    int64_t until_ms; // cast's until_us in Unix time; 0: there is none
    bool own;         // it stopped in this process, and its record may not have been kept
};
// So long after the PCs have played it out their speakers are open still; so far before its end the next session
// begins, as a seek may lead a little further than asked; and so close are two clocks that are the same.
enum : int64_t { APP_REST_OVER_MS = 4000, APP_REST_BACK_MS = 100, APP_REST_CLOCK_MS = 50 };

// One session, from its start to its stop.
struct app_run {
    struct spt_session_app *app;
    uint64_t turn;
    struct buf device_id, session_id;
    struct librespot_http *http;
    struct librespot_session *session;
    struct librespot_dealer *dealer;
    struct librespot_softmixer mixer; // the session's volume, Spirc's to change; the PCs apply it (cast_serve.h)
    struct librespot_softmixer whole; // the player's: it writes at full volume
    struct librespot_player *player;
    struct platform_queue *spirc_events, *events;
    struct librespot_spirc *spirc;
    struct platform_thread *spirc_thread, *events_thread;
    struct spt_play_report_post post;
    struct spt_play_report report;
    // The plays' reports (struct buf), sent by a thread of their own: the events' records don't wait for Spotify.
    struct platform_queue *reports;
    struct platform_thread *reports_thread;
    uint32_t goodbyes; // under the app's lock: of Spirc's loop and the reports' thread, those that still run
    struct spt_history history;
    struct retry_stop *stop; // ends what waits on its behalf, as it stops: its login, a request's turn, a rate limit
    struct retry_stop *asks; // cuts short what it asks of the database to record how it ends
    // Where the session is, as last recorded, under the app's lock: its item in place_uri, and when that was; the state
    // before anything was recorded is the one it resumed in.
    struct spt_last_place place;
    struct buf place_uri;
    uint64_t place_ms; // on platform_timer_ms()
    bool placed;
    bool loads;  // the last session or the next radio is with Spirc, and the player hasn't told of it yet
    bool asked;  // a PC asked for that, so it loads whatever another device plays; else it doesn't while one is active
    bool ending; // under the app's lock: the run is stopping, so nothing more is recorded but where it stops
    // Following Spotify (follow.c), under the app's lock: what the cluster says plays. The cluster's updates come in a
    // queue of their own, read by a thread of their own.
    struct spt_follow follow;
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
    // What the next session takes along, as this one last kept it: the carried thread's, then the one's that ends it.
    struct platform_thread *carried_thread;
    struct retry_ready *carried_ready; // told as something of it changes that a crash would lose
    uint16_t carried_volume;
    uint64_t carried_changes;
    // What the last session's record doesn't say of the playback (librespot_spirc_kept), its strings the arena's, and how
    // many times it changed: under the app's lock.
    struct spt_rec_kept_playback on;
    struct alloc_arena on_arena;
    uint64_t on_changes, carried_on;
    // Until when its music may sound (records.proto's Carried; app_sounds), under the app's lock: what the session before
    // left, until a song plays here. song_ms: how long the song is; the events' thread alone.
    int64_t sounds_until_ms, carried_until;
    int64_t song_ms;
    bool carried_failed;
    bool resumed_ended;
    uint32_t unplayed; // the songs that couldn't be played since one last played; the events' thread alone
};

struct spt_session_app {
    struct allocator *a;
    struct spt_session_app_config config;
    struct buf device_name, release, library_file;
    struct spt_sign_in *sign_in; // the Web API's, whose renewals outlast a run
    struct platform_queue *control;
    struct platform_thread *control_thread;
    struct app_run *run;  // the control thread's
    struct app_rest rest; // the control thread's, but while it waits for app_left_run
    struct platform_mutex lock; // guards what follows
    // The job's turns, each a start and a stop: the one that is to run (0: none), the last there was, the last whose start
    // came to an end, and whether it runs, and the last whose stop did; and the last that may have played (app_sure).
    uint64_t want, turn, started, stopped, sure;
    bool runs;
    uint64_t lost; // the last turn whose connection ended of itself
    bool over; // ix ends
    struct retry_ready *told; // as those change
    struct app_run *cut;     // whose waits a stop cuts short: from its first until it is let go
    struct app_run *cut_run; // once it plays, until its Spirc has ended
    struct spt_not_yet not_yet; // whether a song plays that a stop would cut; its own lock
    uint64_t moved;             // how often that changed
    uint16_t volume;            // the session's, which outlasts a run
    // Who plays it aloud (the PCs' names, set from any thread), and whether the session plays.
    bool playing;
    bool heard_known;
    struct strs heard;
    struct alloc_arena heard_arena;
    // The relay's requests (relay_serve.h) go on web, the run that takes them, nullptr while none does; web_calls is how
    // many are on it, web_idle told as one ends.
    struct app_run *web;
    size_t web_calls;
    struct retry_ready *web_idle;
    uint32_t refusals; // how often Spotify refused the sign-in since it last took it
    struct retry_stop *life; // stopped as ix ends
    // What the PCs reach over their link: the cast (cast_serve.h), the shared screen (screen_serve.h) and the relay. Every
    // request, the session's own and the PCs', goes through the one budget, which outlasts a run.
    struct spt_cast_server *cast;
    struct spt_screen_server *screen;
    struct platform_mutex problems_lock;
    struct spt_budget *budget;
    struct spt_relay_hooks relay;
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
    enum status st = status_ok;
    platform_mutex_lock(&r->app->lock);
    const bool ending = r->ending; // Spirc goes only once it is said, and a song may start just then
    if (!ending) {
        st = librespot_spirc_command(r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_pause}, &err);
    }
    platform_mutex_unlock(&r->app->lock);
    if (!ending) spt_log(spt_log_info, "%s; pausing", why);
    if (st != status_ok) spt_log(spt_log_warn, "The session couldn't pause: %s", error_text(&err).ptr);
}

// What the players do changed: the job's run looks at not_yet again.
static void app_moved(struct spt_session_app *app) {
    platform_mutex_lock(&app->lock);
    app->moved++;
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told);
}

// The while of app_sounds, and a song whose length isn't known.
enum : int64_t { APP_SOUNDS_MS = 120000, APP_SONG_UNKNOWN_MS = 600000 };

// Music sounds for rest_ms more at most, if nobody touches it, and may go on by itself for a while after that: a release,
// another PC that takes the session over, or a connection that is back a moment later. Under the app's lock.
static void app_sounds(struct app_run *r, int64_t rest_ms) {
    r->sounds_until_ms = platform_unix_ms() + (rest_ms > 0 ? rest_ms : 0) + APP_SOUNDS_MS;
}

// Where the session is, under the app's lock.
static void app_placed(struct app_run *r, const struct spt_last_place *place) {
    buf_clear(&r->place_uri);
    buf_put(&r->place_uri, place->current_uri);
    r->place = *place;
    r->place.current_uri = buf_str(&r->place_uri);
    r->place_ms = platform_timer_ms();
    r->placed = true;
    if (place->state == spt_rec_session_playing) {
        app_sounds(r, r->song_ms > 0 ? r->song_ms - place->progress_ms : APP_SONG_UNKNOWN_MS);
    } else if (place->state == spt_rec_session_ended) {
        app_sounds(r, 0);
    }
    if (r->on.queue_plays) r->on_changes++; // where the queue's song is
}

// Where the session is now, under the app's lock. A song that should have ended long ago hasn't sounded since, as the PC
// slept: it is where it was heard last, paused.
static struct spt_last_place app_place_now(const struct app_run *r) {
    const bool sounded = platform_unix_ms() <= r->sounds_until_ms;
    struct spt_last_place at = spt_last_place_later(&r->place, sounded ? platform_timer_ms() - r->place_ms : 0);
    if (!sounded && at.state == spt_rec_session_playing) at.state = spt_rec_session_paused;
    return at;
}

// --- What the PCs are shown of the playback (screen/session.rs's snapshot), made anew at each change

// With the app's lock not held.
static void app_shown_changed(struct app_run *r) {
    platform_mutex_lock(&r->app->lock);
    r->shown_changes++;
    platform_mutex_unlock(&r->app->lock);
    retry_ready_tell(r->shown_ready);
}

void spt_unplayed_text(const struct librespot_player_event *e, struct buf *out) {
    const str name = e->audio_item != nullptr ? e->audio_item->name : (str){0};
    if (name.len > 0) {
        buf_format(out, "\"%.*s\" can't be played now, so it is skipped", (int)name.len, name.ptr);
    } else {
        buf_put(out, STR("A song can't be played now, so it is skipped"));
    }
}

// How long it is said, and how many in a row may start the next radio: with the way to Spotify down every song fails,
// and radio after radio would be asked for.
#define APP_UNPLAYED_SHOWN_MS ((uint64_t)15 * 1000)
#define APP_UNPLAYED_MOST 3U
// How often what the next session takes along is kept, at most.
#define APP_CARRIED_MS ((uint64_t)30 * 1000)
// How long the end of ix waits for the shared screen's last change to be kept.
#define APP_SCREEN_KEPT_MS ((uint64_t)1000)

// A song that can't be played: Spirc goes on to the one after it. Said to him, and when nothing follows one that was to
// play, the next radio's thread takes it as one that ended.
static void app_unplayed(struct app_run *r, const struct librespot_player_event *e) {
    if (e->kind == librespot_player_playing) r->unplayed = 0;
    if (e->kind != librespot_player_unavailable) return;
    struct buf text;
    buf_init(&text, r->app->a);
    spt_unplayed_text(e, &text);
    spt_session_problem_wait(spt_problem_command, buf_str(&text), APP_UNPLAYED_SHOWN_MS);
    buf_drop(&text);
    if (e->track && e->value && r->unplayed < APP_UNPLAYED_MOST) {
        r->unplayed++;
        (void)platform_queue_send(r->ended, &e->track_id);
    }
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

STATUS static enum status app_report(void *ctx, str event, struct error *err) {
    struct app_run *r = ctx;
    struct buf report;
    buf_init(&report, r->app->a);
    buf_put(&report, event);
    if (platform_queue_send(r->reports, &report)) return status_ok;
    buf_drop(&report);
    error_set(err, "the session has stopped");
    return status_failed;
}

static void app_reports_run(void *arg) {
    struct app_run *r = arg;
    struct buf report;
    while (platform_queue_recv(r->reports, &report)) {
        struct error err;
        if (spt_play_report_post(&r->post, buf_str(&report), &err) != status_ok) {
            spt_log(spt_log_warn, "Spotify wasn't told of a play: %s", error_text(&err).ptr);
        }
        buf_drop(&report);
    }
    platform_mutex_lock(&r->app->lock);
    r->goodbyes--;
    platform_mutex_unlock(&r->app->lock);
    retry_ready_tell(r->app->told);
}

// The player's events, as streaming.rs's player_event_task takes them.
static void app_events_run(void *arg) {
    struct app_run *r = arg;
    struct spt_session_app *app = r->app;
    struct librespot_player_event e;
    while (platform_queue_recv(r->events, &e)) {
        platform_mutex_lock(&app->lock);
        // a song that stops as it plays, as when another device takes over: the event doesn't say where it was
        const bool cut = e.kind == librespot_player_stopped && r->placed && r->place.state == spt_rec_session_playing;
        struct spt_last_place cut_at = spt_last_place_cut(&r->place, platform_timer_ms() - r->place_ms);
        const bool shown = spt_shown_told(&r->shown, &e, platform_unix_ms());
        if (r->shown.track_uri.len > 0 || e.kind == librespot_player_stopped) r->loads = false;
        platform_mutex_unlock(&app->lock);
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
        platform_mutex_unlock(&app->lock);
        if (e.kind == librespot_player_track_changed) r->song_ms = e.audio_item != nullptr ? e.audio_item->duration_ms : 0;
        spt_play_report_handle(&r->report, &e, describe.context_uri);
        spt_history_handle(&r->history, &e, &describe);
        struct spt_last_place place;
        struct buf uri;
        buf_init(&uri, &arena.allocator);
        bool placed = spt_last_place_of(&e, was, &uri, &place);
        if (!placed && cut) {
            buf_put(&uri, cut_at.current_uri); // changed by this thread alone
            cut_at.current_uri = buf_str(&uri);
            place = cut_at;
            placed = true;
        }
        if (placed) {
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
            retry_ready_tell(r->carried_ready); // until when it sounds
        }
        // once its place is recorded: a release or a PC that takes over at this begins there
        spt_not_yet_event(&app->not_yet, &e, platform_timer_ms());
        app_moved(app);
        bool quiet = false;
        if (spt_session_quiet_of(&e, &quiet)) {
            platform_mutex_lock(&app->lock);
            app->playing = !quiet;
            platform_mutex_unlock(&app->lock);
        }
        if (e.kind == librespot_player_playing) spt_session_problem_clear(spt_problem_radio_stopped);
        app_ended(r, &e);
        app_unplayed(r, &e);
        if (shown) app_shown_changed(r); // once the last session's place is recorded: where it left off is read there
        if (e.kind == librespot_player_playing && spt_session_unheard(true, known, heard.len)) {
            app_pause(r, "No PC plays the session aloud");
        }
        alloc_arena_finish(&arena);
        librespot_player_event_drop(&e);
    }
}

// follow.rs's watch: each cluster Spotify pushes, followed, and the radio's place moved on when Spotify plays inside it
// while the session follows.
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
                platform_mutex_lock(&app->lock);
                const bool record = spt_follow_handle(&r->follow, &v, buf_str(&app->device_name),
                                                      have ? &saved : nullptr, now, &place) &&
                                    !r->ending;
                if (record) {
                    place.current_uri = alloc_str(&arena.allocator, place.current_uri);
                }
                platform_mutex_unlock(&app->lock);
                if (record && spt_last_session_record_place(&place, r->asks, &err) != status_ok) {
                    spt_log(spt_log_warn, "The radio's place wasn't moved on: %s", error_text(&err).ptr);
                }
                app_moved(app);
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
    struct spt_session_app *app = r->app;
    librespot_spirc_run(r->spirc);
    platform_mutex_lock(&app->lock);
    r->goodbyes--;
    if (!r->ending) { // its connection ended of itself
        app->lost = r->turn;
        app->moved++;
    }
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told);
}

static void app_volume_kept(void *ctx, uint16_t volume) {
    struct app_run *r = ctx;
    platform_mutex_lock(&r->app->lock);
    r->app->volume = volume;
    platform_mutex_unlock(&r->app->lock);
    spt_cast_server_volume(r->app->cast, volume);
    retry_ready_tell(r->carried_ready);
    spt_log(spt_log_info, "The session's volume is %u", (unsigned)volume);
}

static bool app_web_idle(void *ctx) {
    struct spt_session_app *app = ctx;
    platform_mutex_lock(&app->lock);
    const bool idle = app->web_calls == 0;
    platform_mutex_unlock(&app->lock);
    return idle;
}

static str app_copied(struct allocator *a, str s) {
    return s.len > 0 ? alloc_str(a, s) : STR("");
}

static struct spt_rec_kept_playback app_on_copy(const struct spt_rec_kept_playback *on, struct allocator *a) {
    struct spt_rec_kept_playback copy = *on;
    copy.context_uri = app_copied(a, on->context_uri);
    copy.song_uri = app_copied(a, on->song_uri);
    copy.shuffle_first = app_copied(a, on->shuffle_first);
    copy.queue.items = ALLOC_ZEROED(a, str, on->queue.len + 1);
    for (size_t i = 0; i < on->queue.len; i++) copy.queue.items[i] = app_copied(a, on->queue.items[i]);
    return copy;
}

// The arena's strings are on's from here on, those before let go of. Under the app's lock.
static void app_on_put(struct app_run *r, const struct spt_rec_kept_playback *on) {
    struct alloc_arena arena;
    alloc_arena_init(&arena, r->app->a);
    const struct spt_rec_kept_playback copy = app_on_copy(on, &arena.allocator);
    alloc_arena_finish(&r->on_arena);
    r->on_arena = arena;
    r->on = copy;
    r->on_changes++;
}

// From Spirc's thread, as what plays on changes.
static void app_on_kept(void *ctx, const struct librespot_spirc_kept *kept) {
    struct app_run *r = ctx;
    platform_mutex_lock(&r->app->lock);
    if (kept == nullptr) { // another device has the playback, and the queue with it
        r->on.queue.len = 0;
        r->on.queue_plays = false;
        r->on_changes++;
    } else {
        struct spt_rec_kept_playback on = {.context_uri = kept->context_uri,
                                      .song_uri = kept->song_uri,
                                      .queue = {.items = (str *)kept->queue, .len = kept->queue_count}, // only read
                                      .queue_plays = kept->queue_plays,
                                      .shuffle = kept->shuffle,
                                      .shuffle_seed = kept->shuffle_seed,
                                      .shuffle_first = kept->shuffle_first,
                                      .repeat = kept->repeat,
                                      .repeat_song = kept->repeat_track};
        if (on.queue_plays && r->on.queue_plays && str_eq(on.queue.items[0], r->on.queue.items[0])) {
            on.queue_ms = r->on.queue_ms;
            on.queue_state = r->on.queue_state;
        } else if (r->place.state != spt_rec_session_paused) { // it loads still, and tells where it is once it plays
            on.queue_state = spt_rec_session_playing;
        }
        app_on_put(r, &on);
    }
    platform_mutex_unlock(&r->app->lock);
    retry_ready_tell(r->carried_ready);
}

// Where the queue's song that plays is now, which the last session's record doesn't say of a list without a context.
// Under the app's lock.
static void app_on_place(struct app_run *r) {
    if (r->ending || !r->on.queue_plays || !r->placed || !str_eq(r->place.current_uri, r->on.queue.items[0])) return;
    const struct spt_last_place at = app_place_now(r);
    if (spt_last_place_stands(r->on.queue_state, r->on.queue_ms, &at)) return;
    r->on.queue_ms = at.progress_ms;
    r->on.queue_state = at.state;
}

// The library's answers left for the next session on this PC, so that a release asks Spotify for none of it again. Their
// name, for the record; 0: they aren't left.
static int64_t app_library_leave(struct spt_session_app *app) {
    const str path = buf_str(&app->library_file);
    if (path.len == 0) return 0;
    const int64_t name = platform_unix_ms();
    struct buf text;
    buf_init(&text, app->a);
    spt_budget_kept_give(app->budget, name, &text);
    struct error err;
    const bool left = platform_file_replace_unsynced(path, buf_str(&text), &err) == status_ok;
    if (!left) spt_log(spt_log_warn, "The library wasn't left for the next session: %s", error_text(&err).ptr);
    buf_drop(&text);
    return left ? name : 0;
}

static void app_library_take(struct spt_session_app *app, int64_t name) {
    const str path = buf_str(&app->library_file);
    if (path.len == 0 || name == 0) return;
    struct buf text;
    buf_init(&text, app->a);
    size_t count = 0;
    struct error err;
    const bool there = platform_file_read(path, &text, &err) == status_ok;
    if (!there || spt_budget_kept_take(app->budget, name, buf_str(&text), &count, &err) != status_ok) {
        spt_log(spt_log_info, "The library is asked for anew, as the last session's answers aren't here: %s",
                error_text(&err).ptr);
    } else {
        spt_log(spt_log_info, "The session goes on with %zu of the library's answers", count);
    }
    buf_drop(&text);
}

// They serve once: what this session changes isn't in them, should it crash. Not before it has started: a start that failed,
// or that a release cut short, leaves them to the next.
static void app_library_taken(const struct spt_session_app *app) {
    const str path = buf_str(&app->library_file);
    struct error err;
    if (path.len > 0 && platform_file_exists(path) && platform_file_remove(path, &err) != status_ok) {
        spt_log(spt_log_warn, "The library's answers stay in their file: %s", error_text(&err).ptr);
    }
}

// A song by its uri, without the texts of one, which would be the uri's. False: it names none.
static bool app_song_of(str uri, struct librespot_spotify_uri *song) {
    struct librespot_spotify_uri read;
    struct error why;
    if (librespot_spotify_uri_read(uri, &read, &why) != status_ok) return false;
    *song = (struct librespot_spotify_uri){.kind = read.kind};
    memcpy(song->id, read.id, sizeof song->id);
    return song->kind == librespot_uri_track || song->kind == librespot_uri_episode;
}

// Whether rest is of the song that uri names.
static bool app_rest_of(const struct app_rest *rest, str uri) {
    struct librespot_spotify_uri song;
    return rest->until_ms != 0 && app_song_of(uri, &song) && song.kind == rest->cast.song.kind &&
           memcmp(song.id, rest->cast.song.id, sizeof song.id) == 0;
}

// The place in the song it leaves the PCs at.
static int64_t app_rest_at(const struct app_rest *rest) {
    return (int64_t)(rest->cast.frame * 1000 / LIBRESPOT_SAMPLE_RATE);
}

// As the session stops: a song that plays is sent ahead, for the PCs to play while no session is there.
static void app_rest_make(struct spt_session_app *app) {
    app->rest = (struct app_rest){.own = true};
    if (!spt_cast_server_ahead(app->cast, &app->rest.cast)) return;
    const int64_t left_ms = (app->rest.cast.until_us - spt_cast_now_us()) / 1000;
    app->rest.until_ms = platform_unix_ms() + left_ms;
    spt_log(spt_log_info, "The PCs have the song's next %lld ms", (long long)left_ms);
}

// As the session starts, and is to play: whether the PCs keep what they have from the one before, as this PC's clock
// stamped it and their speakers are open still. What is played here follows on it. The song that one played on to *at
// (its uri; none: it had ended) begins where the PCs should be sent it now, had there been no stop.
static bool app_rest_take(struct spt_session_app *app, str uri, uint32_t *at) {
    const struct app_rest rest = app->rest;
    app->rest = (struct app_rest){};
    const int64_t end = app_rest_at(&rest);
    const bool same = app_rest_of(&rest, uri);
    if (rest.until_ms == 0 || (same && !rest.own && (int64_t)*at != end)) return false; // it has played on since
    const int64_t left_ms = rest.until_ms - platform_unix_ms();
    const int64_t apart_ms = left_ms - (rest.cast.until_us - spt_cast_now_us()) / 1000;
    const bool here = apart_ms < APP_REST_CLOCK_MS && apart_ms > -APP_REST_CLOCK_MS && left_ms > -APP_REST_OVER_MS;
    if (same) {
        const int64_t before = here ? left_ms : left_ms + SPT_CAST_BUFFER_MS;
        const int64_t least = here ? APP_REST_BACK_MS : 0;
        const int64_t from = end - (before > least ? before : least);
        *at = from > 0 ? (uint32_t)from : 0;
    }
    if (here) spt_cast_server_begins(app->cast, &rest.cast, uri.len == 0);
    return here;
}

// What the next session takes along, on whichever PC and after a release: its volume, and what was asked of Spotify's Web
// API, so that ten releases in an hour ask no more than one does. Kept when it changed, and as the session ends; false
// when nothing had changed.
static bool app_carried_keep(struct app_run *r, bool last) {
    struct spt_session_app *app = r->app;
    struct spt_budget_sent sent;
    spt_budget_give(app->budget, &sent);
    struct alloc_arena arena;
    alloc_arena_init(&arena, app->a);
    platform_mutex_lock(&app->lock);
    const uint16_t volume = app->volume;
    const uint64_t changes = r->on_changes;
    const int64_t until = r->sounds_until_ms;
    app_on_place(r);
    struct spt_rec_kept_playback on = app_on_copy(&r->on, &arena.allocator);
    platform_mutex_unlock(&app->lock);
    const int64_t library = last ? app_library_leave(app) : 0;
    const bool rests = last && app->rest.until_ms != 0;
    if (volume == r->carried_volume && sent.changes == r->carried_changes && changes == r->carried_on &&
        until == r->carried_until && library == 0 && !rests) {
        alloc_arena_finish(&arena);
        return false;
    }
    struct spt_rec_cast_rest rest = {};
    if (rests) {
        struct buf uri;
        buf_init(&uri, &arena.allocator);
        librespot_spotify_uri_write(&app->rest.cast.song, &uri);
        rest = (struct spt_rec_cast_rest){.song_uri = buf_str(&uri),
                                          .frame = app->rest.cast.frame,
                                          .until_us = app->rest.cast.until_us,
                                          .until_ms = app->rest.until_ms,
                                          .stream = app->rest.cast.stream};
    }
    const struct spt_rec_carried carried = {.has_volume = true,
                                            .library_ms = library,
                                            .playback = &on,
                                            .has_sounds_until_ms = true,
                                            .sounds_until_ms = until,
                                            .rest = rests ? &rest : nullptr,
                                            .volume = volume,
                                            .asked_at_ms = {.items = sent.at_ms, .len = sent.count},
                                            .refused_until_ms = sent.refused_until_ms};
    struct error err;
    const enum status kept = spt_carried_record(&carried, r->asks, &err);
    alloc_arena_finish(&arena);
    if (kept != status_ok) {
        if (!r->carried_failed) {
            spt_log(spt_log_warn, "The volume and what was asked of Spotify weren't kept: %s", error_text(&err).ptr);
        }
        r->carried_failed = true;
        return true;
    }
    r->carried_failed = false;
    r->carried_volume = volume;
    r->carried_changes = sent.changes;
    r->carried_on = changes;
    r->carried_until = until;
    return true;
}

// Whether the volume or what plays, and until when, has changed since it was kept. What was asked of Spotify waits for
// the next look.
static bool app_carried_due(void *ctx) {
    struct app_run *r = ctx;
    platform_mutex_lock(&r->app->lock);
    const bool due = r->app->volume != r->carried_volume || r->on_changes != r->carried_on ||
                     r->sounds_until_ms != r->carried_until;
    platform_mutex_unlock(&r->app->lock);
    return due;
}

// Whether the music sounds and what is kept says that it doesn't, or won't by the next look: the other PC would leave
// it paused.
static bool app_carried_silent(void *ctx) {
    struct app_run *r = ctx;
    const int64_t next = platform_unix_ms() + (int64_t)APP_CARRIED_MS;
    platform_mutex_lock(&r->app->lock);
    const bool longer = r->sounds_until_ms > r->carried_until;
    platform_mutex_unlock(&r->app->lock);
    return longer && r->carried_until <= next && !r->carried_failed;
}

// At once, as this PC may crash the next moment, but no more often than every APP_CARRIED_MS. The music's beginning
// doesn't wait for that: a new list is kept as it is loaded, a moment before it sounds.
static void app_carried_run(void *arg) {
    struct app_run *r = arg;
    struct error none;
    while (!retry_stopped(r->stop)) {
        (void)retry_ready_wait(r->carried_ready, STR("a change of what plays"), APP_CARRIED_MS, r->stop,
                               app_carried_due, r, &none);
        if (!retry_stopped(r->stop) && app_carried_keep(r, false)) { // the stop keeps it itself
            (void)retry_ready_wait(r->carried_ready, STR("the music's beginning"), APP_CARRIED_MS, r->stop,
                                   app_carried_silent, r, &none);
        }
    }
}

// Before the run asks anything of Spotify. It is asked for again until this long after the first try began, as what the
// session before kept is written over half a minute from now; when it can't be read then, this ix's own of its last run stays.
#define APP_CARRIED_READ_MS 20'000U
static void app_carried_take(struct app_run *r) {
    struct spt_session_app *app = r->app;
    struct spt_rec_carried carried;
    bool found = false;
    struct error err;
    const uint64_t until = platform_timer_ms() + APP_CARRIED_READ_MS;
    while (spt_carried_read(app->a, &carried, &found, r->asks, &err) != status_ok) {
        if (platform_timer_ms() >= until || !retry_pause(r->asks, APP_AGAIN_FIRST_MS)) {
            spt_log(spt_log_warn, "The volume and what was asked of Spotify before weren't read: %s",
                    error_text(&err).ptr);
            return;
        }
    }
    struct spt_budget_sent sent = {.refused_until_ms = carried.refused_until_ms};
    for (size_t i = 0; i < carried.asked_at_ms.len && sent.count < SPT_BUDGET_SENT_MAX; i++) {
        sent.at_ms[sent.count++] = carried.asked_at_ms.items[i];
    }
    if (found) {
        spt_budget_take(app->budget, &sent);
        platform_mutex_lock(&app->lock);
        if (carried.has_volume && carried.volume <= UINT16_MAX) app->volume = (uint16_t)carried.volume;
        r->carried_volume = app->volume;
        if (carried.playback != nullptr) app_on_put(r, carried.playback);
        if (carried.has_sounds_until_ms) r->sounds_until_ms = carried.sounds_until_ms;
        else app_sounds(r, 0); // as an ix before this one went on
        platform_mutex_unlock(&app->lock);
        spt_budget_give(app->budget, &sent);
        r->carried_changes = sent.changes;
        spt_log(spt_log_info, "The session goes on at volume %u, after %zu requests to Spotify in the last hour",
                (unsigned)r->carried_volume, sent.count);
        app_library_take(app, carried.library_ms);
        const struct spt_rec_cast_rest *rest = carried.rest;
        if (rest != nullptr && rest->until_ms > app->rest.until_ms) {
            struct app_rest left = {
                .cast = {.frame = rest->frame, .until_us = rest->until_us, .stream = rest->stream},
                .until_ms = rest->until_ms};
            if (app_song_of(rest->song_uri, &left.cast.song)) app->rest = left;
        }
    }
    lang_clear(app->a, &spt_rec_carried_desc, &carried);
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
    if (r->player != nullptr) {
        librespot_player_free(r->player); // closes the events' queue: their thread ends
    }
    if (r->events_thread != nullptr) {
        platform_thread_join(r->events_thread);
    }
    spt_history_stop(&r->history);
    if (r->reports_thread != nullptr) {
        platform_queue_close(r->reports);
        platform_thread_join(r->reports_thread);
    }
    if (r->reports != nullptr) {
        platform_queue_unref(r->reports);
    }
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
        if (r->shown_thread != nullptr) platform_thread_join(r->shown_thread);
        if (r->session != nullptr) librespot_session_shutdown(r->session); // and what waits on its own connection
        if (r->next_thread != nullptr) platform_thread_join(r->next_thread);
        if (r->keeper_thread != nullptr) platform_thread_join(r->keeper_thread);
        if (r->carried_thread != nullptr) platform_thread_join(r->carried_thread);
        // the relay's calls on both, ended by that, are out of them before they are freed
        struct error waited;
        while (retry_ready_wait(r->app->web_idle, STR("the relay's calls to end"), 10000, nullptr, app_web_idle,
                                r->app, &waited) != status_ok) {
            spt_log(spt_log_warn, "%s", waited.text);
        }
    }
    platform_mutex_lock(&r->app->lock); // nothing is left to cut short
    r->app->cut = nullptr;
    platform_mutex_unlock(&r->app->lock);
    if (r->session != nullptr) {
        librespot_session_close(r->session);
    }
    if (r->http != nullptr) {
        librespot_http_free(r->http);
    }
    spt_history_drop(&r->history);
    spt_play_report_drop(&r->report);
    spt_follow_drop(&r->follow);
    spt_shown_drop(&r->shown);
    retry_ready_free(r->shown_ready);
    retry_ready_free(r->carried_ready);
    if (r->ended != nullptr) platform_queue_unref(r->ended);
    buf_drop(&r->place_uri);
    alloc_arena_finish(&r->on_arena);
    buf_drop(&r->session_id);
    buf_drop(&r->device_id);
    retry_stop_free(r->asks);
    retry_stop_free(r->stop);
    ALLOC_DROP(r->app->a, r, 1);
}

// What the run's Web API requests go through.
static struct spt_web_session app_web(const struct app_run *r) {
    return (struct spt_web_session){
        .http = r->http, .sign_in = r->app->sign_in, .budget = r->app->budget, .stop = r->stop};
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
    const struct spt_rec_kept_playback on = app_on_copy(&r->on, a);
    platform_mutex_unlock(&app->lock);

    bool own = false;
    if (!out.following) {
        struct spt_rec_last_session saved;
        bool have = false;
        struct error err;
        if (spt_last_session_read(a, &saved, &have, r->stop, &err) != status_ok) have = false;
        // the session's own player plays the session, or the session is where it left off
        own = own_uri.len > 0 && have && spt_last_session_holds(&saved, own_uri);
        out.left_off = !own;
        struct librespot_load_request next = {
            .shuffle = shuffle, .repeat = repeat_context, .repeat_track = repeat_track};
        bool then_next = false;
        if (!own && have && spt_last_session_resume(&saved, &next, &then_next)) { // as it is loaded again
            (void)spt_last_session_plays_on(&saved, &on, &next, &then_next);
        }
        track_uri = own ? own_uri : have && saved.has_current_uri ? saved.current_uri : STR("");
        p.context_uri = have && saved.has_context_uri ? saved.context_uri : STR("");
        p.progress_ms = own ? own_at : have ? saved.progress_ms : 0;
        p.is_playing = own && own_playing;
        p.shuffle = next.shuffle;
        p.repeat_context = next.repeat;
        p.repeat_track = next.repeat_track;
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
    } else {
        k->queue_again_ms = 0; // nothing to ask it for: the thread waits for a change again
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

STATUS static enum status app_next_songs(void *ctx, const struct librespot_spotify_uri *songs, size_t count,
                                         struct buf *out, struct error *err) {
    const struct app_run *r = ctx;
    return librespot_tracks_web_json(r->http, songs, count, out, err);
}

STATUS static enum status app_next_ids(void *ctx, str seed_uri, struct buf *out, struct error *err) {
    const struct app_run *r = ctx;
    return spt_relay_spotify_radio(r->session, seed_uri, out, err);
}

STATUS static enum status app_next_load(void *ctx, const struct librespot_load_request *load, struct error *err) {
    struct app_run *r = ctx;
    enum status st = status_ok;
    platform_mutex_lock(&r->app->lock);
    // Spirc goes only once ending is said. The radio is recorded: a PC that takes the session starts it.
    if (!r->ending) {
        r->loads = true;
        r->asked = false;
        st = librespot_spirc_command(r->spirc,
                                     &(struct librespot_spirc_order){.kind = librespot_spirc_load, .load = load}, err);
    }
    platform_mutex_unlock(&r->app->lock);
    return st;
}

static void app_next_run(void *arg) {
    struct app_run *r = arg;
    const struct spt_next_from from = {.a = r->app->a,
                                       .stop = r->stop,
                                       .ctx = r,
                                       .now = app_next_now,
                                       .web = app_next_web,
                                       .songs = app_next_songs,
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
                                         .stop = r->stop,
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

// Whether it is past until_ms (0: it never is), so that nothing is done any more: music a person asked for, and was told
// didn't come, doesn't begin by itself later.
static bool app_too_late(uint64_t until_ms, struct error *err) {
    if (until_ms == 0 || platform_timer_ms() <= until_ms) return false;
    error_set(err, "it was asked for too long ago");
    return true;
}

// The last session, loaded into Spirc where the PC before left it (restore_session, at each start): the same
// track and place, playing or paused as it was, and on to the next song when its own had played out. Where nothing has
// sounded for a while, as when a PC slept, had no network or went without a word, no music begins by itself: a song that
// played is paused, and after one that had played out nothing is loaded until a PC asks for it.
//
// Where a PC asked for it, it fails when there is nothing to resume, or past until_ms.
enum app_resume_for : uint8_t {
    app_resume_start, // the session starts
    app_resume_press, // a PC pressed what is about the song it left off at: it is loaded for that, and stays paused
    app_resume_play,  // a PC pressed play
};
STATUS static enum status app_resume(struct spt_session_app *app, struct app_run *r, enum app_resume_for what,
                                     uint64_t until_ms, struct error *err) {
    const bool play = what == app_resume_play, asked = what != app_resume_start;
    struct spt_rec_last_session saved;
    bool found = false;
    struct error why;
    if (spt_last_session_read(app->a, &saved, &found, r->asks, &why) != status_ok) {
        error_set(err, "the last session couldn't be read, so nothing resumes: %s", why.text);
        return status_failed;
    }
    enum status st = status_ok;
    struct alloc_arena arena;
    alloc_arena_init(&arena, app->a);
    struct librespot_load_request load;
    bool then_next = false;
    if (app_too_late(until_ms, err)) { // the read waits for the database, which may have no PC for a while
        st = status_failed;
    } else if (found && spt_last_session_resume(&saved, &load, &then_next)) {
        platform_mutex_lock(&app->lock);
        const struct spt_rec_kept_playback on = app_on_copy(&r->on, &arena.allocator);
        const bool silent = what == app_resume_press || (!play && platform_unix_ms() > r->sounds_until_ms);
        platform_mutex_unlock(&app->lock);
        enum spt_rec_session_state state = spt_last_session_plays_on(&saved, &on, &load, &then_next);
        const bool waits = silent && then_next;
        if (silent && load.start_playing) {
            if (!asked) {
                spt_log(spt_log_info,
                        "The last session's music doesn't go on by itself: none is known to have sounded just now");
            }
            load.start_playing = false;
            if (!then_next) state = spt_rec_session_paused;
        }
        if (play) load.start_playing = true;
        const str first = load.queue_plays ? load.queue[0] : load.playing_track.text;
        const bool rests = !asked && load.start_playing &&
                           app_rest_take(app, then_next ? STR("") : first, &load.seek_to);
        const str at = first.len > 0 ? first : STR("its start");
        const char *how = rests ? "playing on" : load.start_playing ? "playing" : "paused";
        if (then_next) how = waits ? "played out: loaded once somebody presses play" : "on to the next song";
        spt_log(spt_log_info, "Resuming the last session at %.*s, %u ms, %s%s%s%s, a queue of %zu", (int)at.len, at.ptr,
                (unsigned)load.seek_to, how, load.shuffle ? ", shuffled" : "", load.repeat ? ", repeating" : "",
                load.repeat_track ? ", the song over and over" : "", load.queue_count);
        platform_mutex_lock(&app->lock);
        if (!play) r->place.state = state;
        r->loads = !waits;
        r->asked = asked;
        platform_mutex_unlock(&app->lock);
        if (load.start_playing && !waits && !rests) spt_cast_server_soon(app->cast);
        // A song from its start is fetched while Spirc connects still: its load takes it over, however far it is.
        struct librespot_spotify_uri song;
        if (load.start_playing && load.seek_to == 0 && !then_next && first.len > 0 &&
            librespot_spotify_uri_read(first, &song, &why) == status_ok) {
            librespot_player_preload(r->player, &song);
        }
        if (!waits) {
            const struct librespot_spirc_order order = {.kind = librespot_spirc_load, .value = asked, .load = &load};
            st = librespot_spirc_command(r->spirc, &order, err);
        }
        if (st == status_ok && then_next && !waits) {
            platform_mutex_lock(&app->lock);
            r->resumed_ended = true;
            platform_mutex_unlock(&app->lock);
            // a list that ended with "stop" begins anew when he presses play; else the next radio starts
            const bool anew = play && spt_last_continue_mode(saved.continue_mode) == spt_continue_stop;
            st = librespot_spirc_command(
                r->spirc, &(struct librespot_spirc_order){.kind = librespot_spirc_next, .value = anew}, err);
        }
    } else if (asked) {
        error_set(err, "nothing to resume");
        st = status_failed;
    }
    lang_clear(app->a, &spt_rec_last_session_desc, &saved);
    alloc_arena_finish(&arena);
    return st;
}

// The words with a value ("volume/45"), as orders to Spirc, two at most; none: it is no such word.
static size_t app_steer_value(str what, struct librespot_spirc_order orders[2]) {
    const size_t at = str_find(what, STR("/"));
    if (at >= what.len) return 0;
    const str word = str_slice(what, 0, at), value = str_slice(what, at + 1, what.len - at - 1);
    uint32_t n = 0;
    bool number = value.len > 0 && value.len < 10;
    for (size_t i = 0; number && i < value.len; i++) {
        number = value.ptr[i] >= '0' && value.ptr[i] <= '9';
        n = n * 10 + (uint32_t)(value.ptr[i] - '0');
    }
    if (str_eq(word, STR("volume")) && number && n <= 100) {
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_set_volume,
                                                   .volume = (uint16_t)((n * LIBRESPOT_MAX_VOLUME + 50) / 100)};
        return 1;
    }
    if (str_eq(word, STR("seek")) && number) {
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_set_position, .position_ms = n};
        return 1;
    }
    if (str_eq(word, STR("shuffle"))) {
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_shuffle, .value = str_eq(value, STR("on"))};
        return 1;
    }
    if (str_eq(word, STR("repeat"))) {
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_repeat,
                                                   .value = str_eq(value, STR("context"))};
        orders[1] = (struct librespot_spirc_order){.kind = librespot_spirc_repeat_track,
                                                   .value = str_eq(value, STR("track"))};
        return 2;
    }
    return 0;
}

// What a PC starts, loaded into Spirc as Spotify's own word to play it would be, but shuffle and repeat stay as they stand. With
// nobody to hear it, it waits at its start.
STATUS static enum status app_start_load(struct app_run *r, const struct spt_last_start *start, str song, bool unheard,
                                         struct error *err) {
    struct librespot_load_request load = {.is_tracks = start->is_tracks,
                                          .context_uri = start->context_uri,
                                          .tracks = start->uris,
                                          .track_count = start->uri_count,
                                          .start_playing = !unheard,
                                          .context_options = librespot_load_options_options};
    platform_mutex_lock(&r->app->lock);
    load.shuffle = r->shown.shuffle;
    load.repeat = r->shown.repeat_context;
    load.repeat_track = r->shown.repeat_track;
    r->loads = true;
    r->asked = true;
    platform_mutex_unlock(&r->app->lock);
    if (song.len > 0) {
        load.playing_track = (struct librespot_playing_track){.by = librespot_playing_track_uri, .text = song};
    } else if (load.shuffle) { // its first, or it would begin with any
        load.playing_track = (struct librespot_playing_track){.by = librespot_playing_track_index};
    }
    if (!unheard) spt_cast_server_soon(r->app->cast);
    // The song it begins with is fetched while Spirc looks the list up still, as app_resume has it.
    const str first = song.len == 0 && start->is_tracks ? start->uris[0] : song;
    struct librespot_spotify_uri id;
    struct error why;
    if (!unheard && first.len > 0 && librespot_spotify_uri_read(first, &id, &why) == status_ok) {
        librespot_player_preload(r->player, &id);
    }
    const struct librespot_spirc_order order = {.kind = librespot_spirc_load, .value = true, .load = &load};
    return librespot_spirc_command(r->spirc, &order, err);
}

// A PC starts a playback, told as Spotify's Web API is (PUT me/player/play): a context or songs, and the one to begin with. It
// is loaded where load says so, else written down: the last session is that one from here on. One that names neither resumes,
// and starts none.
STATUS static enum status app_start_of(struct app_run *r, str json, bool load, bool unheard, struct error *err) {
    struct alloc_arena arena;
    alloc_arena_init(&arena, r->app->a);
    struct decl_json_doc doc;
    if (decl_json_parse(json, &doc, &arena.allocator, err) != status_ok) {
        alloc_arena_finish(&arena);
        return status_failed;
    }
    struct strs uris;
    strs_init(&uris, &arena.allocator);
    struct spt_last_start start = {0};
    const struct decl_json root = decl_json_root(&doc);
    struct decl_json_items it = decl_json_items(decl_json_get(root, STR("uris")));
    str key, uri, song = STR("");
    struct decl_json item;
    while (decl_json_next(&it, &key, &item)) {
        if (decl_json_str_of(item, &uri)) strs_push(&uris, uri);
    }
    start.is_tracks = uris.len > 0;
    start.uris = uris.items;
    start.uri_count = uris.len;
    (void)decl_json_str_of(decl_json_get(decl_json_get(root, STR("offset")), STR("uri")), &song);
    enum status st = status_ok;
    if (start.is_tracks || decl_json_str_of(decl_json_get(root, STR("context_uri")), &start.context_uri)) {
        st = load ? app_start_load(r, &start, song, unheard, err) : spt_last_session_record_start(&start, r->asks, err);
    }
    strs_drop(&uris);
    decl_json_doc_drop(&doc);
    alloc_arena_finish(&arena);
    return st;
}

// spt_steer: the session's own player told, whatever Spotify plays elsewhere. A song is on it only while Spotify counts
// it as the active player: once another took over, or nothing played for a quarter of an hour, it has none, and the PCs
// show the one it left off at, paused. Play loads that one. So does any other press, which finds it paused; but not
// while another device plays, as that would stop. The one that loads as the session has just started counts as well,
// but for play: a pause then is no less a pause.
STATUS static enum status app_steer(struct spt_session_app *app, struct app_run *r, struct app_ask *ask) {
    if (app_too_late(ask->until_ms, ask->err)) return status_failed;
    spt_cast_server_look(app->cast);
    platform_mutex_lock(&app->lock);
    const enum librespot_spirc_active active = librespot_spirc_active(r->spirc);
    const bool elsewhere = active != librespot_spirc_active_nobody && active != librespot_spirc_active_this;
    const bool on = r->shown.track_uri.len > 0, playing = r->shown.is_playing;
    const bool loads = r->loads && (r->asked || !elsewhere);
    const bool unheard = spt_session_unheard(true, app->heard_known, app->heard.len);
    platform_mutex_unlock(&app->lock);
    const str starts = STR(SPT_STEER_START);
    if (str_starts_with(ask->what, starts)) {
        if (unheard) ask->how = spt_steered_unheard;
        return app_start_of(r, str_slice(ask->what, starts.len, ask->what.len - starts.len), true, unheard, ask->err);
    }
    struct librespot_spirc_order orders[2] = {};
    size_t count = 1;
    bool can = on || loads, pauses = false;
    if (str_eq(ask->what, STR("play"))) {
        if (unheard) { // it would be paused again at once
            ask->how = spt_steered_unheard;
            return status_ok;
        }
        if (!on) return app_resume(app, r, app_resume_play, ask->until_ms, ask->err);
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_play};
    } else if (str_eq(ask->what, STR("pause"))) {
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_pause};
        can = playing || loads;
        pauses = true;
    } else if (str_eq(ask->what, STR("next"))) {
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_next};
    } else if (str_eq(ask->what, STR("previous"))) {
        orders[0] = (struct librespot_spirc_order){.kind = librespot_spirc_prev};
    } else if ((count = app_steer_value(ask->what, orders)) == 0) {
        error_set(ask->err, SPT_STEER_UNKNOWN "\"%.*s\"", (int)ask->what.len, ask->what.ptr);
        return status_failed;
    }
    if (!can && !pauses && active != librespot_spirc_active_this) {
        if (active == librespot_spirc_active_another_playing) {
            error_set(ask->err, "another device plays now, and Space plays here");
            return status_failed;
        }
        if (app_resume(app, r, app_resume_press, ask->until_ms, ask->err) != status_ok) return status_failed;
        platform_mutex_lock(&app->lock);
        can = r->loads;
        platform_mutex_unlock(&app->lock);
    }
    if (!can) {
        ask->how = spt_steered_nothing;
        return status_ok;
    }
    enum status st = status_ok;
    for (size_t i = 0; st == status_ok && i < count; i++) st = librespot_spirc_command(r->spirc, &orders[i], ask->err);
    return st;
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

// Whether what lay on the house's log is in the database. Where a last session is there already, as after every update,
// nothing of before can come instead of it: the music isn't kept waiting until this run has looked at the log.
STATUS static enum status app_brought(struct app_run *r, struct error *err) {
    if (spt_brought_is()) return status_ok;
    struct allocator *a = r->app->a;
    struct spt_rec_last_session last;
    bool found = false;
    struct error why;
    const bool read = spt_last_session_read(a, &last, &found, r->asks, &why) == status_ok;
    if (read) lang_clear(a, &spt_rec_last_session_desc, &last);
    if (read && found) return status_ok;
    error_set(err, "the plays from before aren't in spotify-player's database yet");
    return status_failed;
}

// What a start needs besides Spotify's connection, got meanwhile on threads of their own: every release ends with a
// start, and the music waits for it.

// The client token, and the access token for the credentials that are kept: r's http keeps both. What isn't got is
// asked for again after the sign-in, which says why.
static void app_token_run(void *arg) {
    struct app_run *r = arg;
    struct buf token;
    buf_init(&token, platform_secret_heap());
    struct error ignored;
    if (librespot_client_token(r->http, &token, &ignored) == status_ok) {
        (void)!librespot_login5_auth_token(r->http, &token, &ignored);
    }
    buf_drop(&token);
}

// Spotify's list of its servers, which r's http keeps, and what the session before left.
struct app_left {
    struct app_run *r;
    enum status result;
    struct error err;
};
static void app_left_run(void *arg) {
    struct app_left *left = arg;
    struct buf host;
    buf_init(&host, left->r->app->a);
    uint16_t port = 0;
    struct error ignored;
    (void)!librespot_apresolve(left->r->http, librespot_endpoint_accesspoint, &host, &port, &ignored);
    buf_drop(&host);
    left->result = app_brought(left->r, &left->err);
    if (left->result == status_ok) app_carried_take(left->r);
}

// Spotify's own no to the sign-in, not one access point's.
static bool app_refused(const struct error *err) {
    const str why = error_text(err);
    return str_starts_with(why, STR(APP_REFUSED)) && !str_starts_with(why, STR(APP_REFUSED_HERE));
}

// The connection, signed in with stored; reusable: the credentials Spotify gave back. Spotify's one name for its access
// points leads to the nearest; where that doesn't answer, those of its list are tried in their order, as
// connect_with_retry does.
STATUS static enum status app_connect(struct app_run *r, uint64_t turn, const struct librespot_credentials *stored,
                                      struct librespot_credentials *reusable, struct error *err) {
    struct spt_session_app *app = r->app;
    const struct librespot_session_config session = {
        .device_id = buf_str(&r->device_id), .stand_in = app->config.ap_stand_in, .stop = r->stop};
    const struct librespot_access_point nearest = {.host = STR("ap.spotify.com"), .port = 443};
    if (librespot_session_connect(&session, &nearest, 1, stored, &r->session, reusable, err) == status_ok) {
        return status_ok;
    }
    if (app_refused(err)) return status_failed;
    enum status result = app_wanted(app, turn, err);
    struct buf hosts[3];
    struct librespot_access_point points[3] = {};
    size_t count = 0;
    for (size_t i = 0; i < 3; i++) buf_init(&hosts[i], app->a);
    for (; count < 3 && result == status_ok; count++) {
        result = librespot_apresolve(r->http, librespot_endpoint_accesspoint, &hosts[count], &points[count].port, err);
        points[count].host = buf_str(&hosts[count]);
    }
    if (result == status_ok) result = app_wanted(app, turn, err);
    if (result == status_ok) {
        result = librespot_session_connect(&session, points, count, stored, &r->session, reusable, err);
    }
    for (size_t i = 0; i < 3; i++) buf_drop(&hosts[i]);
    return result;
}

// lib.rs's start_app, session half, and new_connection: signed in, and playing as the Connect device. A stop meanwhile
// cuts it short.
STATUS static enum status app_run_start(struct spt_session_app *app, uint64_t turn, struct app_run **out,
                                        struct error *err) {
    struct allocator *a = app->a;
    struct app_run *r = ALLOC_ZEROED(a, struct app_run, 1);
    r->app = app;
    r->turn = turn;
    buf_init(&r->device_id, a);
    buf_init(&r->session_id, a);
    buf_init(&r->place_uri, a);
    alloc_arena_init(&r->on_arena, a);
    spt_follow_init(&r->follow, a);
    spt_shown_init(&r->shown, a);
    r->shown_ready = retry_ready_new_on(a);
    r->carried_ready = retry_ready_new_on(a);
    r->stop = retry_stop_new();
    app_random_hex(&r->device_id);
    app_random_hex(&r->session_id);
    r->asks = retry_stop_new();
    spt_history_init(&r->history, a, r->asks, buf_str(&app->release));
    r->post = (struct spt_play_report_post){.limit_ms = 10000, .a = a};
    spt_play_report_init(&r->report, a, buf_str(&r->device_id),
                         (struct spt_play_report_send){.ctx = r, .send = app_report});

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
        r->http = librespot_http_new(&http);
        platform_mutex_lock(&app->lock);
        app->cut = r;
        platform_mutex_unlock(&app->lock);
        result = app_wanted(app, turn, err); // looked at once a stop would cut it
        struct platform_thread *token_thread = nullptr, *left_thread = nullptr;
        struct app_left left = {.r = r};
        if (result == status_ok) {
            librespot_http_connected(r->http, nullptr, &stored);
            struct error unstarted; // then they are asked for after the sign-in alone
            if (platform_thread_start(app_token_run, r, 0, "spt session token", &token_thread, &unstarted) !=
                status_ok) {
                token_thread = nullptr;
            }
            result = platform_thread_start(app_left_run, &left, 0, "spt session left", &left_thread, err);
        }
        if (result == status_ok) result = app_connect(r, turn, &stored, &reusable, err);
        if (result != status_ok) { // nobody needs the rest then
            retry_stop_now(r->asks);
            librespot_http_stop(r->http);
        }
        if (token_thread != nullptr) platform_thread_join(token_thread);
        if (left_thread != nullptr) platform_thread_join(left_thread);
        if (result == status_ok && left.result != status_ok) {
            *err = left.err;
            result = status_failed;
        }
    }
    if (result == status_ok) {
        result = app_wanted(app, turn, err);
    }
    if (result == status_ok) {
        // the new credentials kept in place of the ones given, as Cache::save_credentials keeps them
        struct buf json;
        buf_init(&json, platform_secret_heap());
        spt_credentials_write(&reusable, &json);
        struct error why;
        if (secrets_write(spt_session_secret_credentials, buf_str(&json), 0, &why) != status_ok) {
            spt_log(spt_log_warn, "The session's new credentials weren't kept: %s", error_text(&why).ptr);
        }
        buf_drop(&json);
        struct buf token;
        buf_init(&token, platform_secret_heap());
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
        platform_mutex_lock(&app->lock);
        const uint16_t volume = app->volume;
        platform_mutex_unlock(&app->lock);
        librespot_softmixer_set_volume(&r->mixer, volume);
        spt_cast_server_volume(app->cast, volume);
        librespot_softmixer_init(&r->whole);
        librespot_softmixer_set_volume(&r->whole, LIBRESPOT_MAX_VOLUME);
        const struct librespot_player_config player = {.session = r->session,
                                                       .http = r->http,
                                                       .bitrate = librespot_bitrate_320,
                                                       .mixer = &r->whole,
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
                                               .save_volume = {.ctx = r, .save = app_volume_kept},
                                               .keep = {.ctx = r, .kept = app_on_kept},
                                               .device_id = buf_str(&r->device_id),
                                               .session_id = buf_str(&r->session_id),
                                               .client_id = STR(APP_SESSION_CLIENT_ID),
                                               // what follows a list is the continue mode's (radio_next.h), whatever the
                                               // account says of Spotify's own similar songs
                                               .has_autoplay = true,
                                               .autoplay = false,
                                               .a = a};
        spirc.connect.name = buf_str(&app->device_name);
        spirc.connect.initial_volume = volume;
        result = librespot_spirc_new(&spirc, &r->spirc, err);
    }
    if (result == status_ok) {
        result = app_sure(app, turn, err);
    }
    if (result == status_ok) {
        // queued for Spirc's loop, before the threads that read the place start
        spt_cast_server_begins(app->cast, nullptr, false);
        if (app_resume(app, r, app_resume_start, 0, err) != status_ok) {
            spt_log(spt_log_warn, "The last session wasn't resumed: %s", err->text);
        }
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
        r->reports = platform_queue_new(a, sizeof(struct buf));
        r->goodbyes = 2;
        result = platform_thread_start(app_reports_run, r, 0, "spt session reports", &r->reports_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_events_run, r, 0, "spt session events", &r->events_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_shown_run, r, 0, "spt session shown", &r->shown_thread, err);
    }
    if (result == status_ok && app->config.kept_count > 0) {
        result = platform_thread_start(app_keeper_run, r, 0, "spt session keeper", &r->keeper_thread, err);
    }
    if (result == status_ok) {
        result = platform_thread_start(app_carried_run, r, 0, "spt session carried", &r->carried_thread, err);
    }
    if (result == status_ok) { // the last: only a session that has started is told to shut its Spirc down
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

static void app_cut(struct spt_session_app *app) {
    platform_mutex_lock(&app->lock);
    if (app->cut != nullptr) {
        retry_stop_now(app->cut->stop);
        retry_stop_now(app->cut->asks);
        librespot_http_stop(app->cut->http);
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

static bool app_goodbyes_through(void *ctx) {
    const struct app_run *r = ctx;
    platform_mutex_lock(&r->app->lock);
    const bool through = r->goodbyes == 0;
    platform_mutex_unlock(&r->app->lock);
    return through;
}

// The turn's job run returns (app_turn_end).
static void app_turn_over(struct spt_session_app *app, uint64_t turn) {
    platform_mutex_lock(&app->lock);
    app->stopped = turn;
    app->runs = false;
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told);
}

// Stops at once: the music, then all that the next session goes on from is recorded, while Spirc shuts down (disconnected,
// its state deleted). Then the turn is over, as every app of ix stands still in a release until it is, and the databases
// may be let go of next. What Spotify is still told, some 350 ms, keeps only this thread waiting, which lets go of the
// rest after it.
static void app_run_stop(struct app_run *r, uint64_t turn) {
    struct spt_session_app *app = r->app;
    const uint64_t from = platform_timer_ms();
    struct buf uri;
    buf_init(&uri, app->a);
    platform_mutex_lock(&app->lock);
    // One that paused or played out was recorded as it did.
    const bool place = r->placed && r->place.state == spt_rec_session_playing;
    struct spt_last_place at = app_place_now(r);
    const bool plays = place && at.state == spt_rec_session_playing, rests = plays && app->rest.until_ms != 0;
    if (rests) { // where it leaves the PCs, which may be in the next song
        librespot_spotify_uri_write(&app->rest.cast.song, &uri);
        at.progress_ms = app_rest_at(&app->rest);
    } else {
        buf_put(&uri, at.current_uri);
        if (at.progress_ms < (int64_t)SPT_NOT_YET_BETWEEN_MS) at.progress_ms = 0; // it has just begun: it begins anew
    }
    at.current_uri = buf_str(&uri);
    if (r->on.queue_plays) {
        app_on_place(r);
        const bool queued = rests && str_eq(at.current_uri, r->on.queue.items[0]);
        if (queued) r->on.queue_ms = at.progress_ms;
        else if (r->on.queue_ms < (int64_t)SPT_NOT_YET_BETWEEN_MS) r->on.queue_ms = 0; // as above
        r->on_changes++;                                                              // app_carried_keep has it kept
    }
    r->ending = true;
    if (plays) app_sounds(r, 0); // not for a start that never played
    platform_mutex_unlock(&app->lock);
    retry_stop_now(r->stop);
    if (place) {
        librespot_player_pause(r->player);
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
    platform_queue_close(r->cluster);
    platform_thread_join(r->follow_thread);
    r->follow_thread = nullptr;
    platform_queue_close(r->events);
    platform_thread_join(r->events_thread);
    r->events_thread = nullptr;
    spt_history_stop(&r->history);
    platform_thread_join(r->carried_thread);
    r->carried_thread = nullptr;
    (void)app_carried_keep(r, true);
    app_turn_over(app, turn);
    spt_log(spt_log_info, "The session stopped here");
    platform_queue_close(r->reports);
    (void)retry_ready_wait_until(app->told, STR("Spotify's answers to the session's goodbye"), from + APP_STOP_MS, nullptr,
                                 app_goodbyes_through, r, &err);
    app_cut(app); // a song still loading, which the player waits for, however long Spotify takes
    platform_thread_join(r->spirc_thread);
    app_run_free(r);
}

// What the PCs reach of the session: r, or, nullptr, none of it any more. Then their streams end, and they ask for the
// session's next PC.
static void app_serve(struct spt_session_app *app, struct app_run *r) {
    platform_mutex_lock(&app->lock);
    app->web = r;
    platform_mutex_unlock(&app->lock);
    // the screen first: the cast tells it its PCs
    spt_screen_server_live(app->screen, r != nullptr);
    spt_cast_server_live(app->cast, r != nullptr);
}

// The control thread's: turn's session started, unless its stop came first.
static void app_start(struct spt_session_app *app, uint64_t turn) {
    struct error err;
    enum status st = app_wanted(app, turn, &err);
    const bool wanted = st == status_ok;
    if (wanted) {
        // Who heard the turn before says nothing of this one: the PCs call the session again within seconds.
        platform_mutex_lock(&app->lock);
        app->heard_known = false;
        platform_mutex_unlock(&app->lock);
        st = app_run_start(app, turn, &app->run, &err);
    }
    if (st != status_ok) {
        app->run = nullptr;
    }
    if (wanted && st != status_ok) {
        spt_log(spt_log_error, "The session didn't start, and is tried again: %s", error_text(&err).ptr);
    }
    platform_mutex_lock(&app->lock);
    if (st == status_ok) app->refusals = 0;
    else if (wanted && app_refused(&err)) app->refusals++;
    platform_mutex_unlock(&app->lock);
    if (app->run != nullptr) {
        app_library_taken(app);
        app_serve(app, app->run);
        app_shown_changed(app->run);
    }
    platform_mutex_lock(&app->lock);
    app->started = turn;
    app->runs = st == status_ok;
    platform_mutex_unlock(&app->lock);
    retry_ready_tell(app->told);
}

static void app_stop(struct spt_session_app *app, uint64_t turn) {
    if (app->run == nullptr) {
        app_turn_over(app, turn);
        return;
    }
    app_rest_make(app);
    app_serve(app, nullptr);
    app_run_stop(app->run, turn);
    app->run = nullptr;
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
        case app_msg_follow:
            if (app->run != nullptr) {
                platform_mutex_lock(&app->lock);
                spt_follow_start(&app->run->follow);
                platform_mutex_unlock(&app->lock);
                app_shown_changed(app->run);
                spt_log(spt_log_info, "The session follows Spotify, as a PC asked");
            }
            break;
        case app_msg_resume:
        case app_msg_steer: {
            enum status st = status_failed;
            if (app->run != nullptr) {
                st = m.kind == app_msg_steer ? app_steer(app, app->run, m.ask)
                                             : app_resume(app, app->run, app_resume_play, m.ask->until_ms, m.ask->err);
            } else {
                error_set(m.ask->err, SPT_CAST_NOT_HERE);
            }
            (void)platform_queue_send(m.ask->done, &st);
            break;
        }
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

// Ends the turn that runs, waiting APP_END_MS at most, or (job) not at all for a start that will never play. A start under
// way is cut short at once. Whether it had ended by then.
static bool app_turn_end(struct app_turn *t, bool job) {
    struct spt_session_app *app = t->app;
    const uint64_t from = platform_timer_ms();
    platform_mutex_lock(&app->lock);
    app->want = 0;
    spt_sign_in_closes(app->sign_in);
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

// The session runs, until stop, ix's end or its connection's own (true); meanwhile its World is told as a song plays that
// a restart would take.
static bool app_plays(struct spt_session_app *app, uint64_t turn, struct retry_stop *stop) {
    struct app_look l = {.app = app};
    while (!retry_stopped(stop) && !app_over(app)) {
        platform_mutex_lock(&app->lock);
        l.seen = app->moved;
        const bool lost = app->lost == turn;
        platform_mutex_unlock(&app->lock);
        if (lost) {
            return true;
        }
        const uint64_t next = spt_not_yet_tell(&app->not_yet, platform_timer_ms());
        struct error ended; // looked at again above
        (void)retry_ready_wait_until(app->told, STR("the end of the music session"), next, stop, app_looks, &l, &ended);
    }
    return false;
}

bool spt_session_app_may_end(void *ctx, uint64_t asked_ms) {
    struct spt_session_app *app = ctx;
    // the sign-in last: once it says so, no renewal begins
    return spt_not_yet_may_end(&app->not_yet, asked_ms) && spt_sign_in_may_end(app->sign_in);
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
        spt_sign_in_opens(app->sign_in);
        platform_mutex_unlock(&app->lock);
        (void)platform_queue_send(app->control, &(struct app_msg){.kind = app_msg_start, .turn = t.turn});
        (void)retry_ready_wait(app->told, STR("the music session's start"), retry_no_limit, stop, app_turn_started, &t,
                               &ended);
        platform_mutex_lock(&app->lock);
        const bool failed = app->started == t.turn && !app->runs;
        platform_mutex_unlock(&app->lock);
        if (!failed) {
            const uint64_t from = platform_timer_ms();
            const bool lost = app_plays(app, t.turn, stop);
            (void)app_turn_end(&t, true);
            spt_not_yet_over(&app->not_yet, platform_timer_ms());
            (void)spt_not_yet_tell(&app->not_yet, platform_timer_ms());
            if (!lost) {
                continue;
            }
            spt_log(spt_log_warn, "The session's connection ended; it starts again");
            if (platform_timer_ms() - from >= APP_LASTED_MS) {
                retry_pace_worked(&pace);
            }
        }
        retry_pace_failed(&pace);
        platform_mutex_lock(&app->lock);
        const bool refused = app->refusals >= APP_REFUSALS;
        platform_mutex_unlock(&app->lock);
        if (refused) retry_pace_after(&pace, APP_REFUSED_AGAIN_MS);
        (void)retry_ready_wait_until(app->told, STR("the music session's next try"), pace.at_ms, stop, app_over, app,
                                     &ended);
    }
    spt_budget_refresh(app->budget); // what the session's next PC changes isn't in the answers kept here
}

// --- What the PCs reach, as the session has it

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

// The screen as it was last kept, for every PC to go on from: read as the session starts, on the control thread.
STATUS static enum status app_screen_load(void *ctx, struct buf *screen, struct buf *controller, struct error *err) {
    const struct spt_session_app *app = ctx;
    return spt_screen_read(screen, controller, app->run->asks, err);
}

STATUS static enum status app_screen_keep(void *ctx, str screen_json, str controller, struct error *err) {
    const struct spt_session_app *app = ctx;
    return spt_screen_record(screen_json, controller, app->life, err);
}

// The cast's PCs playing it aloud, as they change.
static void app_cast_heard(void *ctx, const str *pcs, size_t count) { spt_session_app_heard(ctx, pcs, count); }

// --- The relay's requests (relay_serve.h), each on its call's own thread

static bool app_relay_live(void *ctx) {
    struct spt_session_app *app = ctx;
    return spt_cast_server_is_live(app->cast);
}

// A PC has started a playback: it is written down before the PC hears that it has, as a radio's page is written right after,
// and on the asker's own thread, as the databases may be waited for and the control thread has the next press to do.
static void app_started(struct app_run *r, str json) {
    struct error err;
    if (app_start_of(r, json, false, false, &err) != status_ok) {
        spt_log(spt_log_warn, "The playback a PC started wasn't kept: %s", error_text(&err).ptr);
    }
    app_shown_changed(r);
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

// Songs' details as a PC asks for them of the Web API, one's or several's ("tracks/<id>?...", "tracks?ids=<id>,<id>&..."), from
// the player's own metadata: a radio begun on a PC asks for those of its fifty songs, which the budget would let out over two
// minutes, and several at once Spotify refuses an app of one's own. False: it isn't such a request, or they didn't come.
static bool app_relay_songs(const struct app_run *r, str method, str endpoint, struct buf *out) {
    const str one = STR("tracks/"), many = STR(SPT_TRACKS_AT_ONCE);
    const bool several = str_starts_with(endpoint, many);
    if (!str_eq(method, STR("GET")) || (!several && !str_starts_with(endpoint, one))) return false;
    const size_t from = several ? many.len : one.len;
    str ids = str_slice(endpoint, from, endpoint.len - from);
    ids = str_slice(ids, 0, str_find(ids, several ? STR("&") : STR("?")));
    struct alloc_arena arena;
    alloc_arena_init(&arena, r->app->a);
    size_t most = 1, count = 0;
    for (size_t i = 0; i < ids.len; i++) most += ids.ptr[i] == ',';
    struct librespot_spotify_uri *songs = ALLOC_ZEROED(&arena.allocator, struct librespot_spotify_uri, most);
    struct error err;
    enum status st = status_ok;
    while (st == status_ok && count < most) {
        const size_t end = str_find(ids, STR(","));
        struct buf uri;
        buf_init(&uri, &arena.allocator);
        spt_id_uri(&uri, spt_id_track, str_slice(ids, 0, end));
        st = librespot_spotify_uri_read(buf_str(&uri), &songs[count++], &err);
        ids = end < ids.len ? str_slice(ids, end + 1, ids.len - end - 1) : STR("");
    }
    if (st == status_ok) {
        st = several ? librespot_tracks_web_json(r->http, songs, count, out, &err)
                     : librespot_track_web_json(r->http, &songs[0], out, &err);
    }
    alloc_arena_finish(&arena);
    if (st != status_ok) spt_log(spt_log_warn, "The Web API is asked for songs' details: %s", error_text(&err).ptr);
    return st == status_ok;
}

// A PC's Web API request, on the session's token.
STATUS static enum status app_relay_web(void *ctx, str method, str endpoint, const str *json, struct buf *out,
                                        struct librespot_web_refusal *refusal, struct error *err) {
    struct spt_session_app *app = ctx;
    struct app_run *r = app_web_run(app, err);
    if (r == nullptr) return status_failed;
    if (app_relay_songs(r, method, endpoint, out)) {
        app_web_done(app);
        return status_ok;
    }
    // one without a body that isn't a GET still has one, empty: Spotify wants its length
    const bool body = json != nullptr || !str_eq(method, STR("GET"));
    const struct spt_web_session web = app_web(r);
    enum status st =
        spt_web_session_call(&web, method, endpoint, body, json != nullptr ? *json : STR(""), out, refusal, err);
    if (st == status_ok && json != nullptr && str_eq(method, STR("PUT")) &&
        str_starts_with(endpoint, STR("me/player/play"))) {
        app_started(r, *json);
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

// The account's owner agreed on Spotify's page again, in a PC's browser.
STATUS static enum status app_relay_approve(void *ctx, const struct spt_approval *approval, struct error *err) {
    struct app_run *r = app_web_run(ctx, err);
    if (r == nullptr) return status_failed;
    const enum status st = spt_sign_in_approve(r->app->sign_in, approval, r->stop, err);
    app_web_done(ctx);
    if (st == status_ok) {
        spt_log(spt_log_info, "Spotify has approved ix anew: its requests have a new sign-in");
        spt_session_problem_clear(spt_problem_approval);
        spt_session_problem_clear(spt_problem_sign_in);
    }
    return st;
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

STATUS static enum status app_relay_artist(void *ctx, str artist_id, struct buf *out, struct error *err) {
    struct app_run *r = app_web_run(ctx, err);
    if (r == nullptr) return status_failed;
    enum status st = spt_relay_spotify_artist(r->session, r->http, artist_id, out, err);
    app_web_done(ctx);
    return st;
}

STATUS static enum status app_relay_list(void *ctx, str playlist_id, struct buf *out, struct error *err) {
    struct app_run *r = app_web_run(ctx, err);
    if (r == nullptr) return status_failed;
    enum status st = spt_relay_spotify_list(r->http, playlist_id, out, err);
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

// The control thread does what a PC asks, as it owns the run; the PC waits for how it went.
STATUS static enum status app_relay_ask(struct spt_session_app *app, enum app_msg_kind kind, struct app_ask *ask) {
    ask->done = platform_queue_new(app->a, sizeof(enum status));
    struct app_msg m = {.kind = kind, .ask = ask};
    enum status st = status_failed;
    if (!platform_queue_send(app->control, &m)) {
        error_set(ask->err, SPT_CAST_NOT_HERE);
    } else if (!platform_queue_recv(ask->done, &st)) {
        error_set(ask->err, SPT_CAST_NOT_HERE);
        st = status_failed;
    }
    platform_queue_unref(ask->done);
    return st;
}

STATUS static enum status app_relay_resume(void *ctx, struct error *err) {
    return app_relay_ask(ctx, app_msg_resume, &(struct app_ask){.err = err});
}

STATUS static enum status app_relay_steer(void *ctx, str what, enum spt_steered *how, struct error *err) {
    // a little less than the asker waits, so that what is done is also told
    struct app_ask ask = {.what = what, .how = spt_steered_done, .err = err,
                          .until_ms = platform_timer_ms() + SPT_STEER_MS - 500};
    const enum status st = app_relay_ask(ctx, app_msg_steer, &ask);
    *how = ask.how;
    const str starts = STR(SPT_STEER_START);
    struct error gone;
    struct app_run *r = st == status_ok && str_starts_with(what, starts) ? app_web_run(ctx, &gone) : nullptr;
    if (r != nullptr) {
        app_started(r, str_slice(what, starts.len, what.len - starts.len));
        app_web_done(ctx);
    }
    return st;
}

// A PC asks the session to follow Spotify rather than drive it (`F`): a call to the PC it is on, over the PCs' own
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

// Everything of the app's that the PCs reach, let go of: their link answers for it no more.
static void app_unserve(struct spt_session_app *app) {
    spt_relay_unserve(app->config.link);
    authclient_link_answer(app->config.link, STR(SPT_SESSION_FOLLOW_KIND), nullptr, nullptr);
    if (app->cast != nullptr) spt_cast_server_end(app->cast);
    spt_session_problems_finish();
    spt_session_problems_watch(nullptr, nullptr);
    if (app->screen != nullptr) spt_screen_server_end(app->screen);
    app->cast = nullptr;
    app->screen = nullptr;
}

enum status spt_session_app_new(const struct spt_session_app_config *config, struct spt_session_app **out,
                                struct error *err) {
    *out = nullptr;
    if (config->link == nullptr) {
        error_set(err, "this ix has no link to the PCs");
        return status_failed;
    }
    struct allocator *kept = alloc_process();
    struct spt_session_app *app = ALLOC_ZEROED(kept, struct spt_session_app, 1);
    app->a = config->a;
    app->config = *config;
    buf_init(&app->device_name, kept);
    buf_put(&app->device_name, config->device_name);
    buf_init(&app->release, kept);
    buf_put(&app->release, config->release);
    buf_init(&app->library_file, kept);
    buf_put(&app->library_file, config->library_file);
    app->sign_in = spt_sign_in_new(&(struct spt_sign_in_config){
        .a = kept, .client_id = config->client_id, .stand_in = config->http_stand_in, .world = config->world});
    platform_mutex_init(&app->lock);
    app->volume = config->initial_volume;
    platform_mutex_init(&app->problems_lock);
    spt_not_yet_init(&app->not_yet, config->world);
    alloc_arena_init(&app->heard_arena, kept);
    strs_init(&app->heard, kept);
    app->told = retry_ready_new_on(kept);
    app->web_idle = retry_ready_new_on(kept);
    app->life = retry_stop_new();
    app->control = platform_queue_new(kept, sizeof(struct app_msg));
    app->budget = spt_budget_new(kept, config->pace != nullptr ? config->pace : &spt_budget_pace_spotify);
    const struct spt_cast_server_config cast = {
        .a = app->a, .link = config->link, .pcs = app_cast_pcs, .heard = app_cast_heard, .ctx = app};
    const struct spt_screen_server_config screen = {
        .a = app->a, .link = config->link, .ctx = app, .load = app_screen_load, .keep = app_screen_keep};
    spt_session_problems_watch(app_problems, app);
    // the screen first: the cast tells it its PCs
    if (spt_screen_server_start(&screen, &app->screen, err) != status_ok ||
        spt_cast_server_start(&cast, &app->cast, err) != status_ok ||
        platform_thread_start(app_control_run, app, 0, "spt session", &app->control_thread, err) != status_ok) {
        app_unserve(app); // the little it still holds is the process's
        return status_failed;
    }
    authclient_link_answer(config->link, STR(SPT_SESSION_FOLLOW_KIND), app_follow_asked, app);
    app->relay = (struct spt_relay_hooks){.a = app->a,
                                          .ctx = app,
                                          .live = app_relay_live,
                                          .web = app_relay_web,
                                          .refresh = app_relay_refresh,
                                          .approve = app_relay_approve,
                                          .mute = app_relay_mute,
                                          .resume = app_relay_resume,
                                          .steer = app_relay_steer,
                                          .lyrics = app_relay_lyrics,
                                          .radio = app_relay_radio,
                                          .artist = app_relay_artist,
                                          .list = app_relay_list,
                                          .image = app_relay_image};
    spt_relay_serve(config->link, &app->relay);
    *out = app;
    return status_ok;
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
    // the screen's last change first, which the stop below would cut
    if (app->screen != nullptr) spt_screen_server_ends(app->screen, APP_SCREEN_KEPT_MS);
    retry_stop_now(app->life);
    retry_ready_tell(app->told); // the job's run, if there is one, ends its turn
    const bool stopped = t.turn == 0 || app_turn_end(&t, false);
    (void)spt_sign_in_end(app->sign_in, SPT_SIGN_IN_END_MS);
    if (!stopped) {
        platform_thread_detach(app->control_thread); // it ends with ix, and what it still holds with it
        return;
    }
    app_unserve(app); // while the control thread still answers what a PC asked
    (void)platform_queue_send(app->control, &(struct app_msg){.kind = app_msg_end});
    platform_thread_join(app->control_thread);
}

STATUS enum status spt_session_follow_ask(struct authclient_link *link, str pc, struct error *err) {
    if (link == nullptr) {
        error_set(err, "this ix has no link to the PCs");
        return status_failed;
    }
    if (pc.len == 0) {
        error_set(err, "no PC holds the session");
        return status_failed;
    }
    struct authclient_link_call call = {.pc = pc, .kind = STR(SPT_SESSION_FOLLOW_KIND), .timeout_ms = 5000};
    return authclient_link_ask(link, &call, err);
}

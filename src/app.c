// The app (app.h): lib.rs's start_app and start_tui, ui::run, event::start_event_handler and the
// player event watcher.
//
// Not as the Rust: the terminal's events are read and handled on the loop's thread, between its
// draws, so a key is drawn at once rather than on the next tick; nothing is drawn while nothing
// changes; and the page watcher steps in the same loop rather than on a thread that sleeps 100 ms
// (kb ordos-no-polling-between-our-pieces). The loop returns when the app stops rather than ending
// the process; the world's move, not this loop, starts a new build (world.rs and release.rs are
// gone).
#include "app.h"

#include "buildinfo.h"
#include "drawn.h"
#include "platform/core.h"
#include "platform/system.h"
#include "platform/tty.h"
#include "problem.h"
#include "spotify_player.h"
#include "tui_native.h"
#include "tui_term.h"
#include "tui_widgets.h"
#include "ui.h"

#include <house_backend_pc.h>

// How many lines the logs page keeps (BufferLayer::new(.., 1000)).
#define APP_LOG_LINES ((size_t)1000)
// The workers taking the client's requests (the Rust spawned a task a request).
#define APP_WORKERS ((size_t)4)
// How soon a frame that couldn't be drawn is tried again.
#define APP_DRAW_AGAIN_MS ((uint64_t)1000)

static void app_init(struct spt_app *app, const struct spt_configs *configs, struct allocator *a) {
    *app = (struct spt_app){.a = a, .configs = configs};
    spt_log_lines_init(&app->logs, APP_LOG_LINES, a);
    spt_log_keep(&app->logs);
    spt_state_init(&app->state, configs, a);
    // shown from the start when the settings say so (VisBands::default), until the shared screen says
    app->state.ui.screen.visualization = configs->app.enable_audio_visualization;
    spt_viz_init(&app->viz, a, configs->app.enable_audio_visualization);
    buf_init(&app->host, a);
    platform_hostname(&app->host);
    platform_mutex_init(&app->screen_lock);
    platform_buf_list_init(&app->screen_text, a);
    spt_not_yet_init(&app->heard, nullptr);
    buf_init(&app->heard_song, a);
}

static void app_events(struct spt_app *app) {
    app->events = (struct spt_events){.state = &app->state, .hooks = spt_events_client_hooks(&app->client)};
}

void spt_app_init(struct spt_app *app, const struct spt_configs *configs, struct allocator *a) {
    app_init(app, configs, a);
    spt_client_init(&app->client, &app->state, a);
    app_events(app);
}

void spt_app_init_at(struct spt_app *app, const struct spt_configs *configs, str base, struct allocator *a) {
    app_init(app, configs, a);
    spt_client_init_at(&app->client, &app->state, base, a);
    app_events(app);
}

void spt_app_drop(struct spt_app *app) {
    // the media keys send to the client, so they stop first
    spt_media_close(&app->media);
    // the screen and play here use the client, so they go first, and the client before the state
    if (app->has_screen) spt_screen_drop(&app->screen);
    if (app->has_cast) spt_cast_drop(&app->cast);
    // the cast's threads fed it, so it goes after them
    spt_viz_drop(&app->viz);
    spt_client_stop(&app->client);
    // a clean end: the save has what didn't go through any more, and its pages reach the disk
    spt_saving_write(&app->save, &app->state);
    spt_saving_close(&app->save);
    spt_client_drop(&app->client);
    spt_events_drop(&app->events);
    spt_state_drop(&app->state);
    platform_buf_list_drop(&app->screen_text);
    platform_mutex_finish(&app->screen_lock);
    platform_mutex_finish(&app->heard.lock);
    buf_drop(&app->heard_song);
    buf_drop(&app->host);
    spt_log_keep(nullptr);
    spt_log_lines_drop(&app->logs);
    *app = (struct spt_app){0};
}

STATUS enum status spt_app_start(struct spt_app *app, struct error *err) {
    if (spt_client_start(&app->client, APP_WORKERS, err) != status_ok) return status_failed;
    // a PC shows the library's copy on disk and loads each part when its page opens (the watcher)
    struct spt_client_request r = {.kind = spt_request_get_current_user};
    spt_client_send(&app->client, &r);
    // The session file may be on the NAS, so a worker reads it: the screen is drawn without it.
    r = (struct spt_client_request){.kind = spt_request_show_saved_radio};
    spt_client_send(&app->client, &r);
    // what the last window was telling the session as it ended (saved.h)
    for (str left = buf_str(&app->save.again); left.len > 0;) {
        const size_t end = str_find(left, STR("\n"));
        r = (struct spt_client_request){.kind = spt_request_steer};
        buf_init(&r.text, app->a);
        buf_put(&r.text, str_slice(left, 0, end));
        spt_client_send(&app->client, &r);
        left = end < left.len ? str_slice(left, end + 1, left.len - end - 1) : STR("");
    }
    struct error why;
    if (app->configs->app.enable_media_control &&
        spt_media_open(&app->media, &app->client, STR(""), app->a, &why) != status_ok) {
        spt_log(spt_log_error, "Failed to start the application's media control event watcher: err=%s", why.text);
    }
    return status_ok;
}

STATUS enum status spt_app_attach(struct spt_app *app, struct error *err) {
    struct error why;
    struct spt_cast_hooks hooks = {
        .vis_push = spt_viz_feed_push, .vis_stop = spt_viz_feed_stop, .ctx = &app->viz.feed};
    spt_cast_init(&app->cast, app->configs, buildinfo_version(), hooks, app->a);
    app->has_cast = true;
    app->events.cast = &app->cast;
    if (spt_cast_start(&app->cast, &why) != status_ok) {
        error_set(err, "attach to the session: %s", why.text);
        return status_failed;
    }
    spt_screen_init(&app->screen, &app->state, &app->client, app->a);
    if (app->screen_port != 0) app->screen.port = app->screen_port;
    app->screen.hooks = (struct spt_screen_hooks){.mute_here = spt_cast_mute_hook, .ctx = &app->cast};
    spt_state_lock(&app->state); // the client's workers have begun
    app->state.hooks = (struct spt_state_hooks){.following = spt_cast_following_hook, .ctx = &app->cast};
    spt_state_unlock_read(&app->state);
    app->has_screen = true;
    app->events.screen = &app->screen;
    if (spt_screen_start(&app->screen, &why) != status_ok) {
        error_set(err, "follow the shared screen: %s", why.text);
        return status_failed;
    }
    return status_ok;
}

STATUS enum status spt_app_save(struct spt_app *app, str path, bool restore, struct error *err) {
    return spt_saving_open(&app->save, path, restore, &app->state, app->a, err);
}

uint64_t spt_app_watch(struct spt_app *app, uint64_t now_ms) {
    // with no shared screen there's nothing to wait for
    bool settled = !app->has_screen || spt_screen_is_settled(&app->screen);
    spt_loads_reached(&app->state.loads, !app->has_screen || spt_screen_is_connected(&app->screen));
    spt_state_lock(&app->state);
    bool shown = app->state.ui.screen.visualization;
    const uint64_t media = spt_media_update(&app->media, &app->state.player, now_ms);
    spt_state_unlock(&app->state);
    const uint64_t page = spt_client_page_events(&app->client, settled, shown, now_ms);
    return media < page ? media : page;
}

// A PC that only hears the session has an update of its ix wait for the song's end or a pause too, as the session's own
// PC does (not_yet.h), which speaks for itself. The wait ends HOUSE_JOB_NOT_YET_MS after the song's start, whatever
// plays. Where the session moves to another PC or from one in a song, the song counts as begun then for the one that
// waits next. Looked at in each turn of the loop: all it goes by wakes that, which PC has the session among it (its first
// word to the shared screen). When it has to be looked at again, if nothing changes before.
static uint64_t app_song_heard(struct spt_app *app, uint64_t now_ms) {
    const bool here = app->has_cast && spt_cast_is_listening(&app->cast) &&
                      !house_backend_pc_holds(STR(HOUSE_BACKEND_JOB_SPOTIFY), nullptr);
    spt_state_lock(&app->state);
    const bool plays = here && spt_player_is_playing(&app->state.player);
    const struct spt_playable *song = spt_player_currently_playing(&app->state.player);
    const str uri = song != nullptr ? buf_str(&song->uri) : STR("");
    const bool other = !str_eq(uri, buf_str(&app->heard_song));
    if (other) {
        buf_clear(&app->heard_song);
        buf_put(&app->heard_song, uri);
    }
    spt_state_unlock_read(&app->state);
    if (other) {
        spt_not_yet_along_loads(&app->heard, plays, now_ms);
    } else {
        spt_not_yet_along(&app->heard, plays, now_ms);
    }
    return spt_not_yet_tell(&app->heard, now_ms);
}

// --- Drawing ---------------------------------------------------------------------------------------

// One frame (terminal.draw): the app's background, then everything over it; the screen is kept as
// text. When it is to be drawn again, if nothing changes before; a failure is logged, and tried again.
static uint64_t app_draw(struct spt_app *app, struct tui_terminal *t) {
    struct error err;
    struct tui_frame f;
    if (tui_terminal_begin(t, &f, &err) != status_ok) {
        spt_log(spt_log_error, "Failed to render the application: %s", err.text);
        return platform_timer_ms() + APP_DRAW_AGAIN_MS;
    }
    uint64_t changes = UINT64_MAX;
    spt_state_lock(&app->state);
    struct spt_view v = {.state = &app->state,
                         .screen = app->has_screen ? &app->screen : nullptr,
                         .cast = app->has_cast ? &app->cast : nullptr,
                         .visualization = app->state.ui.screen.visualization,
                         .viz = &app->viz,
                         .host = buf_str(&app->host),
                         .logs = &app->logs,
                         .now_ms = spt_problem_now_ms(),
                         .mono_ms = platform_timer_ms(),
                         .changes_ms = &changes};
    struct tui_block background = tui_block();
    background.style = spt_theme_app(spt_ui_theme(&v));
    tui_block_render(&background, f.area, f.buffer);
    spt_ui_draw(&v, &f);
    spt_state_unlock(&app->state);
    struct platform_buf_list rows;
    platform_buf_list_init(&rows, app->a);
    spt_ui_screen_text(f.buffer, &rows);
    platform_mutex_lock(&app->screen_lock);
    struct platform_buf_list old = app->screen_text;
    app->screen_text = rows;
    platform_mutex_unlock(&app->screen_lock);
    platform_buf_list_drop(&old);
    if (tui_terminal_end(t, &f, &err) != status_ok) {
        spt_log(spt_log_error, "Failed to render the application: %s", err.text);
        return platform_timer_ms() + APP_DRAW_AGAIN_MS;
    }
    return changes;
}

void spt_app_screen(struct spt_app *app, struct platform_buf_list *out) {
    platform_mutex_lock(&app->screen_lock);
    for (size_t i = 0; i < app->screen_text.len; i++) platform_buf_list_push(out, buf_str(&app->screen_text.items[i]));
    platform_mutex_unlock(&app->screen_lock);
}

// The mouse capture on or off, as the app takes the mouse or leaves it to the terminal. In a native pane a drag
// selects text either way.
static void app_mouse(const struct spt_app *app, bool capture) {
    if (app->pane != nullptr) {
        tui_native_mouse_mode(app->pane, capture ? lang_mouse_mode_standard : lang_mouse_mode_none);
        return;
    }
    struct error err;
    enum status s = capture ? tui_term_enable_mouse_capture(&err) : tui_term_disable_mouse_capture(&err);
    if (s != status_ok) spt_log(spt_log_error, "Failed to change the mouse capture: %s", err.text);
}

// --- The loop --------------------------------------------------------------------------------------

// What waiting for the next event gave.
enum app_got : uint8_t {
    app_got_none,
    app_got_event,
    app_got_end,
};

// The terminal's next event within wait_ms (start_event_handler's crossterm::event::read). In the
// one process a failure is the pane's channel ending (entry stopped spt, or the world ended): the
// end. Anywhere else it is the error.
STATUS static enum status app_next_terminal(struct spt_app *app, uint64_t wait_ms, struct tui_event *ev,
                                            enum app_got *got, struct error *err) {
    *got = app_got_none;
    bool ready = false;
    struct error why;
    enum status s = tui_event_poll(wait_ms, &ready, &why);
    if (s == status_ok && ready) s = tui_event_read(ev, &why);
    if (s != status_ok) {
        if (app->world != nullptr) {
            spt_log(spt_log_info, "The pane has ended: %s", why.text);
            *got = app_got_end;
            return status_ok;
        }
        error_set(err, "read the terminal's events: %s", why.text);
        return status_failed;
    }
    if (ready) *got = app_got_event;
    return status_ok;
}

// Something that is drawn changed, on another thread (drawn.h).
static void app_changed(void *ctx) {
    struct spt_app *app = ctx;
    atomic_store(&app->changed, true);
    vk_waker_wake(app->waker);
}

// The next event, or none once the screen is to be drawn: at next, when what it shows changes by itself, or as soon as
// something changed, but not before frame, so many changes at once are one frame.
STATUS static enum status app_wait(struct spt_app *app, uint64_t frame, uint64_t next, struct tui_event *ev,
                                   enum app_got *got, struct error *err) {
    for (;;) {
        uint64_t until = atomic_load(&app->changed) ? 0 : next;
        if (until < frame) until = frame;
        const uint64_t now = platform_timer_ms();
        const uint64_t wait = until == UINT64_MAX ? UINT64_MAX : until > now ? until - now : 0;
        if (app_next_terminal(app, wait, ev, got, err) != status_ok) return status_failed;
        if (*got != app_got_none || wait == 0) return status_ok;
    }
}

STATUS static enum status app_turns(struct spt_app *app, struct tui_terminal *t, bool console, struct error *err) {
    // the first orientation is the terminal's, as the Rust's UI state starts with
    struct tui_size size;
    if (tui_terminal_size(t, &size, err) != status_ok) return status_failed;
    spt_state_lock(&app->state);
    app->state.ui.orientation = spt_orientation_from_size(size.width, size.height);
    spt_state_unlock(&app->state);
    const uint64_t frame_ms = app->configs->app.app_refresh_duration_in_ms;
    bool handled = false; // an event, by the turn before
    for (;;) {
        // first, so that what changes from here on is another turn's
        const bool changed = atomic_exchange(&app->changed, false) || handled;
        // what he asked for since is in the save before a move takes it
        spt_saving_write(&app->save, &app->state);
        // the stopping spot of a loop that sleeps for no longer than a frame: a move holds spt here, between two turns
        if (app->world != nullptr) lang_world_turn(app->world);
        spt_state_lock(&app->state);
        bool running = app->state.ui.is_running;
        bool mouse = spt_ui_takes_mouse(&app->state.ui);
        spt_state_unlock(&app->state);
        if (!running) {
            // quit by a command, which is no event: the save says closed, as after `q`
            spt_saving_write(&app->save, &app->state);
            return status_ok;
        }
        if ((console || app->pane != nullptr) && mouse != app->mouse_captured) {
            app->mouse_captured = mouse;
            app_mouse(app, mouse);
        }
        const uint64_t now = platform_timer_ms();
        const uint64_t watch = spt_app_watch(app, now);
        const uint64_t heard = SPT_OWN_SESSION ? app_song_heard(app, now) : UINT64_MAX;
        const uint64_t draw = app_draw(app, t);
        // what the watcher and the drawing made of it (a page opened once its data arrived) is every PC's
        if (changed && app->has_screen) spt_screen_changed(&app->screen);
        uint64_t next = watch < draw ? watch : draw;
        if (heard < next) next = heard;
        struct tui_event ev;
        enum app_got got = app_got_none;
        if (app_wait(app, now + frame_ms, next, &ev, &got, err) != status_ok) return status_failed;
        if (got == app_got_end) return status_ok;
        handled = got == app_got_event;
        if (handled) {
            spt_events_handle(&app->events, &ev, platform_timer_ms());
            tui_event_drop(&ev);
            // the stopping spot after a change: `q` writes spt closed, so entry doesn't start it again
            spt_saving_write(&app->save, &app->state);
        }
    }
}

STATUS static enum status app_loop(struct spt_app *app, struct tui_terminal *t, bool console, struct error *err) {
    if (vk_waker_start("spt waker", &app->waker, err) != status_ok) return status_failed;
    spt_drawn_watch(app_changed, app);
    const enum status s = app_turns(app, t, console, err);
    spt_drawn_watch(nullptr, nullptr);
    vk_waker_stop(app->waker);
    app->waker = nullptr;
    return s;
}

// --- The terminal ----------------------------------------------------------------------------------

STATUS enum status spt_app_run(struct spt_app *app, struct error *err) {
    struct tui_terminal t;
    struct tui_escape_backend backend;
    struct error why;
    if (tui_init_native(&t, &backend, app->a, &why) != status_ok) {
        error_set(err, "initialize terminal: %s", why.text);
        tui_restore();
        return status_failed;
    }
    bool console = platform_tty_stdout_is_terminal();
    if (console) {
        app_mouse(app, true);
        app->mouse_captured = true;
    }
    if (tui_terminal_clear(&t, &why) != status_ok) spt_log(spt_log_error, "Failed to clear the terminal: %s", why.text);
    enum status s = app_loop(app, &t, console, err);
    if (console && app->mouse_captured) app_mouse(app, false);
    tui_restore();
    tui_terminal_drop(&t);
    tui_escape_backend_drop(&backend);
    return s;
}

STATUS enum status spt_app_run_in(struct spt_app *app, struct lang_world *w, struct error *err) {
    struct tui_native *n = nullptr;
    bool taken = false;
    struct error why;
    if (tui_native_in(lang_world_allocator(w), w, &n, &taken, &why) != status_ok) {
        error_set(err, "open its pane: %s", why.text);
        return status_failed;
    }
    if (!taken) {
        error_set(err, "open its pane: the world gave spt no native pane");
        return status_failed;
    }
    struct tui_terminal t;
    enum status s = tui_terminal_init(&t, app->a, tui_native_backend(n),
                                      (struct tui_viewport){.kind = tui_viewport_fullscreen}, err);
    if (s == status_ok) {
        app->world = app->heard.world = w;
        app->pane = n;
        app->mouse_captured = false; // a pane gives no click until it is asked for them
        if (tui_terminal_clear(&t, &why) != status_ok) {
            spt_log(spt_log_error, "Failed to clear the terminal: %s", why.text);
        }
        s = app_loop(app, &t, false, err);
        // Busy no more: said here, as a move that waits looks again at that.
        const uint64_t now = platform_timer_ms();
        spt_not_yet_over(&app->heard, now);
        (void)spt_not_yet_tell(&app->heard, now);
        app->world = app->heard.world = nullptr;
        app->pane = nullptr;
        tui_terminal_drop(&t);
    }
    // hangs up, and the thread's events are the console's again
    tui_native_free(n);
    return s;
}

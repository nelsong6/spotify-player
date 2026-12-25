// spotify-player's app (lib.rs start_app and start_tui, ui::run, event::start_event_handler,
// client::start_player_event_watcher): the state, the client and its requests, play here and the
// shared screen, and the terminal's loop that takes keys and draws. It is the seam between the app
// and whoever hosts it: main.c's process, or the world's app table (spotify_player.h, ORD-698), so
// it assumes no process of its own. The world's move replaces world.rs and release.rs (ORD-593).
#ifndef SPT_APP_H
#define SPT_APP_H

#include <stdatomic.h>

#include <view_kit_waker.h>

#include "app_state.h"
#include "cast.h"
#include "client.h"
#include "events.h"
#include "media.h"
#include "not_yet.h"
#include "saved.h"
#include "screen_pc.h"
#include "viz.h"
#include "language.h"
#include "tui.h"
#include "utils.h"

struct spt_app {
    struct allocator *a;
    const struct spt_configs *configs;
    // The lines the logs page shows (log_layer.rs's buffer, 1000 lines), kept from init to drop.
    struct spt_log_lines logs;
    struct spt_state state;
    struct spt_client client;
    // Play here and the shared screen, once spt_app_attach has started them.
    // The visualization's bands, fed by the cast with what this PC played, and the ASCII cover.
    struct spt_viz viz;
    struct spt_cast cast;
    bool has_cast;
    struct spt_screen_link screen;
    bool has_screen;
    uint16_t screen_port; // the screen's port when a test names one, else 0
    struct spt_events events;
    // The OS's media controls, when the settings' enable_media_control opened them at the start.
    struct spt_media media;
    // Its save, once spt_app_save has opened it (saved.h).
    struct spt_saving save;
    struct buf host; // this machine's name, as the PC list names it
    // Its World in the one process, which its pane's channel is opened on and whose turn is the
    // loop's stopping spot for a move; nullptr in a process of its own.
    struct lang_world *world;
    // What wakes the loop, and whether something it draws changed since its last turn (drawn.h).
    struct vk_waker *waker;
    atomic_bool changed;
    // Whether a song is heard here that the session on another PC plays (app_song_heard), and which.
    struct spt_not_yet heard;
    struct buf heard_song;
    struct tui_native *pane; // the native pane it draws in; null for a console
    bool mouse_captured;
    // The screen last drawn, as lines of text (the Rust's state.screen, which the CLI reads).
    struct platform_mutex screen_lock;
    struct platform_buf_list screen_text;
};

// The app for configs (which outlive it): its log lines kept, the state, and a PC's client on the
// session's relay; the previous run's radio page opens when its session was a radio.
void spt_app_init(struct spt_app *app, const struct spt_configs *configs, struct allocator *a);
// The same with the client on a relay at base (tests).
void spt_app_init_at(struct spt_app *app, const struct spt_configs *configs, str base, struct allocator *a);
// Stops what it started and lets everything go.
void spt_app_drop(struct spt_app *app);

// Starts the client's request loop, and asks for the user.
STATUS enum status spt_app_start(struct spt_app *app, struct error *err);
// Attaches to the session: play here ("attach to the session: ...") and the shared screen
// ("follow the shared screen: ..."), each in the background.
STATUS enum status spt_app_attach(struct spt_app *app, struct error *err);

// Opens spt's save (in the world's saves folder, or at path when it isn't empty) and, with restore
// (in the world, when the save says spt was open), takes it into the state; from then on the loop writes it after each event that
// changes it, and spt_app_drop closes it.
STATUS enum status spt_app_save(struct spt_app *app, str path, bool restore, struct error *err);

// The page watcher's step at now_ms (start_player_event_watcher), before each draw: a PC's playback
// and queue come from the session, so only the page's changes are watched. When it steps again, if
// nothing changes before (UINT64_MAX: not by itself).
uint64_t spt_app_watch(struct spt_app *app, uint64_t now_ms);
// Takes the terminal (ix/tui's native pane, or the console) and runs the loop until the app stops,
// reading the terminal's events on this thread between draws; the terminal is given back on the
// way out. The loop (ui::run) sleeps until a key, a change of what is drawn (drawn.h) or the moment
// what is drawn changes by itself (spt_ui_changes_in): a second of a song, the next line of its
// lyrics, a frame of the visualization while it sounds. But for a key, it draws at most once in
// app_refresh_duration_in_ms.
STATUS enum status spt_app_run(struct spt_app *app, struct error *err);
// The same in the one process, on the thread entry started for it (its World w the thread's): it
// opens a native pane on w, and fails when the world refuses one (spt never takes ix.exe's
// console). Its stopping spots for a move are the loop's sleep and lang_world_turn at the start of
// each turn, which the visualization's frames pass (kb c-world-hangs-designed-out). When the pane's
// channel ends (entry stopped it, or the world ended) the loop returns: a stop, not a failure, and
// the save still says open.
STATUS enum status spt_app_run_in(struct spt_app *app, struct lang_world *w, struct error *err);

// The screen last drawn, a line a row, pushed onto out.
void spt_app_screen(struct spt_app *app, struct platform_buf_list *out);

#endif

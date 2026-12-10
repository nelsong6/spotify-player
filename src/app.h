// spotify-player's app (lib.rs start_app and start_tui, ui::run, event::start_event_handler,
// client::start_player_event_watcher): the state, the client and its requests, play here and the
// shared screen, and the terminal's loop that takes keys and draws. It is the seam between the app
// and whoever hosts it: main.c's process, or the world's app table (spotify_player.h, ORD-698), so
// it assumes no process of its own. The world's move replaces world.rs and release.rs (ORD-593).
#ifndef SPT_APP_H
#define SPT_APP_H

#include "app_state.h"
#include "cast.h"
#include "client.h"
#include "events.h"
#include "media.h"
#include "saved.h"
#include "screen_pc.h"
#include "viz.h"
#include "language.h"
#include "tui.h"
#include "utils.h"

struct spt_app;

// What the host adds to the app.
struct spt_app_hooks {
    // Starts the CLI's socket for app (cli::start_socket), or nullptr for none. It logs its own
    // failures, as the Rust's task did.
    void (*start_socket)(void *ctx, struct spt_app *app);
    void *ctx;
};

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
    struct spt_events events;
    // The OS's media controls, when app.toml's enable_media_control opened them at the start.
    struct spt_media media;
    // Its save, once spt_app_save has opened it (saved.h).
    struct spt_saving save;
    struct buf host; // this machine's name, as the PC list names it
    // The events spt_app_loop takes (struct tui_event): the tests' (spt_app_run reads the
    // terminal's on the loop's thread).
    struct platform_queue *inputs;
    // Its World in the one process, which its pane's channel is opened on and whose turn is the
    // loop's stopping spot for a move; nullptr in a process of its own.
    struct lang_world *world;
    // The page watcher's last step, on the monotonic clock.
    uint64_t last_watch_ms;
    bool mouse_captured;
    // The screen last drawn, as lines of text (the Rust's state.screen, which the CLI reads).
    struct platform_mutex screen_lock;
    struct platform_buf_list screen_text;
};

// The app for configs (which outlive it): its log lines kept, the state, and a PC's client on the
// session's relay; the previous run's radio page opens when its session was a radio.
void spt_app_init(struct spt_app *app, const struct spt_configs *configs, struct allocator *a);
// The same with the client on a relay at base, its key at key_path (tests).
void spt_app_init_at(struct spt_app *app, const struct spt_configs *configs, str base, str key_path,
                     struct allocator *a);
// Stops what it started and lets everything go.
void spt_app_drop(struct spt_app *app);

// Starts the client's request loop, asks for the user, and starts the CLI's socket.
STATUS enum status spt_app_start(struct spt_app *app, struct spt_app_hooks hooks, struct error *err);
// Attaches to the session: play here ("attach to the session: ...") and the shared screen
// ("follow the shared screen: ..."), each in the background.
STATUS enum status spt_app_attach(struct spt_app *app, struct error *err);

// Opens spt's save (in the world's saves folder, or at path when it isn't empty) and, with restore
// (--restore), takes it into the state; from then on the loop writes it after each event that
// changes it, and spt_app_drop closes it.
STATUS enum status spt_app_save(struct spt_app *app, str path, bool restore, struct error *err);

// The page watcher's step at now_ms (start_player_event_watcher, every 100 ms): a PC's playback
// and queue come from the session, so only the page's changes are watched.
void spt_app_watch(struct spt_app *app, uint64_t now_ms);
// The terminal's loop on t (ui::run, with the terminal's events handled between draws): it draws
// every app_refresh_duration_in_ms and after each event from inputs, and the page watcher steps
// every 100 ms, until the app stops running or inputs is closed. console says t is the console,
// whose mouse capture follows the app's.
STATUS enum status spt_app_loop(struct spt_app *app, struct tui_terminal *t, bool console, struct error *err);
// Takes the terminal (ix/tui's native pane, or the console) and runs the loop until the app stops,
// reading the terminal's events on this thread between draws; the terminal is given back on the
// way out.
STATUS enum status spt_app_run(struct spt_app *app, struct error *err);
// The same in the one process, on the thread entry started for it (its World w the thread's): it
// opens a native pane on w, and fails when the world refuses one (spt never takes ix.exe's
// console). The loop is a busy one, drawing every app_refresh_duration_in_ms, so each turn starts
// at lang_world_turn, its stopping spot for a move (kb c-world-hangs-designed-out). When the pane's
// channel ends (entry stopped it, or the world ended) the loop returns: a stop, not a failure, and
// the save still says open.
STATUS enum status spt_app_run_in(struct spt_app *app, struct lang_world *w, struct error *err);

// The screen last drawn, a line a row, pushed onto out.
void spt_app_screen(struct spt_app *app, struct platform_buf_list *out);

#endif

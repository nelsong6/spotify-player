// spotify-player's run (lib.rs's run and run_command_line): the command line read, the folders and
// configs made, then a subcommand or the app. Either host calls it: main.c's process (spt_run), or
// the world's app table, which runs it on a thread of ix.exe's (spt_run_world, ORD-698). What
// belongs to a process (its stdout and stderr, its log's sink) comes in through the hooks, so it
// never ends the process itself.
//
// In the world (spt_run_world) nothing of the process's is taken: spt_log's lines go to the world's
// log (platform_log, kb world-owns-every-log) and so does what spt would print; there is no log
// file of spt's own; its one copy is one in the process, not one-copy's file lock, which the old
// build holds while a move starts spt again in the new one; and it draws in a native pane on its
// World, which it never takes from ix.exe's console. It restores its save when the save says spt
// was open (its last run ended by a move, a crash or the host, not by `q`), since entry starts a
// pane's app again with its own words.
//
// Not as the Rust: the session subcommand is spt-session's (out of this port); "--restore" (entry's
// word for an app the world opens again) takes the app's save into it; world.rs and release.rs are
// gone, the world's move replacing them.
#ifndef SPT_RUN_H
#define SPT_RUN_H

#include "base.h"
#include "language.h"

struct spt_run_hooks {
    // Writes text to the process's stderr (to_stderr) or stdout.
    void (*write)(void *ctx, bool to_stderr, str text);
    // From now on spt_log's lines also go to the log file at path (init_logging's file); nullptr
    // for none.
    void (*log_to)(void *ctx, str path);
    void *ctx;
};

// Runs the command line args (after the program's name) and gives the exit code: 1 with
// "Error: <why>" on stderr when it fails, as the Rust's main printed an error.
int spt_run(size_t count, const str *args, struct spt_run_hooks hooks);

// Where the world's run keeps what a test moves elsewhere: each empty for the world's own.
struct spt_run_places {
    str save;      // spt's save file (empty: the world's saves folder's)
    str relay;     // the relay's base URL (empty: the session's, at app.toml's cast_server)
    str relay_key; // the relay's key file, with relay
};

// spt as the world's app (spotify_player.h's spt_world_app) on the thread entry started for it,
// its World w the thread's; places nullptr for the world's own. The exit code, as spt_run's.
int spt_run_world(size_t count, const str *args, struct lang_world *w, const struct spt_run_places *places);

// The log file's name for the local time local_secs (seconds since the epoch, the zone's offset
// added): "spotify-player-<yy-mm-dd-HH-MM>.log", appended to out.
void spt_run_log_name(int64_t local_secs, struct buf *out);

#endif

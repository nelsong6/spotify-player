// spotify-player's run (lib.rs's run and run_command_line): the command line read, the folders and
// configs made, then a subcommand or the app. Either host calls it: main.c's process now, entry's
// app table later (ORD-698). What belongs to a process (its stdout and stderr, its log's sink) comes
// in through the hooks, so it never ends the process itself.
//
// Not as the Rust: the session subcommand is spt-session's (out of this port); "--restore" (entry's
// word for an app the world opens again) takes the app's save into it; world.rs and release.rs are
// gone, the world's move replacing them.
#ifndef SPT_RUN_H
#define SPT_RUN_H

#include "base.h"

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

// The log file's name for the local time local_secs (seconds since the epoch, the zone's offset
// added): "spotify-player-<yy-mm-dd-HH-MM>.log", appended to out.
void spt_run_log_name(int64_t local_secs, struct buf *out);

#endif

// spotify-player (spt) as an app of the world (ix.md §4, §9; kb c-world-is-one-process; ORD-698):
// entry's app table runs spt_world_app on a thread of ix.exe's own, in the app's heap, with its
// World the thread's. spt draws natively in the pane it was started in, takes its keys, clicks and
// resizes as the pane's messages, and keeps its save for a move or a crash. spt as its own program
// is src/main.c's.
#ifndef SPT_SPOTIFY_PLAYER_H
#define SPT_SPOTIFY_PLAYER_H

#include <stddef.h>

#include <base.h>
#include <language.h>

// spt's name in the world's app table.
#define SPT_APP "spt"

// spt's one entry in the world's app table, for both of its faces (lib.rs's run): args are the count
// words after its name, as spt's command line takes them (a subcommand, -c, -C,
// --config-override, --restore).
// - In the one process (entry started it on a thread whose World is w: lang_world_current() == w),
//   the app draws in a native pane on w until `q`, or until entry stops it by closing w. What it
//   would print goes to the world's log.
// - Typed outside the world (ix.md §4, Q1: the launcher runs it standalone, w over the wire or
//   nullptr), it is spt as a program of its own: a subcommand prints to stdout and stderr, and with
//   none the app takes this process's console.
// Its exit code: 0; 1 with why said (in the world, a second spt or no native pane among the
// reasons); 2 for a command line that doesn't parse.
int spt_world_app(const str *args, size_t count, struct lang_world *w);

#endif

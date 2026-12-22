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
#include <language/line.h>
#include <wad_born.h>

// spt's name in the world's app table.
#define SPT_APP "spt"

// spt's entry in the world's app table for a person's words, for both of its faces (lib.rs's run): args are the count
// words after its name, as spt's command line takes them (a subcommand, -C).
// - In the one process (entry started it on a thread whose World is w: lang_world_current() == w),
//   the app draws in a native pane on w until `q`, or until entry stops it by closing w. What it
//   would print goes to the world's log.
// - Typed outside the world (ix.md §4, Q1: the launcher runs it standalone, w over the wire or
//   nullptr), it is spt as a program of its own: a subcommand prints to stdout and stderr, and with
//   none the app takes this process's console.
// Its exit code: 0; 1 with why said (in the world, a second spt or no native pane among the
// reasons); 2 for a command line that doesn't parse.
int spt_world_app(const str *args, size_t count, struct lang_world *w);
// spt's typed entry (kb ix-names-concepts-not-words): run, a SpotifyPlayerWindow, is the app in the pane of its window,
// the system session's spotify, as the world starts it there and a relaunch, a move and the session set bring it back;
// in the world as its save left it when the save says it was open. As spt_world_app with no words; 2 for a run that
// isn't spotify-player's.
int spt_world_typed(const struct lang_app_run *run, struct lang_world *w);

// The line to spotify-player's database (spt_database.h: the play history and the last session), as ix starts, before
// anything of spotify-player's asks; an empty one: none.
void spt_line_set(struct lang_line line);
// The plays and the last session on the house's log from before that database, brought into it, each where there is none
// of its key; once a run of ix. Fails, to be asked again, while this PC hasn't what the PCs share or the database can't
// be asked.
STATUS enum status spt_bring_before(struct error *err);

// What spt-session kept outside ix (history.db, last_session.json, screen.json, keeper.json), which a release with --bring
// spotify brings (ix/wad's wad_bring.h) in the files it wrote in born (<home>\house\born\spotify-player.*), put in
// that database over the line: every play once, the rest only where ix has none of its own, and each read back. Asked
// again, it goes on where it stopped and puts nothing twice. Not on the house's own thread.
STATUS enum status spt_session_born(str born, struct wad_born_came *came, struct error *err);

#endif

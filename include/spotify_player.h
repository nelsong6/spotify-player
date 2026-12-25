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

// Which session this build plays: ix's own (session_app.h), on the PC the backend gives it to, or, while false, the
// one on the home cluster (the settings' cast_server). They are never both on: the cluster's is stopped before ix gets
// its sign-ins.
#define SPT_OWN_SESSION true

// spt's entry in the world's app table for a person's words, for both of its faces (lib.rs's run): args are the count
// words after its name, as spt's command line takes them (a subcommand, -C).
// - In the one process (entry started it on a thread whose World is w: lang_world_current() == w),
//   the app draws in a native pane on w until `q`, or until entry stops it by closing w. What it
//   would print goes to spt's own log.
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

// How the music took what it was told.
enum spt_steered : uint8_t {
    spt_steered_done,
    spt_steered_nothing, // it did nothing: no song is on (a pause: none plays)
    spt_steered_unheard, // it didn't play: its window is closed or muted on every PC, so nobody would hear it
};
// ix's own music session told to "play", "pause", or go to the "next" or the "previous" song: a row of the menu does,
// with no window of the music's here. A window's keys say these too, and "volume/<percent>", "seek/<ms>",
// "shuffle/on|off", "repeat/off|track|context". It is the house's radio alone, whatever Spotify plays elsewhere (kb
// spt-is-our-radio), and play goes on where it left off. Fails, within some seconds, when the session can't be reached.
STATUS enum status spt_steer(str what, enum spt_steered *how, struct error *err);

// The line to spotify-player's database (spt_database.h: the play history, the last session, the shared
// screen, the kept playlists), as ix starts, before anything of spotify-player's asks; an empty one: none.
void spt_line_set(struct lang_line line);
// The plays and the last session on the house's log from before that database, brought into it, each where there is none
// of its key; once a run of ix. Fails, to be asked again, while this PC hasn't what the PCs share or the database can't
// be asked.
STATUS enum status spt_bring_before(struct error *err);

// The music session's part, one an ix, which runs with the world on every PC, a window open or not (SES-1020's P14):
// once ix/secrets holds the session's Spotify sign-in (spotify-player/credentials), this PC plays the session whenever
// the backend gives it to it, and plays it no more once it is given to another. Without a sign-in it starts nothing, and
// says so once in the log and in every window here; it starts by itself once one comes. world is the part's own, told
// while a song plays that a restart would take. Returns at once, the rest on a thread of its own; fails when that can't
// start.
STATUS enum status spt_session_part_start(struct lang_world *world, struct error *err);
// The session stopped here, if it runs, its place recorded: as ix ends, and before world does.
void spt_session_part_stop(void);

// What spt-session kept outside ix (history.db, last_session.json, screen.json, keeper.json), which a release with --bring
// spotify brings (ix/wad's wad_bring.h) in the files it wrote in born (<home>\house\born\spotify-player.*), put in
// that database over the line: every play once, the rest only where ix has none of its own, and each read back. Asked
// again, it goes on where it stopped and puts nothing twice. Not on the house's own thread.
// With SPT_OWN_SESSION its two sign-ins last, from this PC's memory (ix/secrets' secrets_laid_take), and failed until ix
// has both.
STATUS enum status spt_session_born(str born, struct wad_born_came *came, struct error *err);

#endif

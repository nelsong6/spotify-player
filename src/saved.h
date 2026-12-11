// spotify-player's save (ORD-713, kb c-world-app-save-in-the-language), declared in gen/save/ and
// kept by ix/save in spt's mapped file: whether spt was open, the theme chosen this run, the mouse
// left to the terminal, and the CLI's socket for a move to hand across. It is written at a stopping
// spot after an event changes one of them, never on a timer, and flushed at a clean end. Entry asks it whether spt was open (spt_saved_open) and
// starts it with --restore, which reads it back. The page shown is the shared screen's, which the
// session hands back (gen/save/save.proto says why).
#ifndef SPT_SAVED_H
#define SPT_SAVED_H

#include "app_state.h"
#include "save.h"

// Its name in the world's saves folder.
#define SPT_SAVE_APP "spotify-player"

// The generated save (out/gen/save/save/save.h).
struct spt_save;

// Takes a save into the state, under its lock: the theme it names when the configs still have it
// (else app.toml's stays), and the mouse capture.
void spt_save_restore(const struct spt_save *s, struct spt_state *state);
// The save as the state is now, under its lock (its theme's name points into the configs).
void spt_save_fill(struct spt_save *s, const struct spt_state *state);

// The save, open while spt runs.
struct spt_saving {
    struct allocator *a;
    bool open;
    struct save_file file;
    // What was last written, so only a change writes.
    bool written;
    bool was_open, was_mouse_to_terminal;
    const struct spt_theme *was_theme;
    bool failed; // a write that failed, said once
    // The CLI's socket (ORD-698): its token while the save keeps it (0 for none), and the one the
    // restore took from a move, until the socket's start holds it.
    uint64_t cli_token, was_cli_token;
    struct platform_handle cli_taken;
};

// Opens the save (in the saves folder, or at path when it isn't empty) and, with restore, takes it
// into the state; a save that can't be read is logged, and spt opens as configured. Then writes the
// state as it is, open.
STATUS enum status spt_saving_open(struct spt_saving *s, str path, bool restore, struct spt_state *state,
                                   struct allocator *a, struct error *err);
// Writes the state, when it changed since the last write (the stopping spot after an event). A
// failure is logged once.
void spt_saving_write(struct spt_saving *s, struct spt_state *state);
// A clean end: the pages reach the disk now, and the file is let go. Closing a closed one does
// nothing.
void spt_saving_close(struct spt_saving *s);

// The CLI's socket across a move (ix/save's handles, ORD-698). The socket a move handed across,
// which the restore took: true once, with *out the caller's from then on.
bool spt_saving_take_cli(struct spt_saving *s, struct platform_handle *out);
// Keeps h, the CLI's socket, to be handed across in a move, and writes the save listing it at
// once (a move can come before the next event). A save that isn't open keeps nothing.
void spt_saving_keep_cli(struct spt_saving *s, struct platform_handle h, struct spt_state *state);
// The socket's end: whether it went to the new build in a move that went through, so the end
// leaves it (platform_udp_leave) rather than closing it. Either way the save keeps it no longer.
bool spt_saving_let_go_cli(struct spt_saving *s);

// Whether spt was open when its save was last written (for entry): false with no save.
STATUS enum status spt_saved_open(str path, bool *open, struct allocator *a, struct error *err);

#endif

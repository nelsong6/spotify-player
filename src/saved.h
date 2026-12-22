// spotify-player's save (ORD-713, kb c-world-app-save-in-the-language), declared in gen/save/ and
// kept by ix/save in spt's mapped file: whether spt was open, the theme chosen this run, and the
// mouse left to the terminal. It is written at a stopping spot after one of them changes, never on a
// timer, and flushed at a clean end. In the world spt asks it whether it was open (spt_saved_open) as
// it starts, and reads it back if so. The page shown is the shared screen's, which the session
// hands back (gen/save/save.proto says why).
#ifndef SPT_SAVED_H
#define SPT_SAVED_H

#include "app_state.h"
#include "save.h"

// Its name in the world's saves folder.
#define SPT_SAVE_APP "spotify-player"

// The generated save (out/gen/save/save/save.h).
struct spt_save;

// Takes a save into the state, under its lock: the theme it names when the configs still have it
// (else the settings' stays), and the mouse capture.
void spt_save_restore(const struct spt_save *s, struct spt_state *state);
// The save as the state is now, under its lock (its theme's name and its settings point into the
// configs).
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
};

// Opens the save (in the saves folder, or at path when it isn't empty), says what the last window left undone and, with
// restore, takes it into the state; a save that can't be read is logged, and spt opens as configured. Then writes the
// state as it is, open.
STATUS enum status spt_saving_open(struct spt_saving *s, str path, bool restore, struct spt_state *state,
                                   struct allocator *a, struct error *err);
// Writes the state, when it changed since the last write (the stopping spot after an event). A
// failure is logged once.
void spt_saving_write(struct spt_saving *s, struct spt_state *state);
// Keeps what didn't go through any more as spt closed, for the next window to say; nothing when it is empty, or when
// the save is lent to a new build, which has read it.
void spt_saving_undone(struct spt_saving *s, str undone, struct spt_state *state);
// A clean end: the pages reach the disk now, and the file is let go. Closing a closed one does
// nothing.
void spt_saving_close(struct spt_saving *s);

// The save as last written, for the settings in it (spt_configs_load): read beside the open spt when
// one holds it (save_open_shared), so a subcommand has the settings it runs with. Zeroed when there
// is none, or when it can't be read (logged). Cleared with lang_clear from a.
void spt_saved_read(str path, struct spt_save *out, struct allocator *a);

// Whether spt was open when its save was last written (for entry): false with no save.
STATUS enum status spt_saved_open(str path, bool *open, struct allocator *a, struct error *err);

#endif

// The terminal's events (event/mod.rs, page.rs, window.rs, clipboard.rs): keys, the mouse and resizes
// turned into changes to the UI state and requests to the client. A key goes to the popup open or
// the page shown, and then to the global commands; keys pressed toward a keymap's sequence, and a
// count before a key (5j), are kept between presses.
#ifndef SPT_EVENTS_H
#define SPT_EVENTS_H

#include "app_state.h"
#include "base.h"
#include "cast.h"
#include "client.h"
#include "screen_pc.h"
#include "tui_event.h"

// What the events ask of the rest of the world, each with ctx.
struct spt_events_hooks {
    // Sends a request to the client, taking what *r owns.
    void (*send)(void *ctx, struct spt_client_request *r);
    // The clipboard: puts text on it, or appends its text to out.
    STATUS enum status (*copy)(void *ctx, str text, struct error *err);
    STATUS enum status (*paste)(void *ctx, struct buf *out, struct error *err);
    void *ctx;
};

// The command palette's fzt session, kept on this PC while its popup is open.
struct spt_palette_session;
// The play history as it is picked from (events_plays.c).
struct spt_plays_session;

struct spt_events {
    struct spt_state *state;
    struct spt_events_hooks hooks;
    // The shared screen and play here, or nullptr for none (their commands then do nothing).
    struct spt_screen_link *screen;
    struct spt_cast *cast;
    // The palette this PC opened, or nullptr (spt_events_drop gives it back).
    struct spt_palette_session *palette;
    struct spt_plays_session *plays; // or nullptr
};

// Hooks that send to the client and use the desktop's clipboard (platform's).
struct spt_events_hooks spt_events_client_hooks(struct spt_client *c);

// Handles a terminal event (start_event_handler's step) at now_ms on the monotonic clock: a failure
// is logged ("Failed to handle terminal event: ..."), and the shared screen is sent after it. While
// another PC is in control, space takes control and no other key or click does anything.
void spt_events_handle(struct spt_events *e, const struct tui_event *event, uint64_t now_ms);
// Waits until the play history's popup has what it was reading or deleting: a test's, never under the state's lock.
void spt_events_plays_settle(struct spt_events *e);
// Gives back what the events keep between events (the palette's session).
void spt_events_drop(struct spt_events *e);

#endif

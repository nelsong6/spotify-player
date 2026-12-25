// That something the window draws changed: its loop (app.c) sleeps until then. One window is open at a time (run.c).
#ifndef SPT_DRAWN_H
#define SPT_DRAWN_H

// It is drawn again. From any thread, whatever it holds; on the window's own, which draws after all it does, and with no
// window open, nothing.
void spt_drawn_changed(void);
// From the window's own thread: wake is called at each change from now on; nullptr as it closes, after which none comes.
void spt_drawn_watch(void (*wake)(void *ctx), void *ctx);

#endif

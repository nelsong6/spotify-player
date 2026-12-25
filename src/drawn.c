// That something the window draws changed (drawn.h).
#include "drawn.h"

#include "platform/thread.h"

static struct {
    struct platform_mutex lock;
    void (*wake)(void *ctx);
    void *ctx;
    uint64_t thread; // the window's
} drawn_window = {.lock = PLATFORM_MUTEX_INIT};

void spt_drawn_changed(void) {
    platform_mutex_lock(&drawn_window.lock);
    if (drawn_window.wake != nullptr && drawn_window.thread != platform_thread_id()) drawn_window.wake(drawn_window.ctx);
    platform_mutex_unlock(&drawn_window.lock);
}

void spt_drawn_watch(void (*wake)(void *ctx), void *ctx) {
    platform_mutex_lock(&drawn_window.lock);
    drawn_window.wake = wake;
    drawn_window.ctx = ctx;
    drawn_window.thread = platform_thread_id();
    platform_mutex_unlock(&drawn_window.lock);
}

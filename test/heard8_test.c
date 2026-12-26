// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin_ms = 700;
    begin("8");
    int64_t t = spt_cast_now_us();
    pause_it();
    const int before = atomic_load(&opened);
    nap(2300);
    t = spt_cast_now_us();
    play_it();
    play_for(750);
    tell("closed: play", t, 750);
    (void)fprintf(stderr, "  opened %d times meanwhile\n", atomic_load(&opened) - before);
    return end();
}

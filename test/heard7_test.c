// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin_ms = 700;
    begin("7");
    int64_t t = spt_cast_now_us();
    pause_it();
    const int before = atomic_load(&opened);
    nap(2300);
    t = spt_cast_now_us();
    spt_cast_server_soon(server);
    nap(480);
    song++, place = 0;
    play_it();
    play_for(300);
    tell("closed: music comes, 480 ms", t, 800);
    (void)fprintf(stderr, "  opened %d times meanwhile\n", atomic_load(&opened) - before);
    return end();
}

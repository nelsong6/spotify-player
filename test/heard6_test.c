// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin("6");
    int64_t t = spt_cast_now_us();
    pause_it();
    nap(1500); // the session takes them for closed, the PC hasn't closed them yet
    t = spt_cast_now_us();
    play_it();
    play_for(900);
    tell("play as they are about to close", t, 900);
    return end();
}

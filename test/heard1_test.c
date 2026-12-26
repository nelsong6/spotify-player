// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin("1");
    tell("play, the speakers closed", spt_cast_now_us() - 900000, 900);
    int64_t t = spt_cast_now_us();
    pause_it();
    play_for(700);
    tell("pause", t, 700);
    t = spt_cast_now_us();
    play_it();
    play_for(700);
    tell("play", t, 700);
    t = spt_cast_now_us();
    pause_it();
    play_for(600);
    tell("pause", t, 600);
    t = spt_cast_now_us();
    play_it();
    play_for(700);
    tell("play", t, 700);
    return end();
}

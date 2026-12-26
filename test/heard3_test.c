// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin("3");
    int64_t t = spt_cast_now_us();
    pause_it();
    play_for(120);
    play_it();
    play_for(800);
    tell("pause, and play after 120 ms", t, 920);
    t = spt_cast_now_us();
    for (int i = 0; i < 4; i++) {
        pause_it();
        play_for(90);
        play_it();
        play_for(90);
    }
    play_for(800);
    tell("four times pause and play, 90 ms", t, 1520);
    return end();
}

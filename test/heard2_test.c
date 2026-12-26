// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin("2");
    int64_t t = spt_cast_now_us();
    next_song(480);
    play_for(700);
    tell("n (480 ms to load)", t, 1180);
    t = spt_cast_now_us();
    seek_to(place + 1000, 20);
    play_for(700);
    tell("seek on by 1000 (20 ms)", t, 720);
    t = spt_cast_now_us();
    for (int i = 0; i < 4; i++) {
        seek_to(place + 1000, 15);
        play_for(60);
    }
    play_for(700);
    tell("four seeks, 75 ms apart", t, 1000);
    return end();
}

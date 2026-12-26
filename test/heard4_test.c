// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin("4");
    int64_t t = spt_cast_now_us();
    pause_it();
    play_for(200);
    next_song(400); // while paused: nothing is cut
    play_it();
    play_for(700);
    tell("pause, n after 200 ms, play", t, 1300);
    t = spt_cast_now_us();
    song++, place = 0; // it has played out: the next follows it
    play_for(900);
    tell("a song follows by itself", t, 900);
    t = spt_cast_now_us();
    nap(300);
    song++, place = 0;
    play_for(900);
    tell("the next one is 300 ms late", t, 1200);
    return end();
}

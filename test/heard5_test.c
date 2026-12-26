// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

int main(void) {
    begin("5");
    int64_t t = spt_cast_now_us();
    nap(900);
    play_for(800);
    tell("nothing comes for 900 ms", t, 1700);
    t = spt_cast_now_us();
    spt_cast_server_live(server, false);
    nap(30);
    spt_cast_server_live(server, true);
    play_for(1200);
    tell("the PC's call ends and comes anew", t, 1230);
    return end();
}

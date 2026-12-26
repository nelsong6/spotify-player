// TRIAL ONLY, never to land (heard.h).
#include "heard.h"

static void turn(uint16_t volume, uint64_t ms) {
    const int64_t t = spt_cast_now_us();
    spt_cast_server_volume(server, volume);
    play_for(ms);
    char what[64];
    (void)snprintf(what, sizeof what, "volume %u (%.4f)", (unsigned)volume, librespot_volume_to_mapped(volume));
    levels(what, t, (int)ms);
}

int main(void) {
    first_volume = 30000;
    begin("9");
    (void)fprintf(stderr, "begun at %.4f; ", librespot_volume_to_mapped(30000));
    levels("the first sound", spt_cast_now_us() - 1300000, 1300);
    turn(33276, 300);
    turn(0, 300);
    turn(33276, 300);
    turn(65535, 300);
    turn(6553, 300);
    turn(20000, 200);
    int64_t t = spt_cast_now_us();
    spt_cast_server_live(server, false);
    nap(30);
    spt_cast_server_live(server, true);
    play_for(700);
    levels("the call ends and comes anew", t, 730);
    t = spt_cast_now_us();
    pause_it();
    nap(200);
    spt_cast_server_volume(server, 13000);
    nap(100);
    play_it();
    play_for(500);
    levels("pause, turned down, play", t, 800);
    return end();
}

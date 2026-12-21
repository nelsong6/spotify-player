// The music session's part (src/session_part.c, SES-1020's P14), on this PC's own member (house_pc.h, a house of this
// PC alone, in a folder of the test's) and ix/secrets as a test has it. The sign-in is made up, and what stands in
// Spotify's place answers nothing:
// - with no spotify-player/credentials nothing starts: the session isn't placed on the house, and the window says why;
// - once they come, the part goes on by itself: the session is placed, the house gives this PC its lease, and the
//   window's word goes. The session, which reaches nobody, is tried again and never faults;
// - the part ends at once in both.
#include "check.h"
#include "house_pc.h"
#include "platform.h"
#include "problem.h"
#include "session_part.h"

#include <retry.h>
#include <secrets/declare.h>

#define TEST_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(test, "spotify-player", TEST_SECRETS);

static bool says(enum spt_problem_kind kind) {
    struct buf text;
    buf_init(&text, alloc_heap());
    const bool said = spt_problem_get(kind, &text);
    buf_drop(&text);
    return said;
}

static bool says_no_sign_in(void) { return says(spt_problem_sign_in); }
static bool says_nothing(void) { return !says(spt_problem_sign_in) && !says(spt_problem_no_player); }
static bool holds(void) { return str_eq(house_pc_holder(STR(SPT_SESSION_SERVICE)), STR("one")); }

static bool within(uint64_t ms, bool (*cond)(void), struct retry_stop *stop) {
    for (uint64_t end = platform_timer_ms() + ms; platform_timer_ms() < end;) {
        if (cond()) return true;
        (void)retry_pause(stop, 20);
    }
    return cond();
}

int main(void) {
    // this PC's member lasts as long as its ix, and has no end: nothing here is a leak
    alloc_heap_set_default(alloc_process());
    struct allocator *heap = alloc_heap();
    struct error err;
    struct retry_stop *stop = retry_stop_new();
    platform_saves_dir_for_test();
    secrets_for_test();
    struct buf temp, dir;
    buf_init(&temp, heap);
    platform_temp_dir(&temp);
    buf_init(&dir, heap);
    platform_path_join(&dir, buf_str(&temp), STR("spt-session-part"));
    (void)platform_dir_remove_all(buf_str(&dir), &err);

    struct authclient_link *link = authclient_link_new(&(struct authclient_link_config){.self = STR("one")});
    // ports nobody listens on: the session's tries fail there, and none leaves this PC
    const struct librespot_stand_in access = {.port = 1};
    const struct librespot_http_stand_in http = {.port = 1};
    const struct librespot_dealer_stand_in dealer = {.port = 1};
    const struct spt_session_app_config config = {.a = heap,
                                                  .device_name = STR("Home"),
                                                  .initial_volume = 1000,
                                                  .link = link,
                                                  .ap_stand_in = &access,
                                                  .http_stand_in = &http,
                                                  .dealer_stand_in = &dealer};
    // no sign-in: said, and nothing placed
    CHECK(!secrets_has(test_secret_credentials, &(struct secrets_version){0}));
    CHECK(spt_session_part_start_as(&config, &err) == status_ok);
    CHECK(spt_session_part_start_as(&config, &err) != status_ok); // one an ix
    CHECK(within(5000, says_no_sign_in, stop));
    spt_session_part_stop();
    CHECK(says_nothing());

    const struct house_pc_member member = {.pc = STR("one"), .member = 1};
    const struct house_pc_config house = {.dir = buf_str(&dir), .pc = STR("one"), .members = &member, .member_count = 1};
    CHECK(house_pc_start(&house, &err) == status_ok);
    CHECK(house_pc_host(20000, &err) != nullptr);
    CHECK(spt_session_part_start_as(&config, &err) == status_ok);
    CHECK(within(5000, says_no_sign_in, stop));
    (void)retry_pause(stop, 500);
    CHECK(house_pc_holder(STR(SPT_SESSION_SERVICE)).len == 0);

    // they come (made up): the part goes on by itself
    CHECK(secrets_write(test_secret_credentials,
                        STR("{\"username\":\"someone\",\"auth_type\":1,\"auth_data\":\"bWFkZS11cA==\"}"), 0, &err) ==
          status_ok);
    CHECK(within(5000, says_nothing, stop));
    CHECK(within(30000, holds, stop));
    (void)retry_pause(stop, 1500); // its session tried, and tried again
    CHECK(says_nothing() && holds());
    const uint64_t ending = platform_timer_ms();
    spt_session_part_stop();
    CHECK(platform_timer_ms() - ending < 8000); // its login's tries stopped with it
    CHECK(holds()); // the lease stays this PC's member's

    secrets_for_test(); // its save closed
    authclient_link_free(link);
    retry_stop_free(stop);
    buf_drop(&dir);
    buf_drop(&temp);
    return check_end("session_part_test");
}

// The music session's part (src/session_part.c, SES-1020's P14), on ix/secrets as a test has it and a link of its own.
// The sign-in is made up, and what stands in Spotify's place answers nothing:
// - with no spotify-player/credentials nothing starts, and the window says why;
// - once they come, the part goes on by itself: the session follows the backend's job, and the window's word goes. No
//   backend is here to give this PC the job (pcs_test.c runs it), so it plays nothing, and every PC that asks is told so;
// - the part ends at once in both.
#include "cast_serve.h"
#include "check.h"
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

// The session answers here, that it isn't here.
static struct authclient_link *link;
static bool answers_not_here(void) {
    struct error err;
    return spt_session_follow_ask(link, STR("one"), &err) != status_ok && str_eq(error_text(&err), STR(SPT_CAST_NOT_HERE));
}

static bool within(uint64_t ms, bool (*cond)(void), struct retry_stop *stop) {
    for (uint64_t end = platform_timer_ms() + ms; platform_timer_ms() < end;) {
        if (cond()) return true;
        (void)retry_pause(stop, 20);
    }
    return cond();
}

int main(void) {
    // the app and the job it follows last as long as their ix, and have no end: nothing here is a leak
    alloc_heap_set_default(alloc_process());
    struct error err;
    struct retry_stop *stop = retry_stop_new();
    platform_saves_dir_for_test();
    secrets_for_test();
    link = authclient_link_new(&(struct authclient_link_config){.self = STR("one")});
    // ports nobody listens on: none of the session's tries leaves this PC
    const struct librespot_stand_in access = {.port = 1};
    const struct librespot_http_stand_in http = {.port = 1};
    const struct librespot_dealer_stand_in dealer = {.port = 1};
    const struct spt_session_app_config config = {.a = alloc_heap(),
                                                  .device_name = STR("Home"),
                                                  .initial_volume = 1000,
                                                  .link = link,
                                                  .ap_stand_in = &access,
                                                  .http_stand_in = &http,
                                                  .dealer_stand_in = &dealer};
    // no sign-in: said, and nothing started
    CHECK(!secrets_has(test_secret_credentials, &(struct secrets_version){0}));
    CHECK(spt_session_part_start_as(&config, &err) == status_ok);
    CHECK(spt_session_part_start_as(&config, &err) != status_ok); // one an ix
    CHECK(within(5000, says_no_sign_in, stop));
    CHECK(!answers_not_here()); // nobody answers
    spt_session_part_stop();
    CHECK(says_nothing());

    // they come (made up): the part goes on by itself
    CHECK(spt_session_part_start_as(&config, &err) == status_ok);
    CHECK(within(5000, says_no_sign_in, stop));
    CHECK(secrets_write(test_secret_credentials,
                        STR("{\"username\":\"someone\",\"auth_type\":1,\"auth_data\":\"bWFkZS11cA==\"}"), 0, &err) ==
          status_ok);
    CHECK(within(5000, says_nothing, stop));
    CHECK(within(5000, answers_not_here, stop));
    const uint64_t ending = platform_timer_ms();
    spt_session_part_stop();
    CHECK(platform_timer_ms() - ending < 2000);
    CHECK(!answers_not_here());

    secrets_for_test(); // its save closed
    authclient_link_free(link);
    retry_stop_free(stop);
    return check_end("session_part_test");
}

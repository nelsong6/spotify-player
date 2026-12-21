// The music session's part (SES-1020's P14): what starts the session app (session_app.h) on each PC, in place of
// spt-session's pod. See spotify_player.h.
//
// It waits for two things, each told as it comes and never asked for again and again: the session's sign-in in
// ix/secrets, and this PC's member of the house. A login's new credentials are a change to the same secret: the part
// started once, so that changes nothing. Where the session runs is the house's to say (session_app.c); it prefers
// HOUSE_PC_SERVICES, and any PC may hold it.
#include "session_part.h"

#include "buildinfo.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "problem.h"
#include "utils.h"

#include <authclient_link.h>
#include <house_pcs.h>
#include <retry.h>
#include <secrets/declare.h>
#include <stdatomic.h>

// The account's own app at Spotify, whose Web API token spotify-player/web-api-token is (spt-session's app.toml's
// client_id): it names the app, and is no secret.
#define PART_WEB_CLIENT_ID "ef314e67c1d6463cad275eb0ace58c2b"
// The device the session plays as, and its first volume (app.toml's device: "Home", 70 %).
#define PART_DEVICE "Home"
#define PART_VOLUME ((uint16_t)(70U * 65535U / 100U))
// How long one look for this PC's member lasts, so that an ix that ends isn't held up by one still starting.
#define PART_HOUSE_MS ((uint64_t)1000)

#define PART_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(part, "spotify-player", PART_SECRETS);

// One an ix. ready is for the process's life, as what ix/secrets tells of its changes is.
static struct {
    struct spt_session_app_config config;
    struct retry_ready *ready; // told as one of the app's secrets changes
    struct retry_stop *stop;
    struct platform_thread *thread;
    struct spt_session_app *app; // the thread's
} part;

static void part_secret_changed(void *ctx, const struct secrets_change *change) {
    (void)ctx;
    (void)change;
    retry_ready_tell(part.ready);
}

static bool part_signed_in(void *ctx) {
    (void)ctx;
    struct secrets_version version;
    return secrets_has(part_secret_credentials, &version);
}

// Waits for the sign-in, saying once that there is none. False: the part stops.
static bool part_wait_signed_in(void) {
    if (!part_signed_in(nullptr)) {
        spt_log(spt_log_info, "The music session isn't started here: ix/secrets holds no spotify-player/credentials. "
                              "It starts once they come");
        spt_problem_set(spt_problem_sign_in,
                        STR("ix has no Spotify sign-in yet, so no music plays from it (spotify-player/credentials)"));
        struct error err;
        if (retry_ready_wait(part.ready, STR("the Spotify sign-in"), retry_no_limit, part.stop, part_signed_in, nullptr,
                             &err) != status_ok) {
            return false;
        }
    }
    spt_problem_clear(spt_problem_sign_in);
    return true;
}

static void part_run(void *arg) {
    (void)arg;
    if (!part_wait_signed_in()) return;
    struct retry_pace pace = {.first_ms = 1000, .max_ms = 60'000};
    struct error err;
    for (bool waiting = false; !retry_stopped(part.stop);) {
        if (house_pc_host(PART_HOUSE_MS, &err) == nullptr) {
            if (!waiting) spt_log(spt_log_info, "The music session waits for this PC's records: %s", err.text);
            waiting = true;
            if (!retry_pause(part.stop, PART_HOUSE_MS)) return;
            continue;
        }
        struct spt_session_app_config config = part.config;
        if (config.link == nullptr) config.link = authclient_link_ix(); // made before the member is
        if (spt_session_app_start(&config, &part.app, &err) == status_ok) {
            spt_problem_clear(spt_problem_no_player);
            spt_log(spt_log_info, "The music session is the house's to place");
            return;
        }
        spt_log(spt_log_warn, "The music session wasn't placed, and is tried again: %s", err.text);
        struct buf text;
        buf_init(&text, part.config.a);
        buf_format(&text, "The music session doesn't start on this PC: %s", err.text);
        spt_problem_set(spt_problem_no_player, buf_str(&text));
        buf_drop(&text);
        retry_pace_failed(&pace);
        const uint64_t now = platform_timer_ms();
        if (pace.at_ms > now && !retry_pause(part.stop, pace.at_ms - now)) return;
    }
}

STATUS enum status spt_session_part_start_as(const struct spt_session_app_config *config, struct error *err) {
    if (part.thread != nullptr) {
        error_set(err, "the music session's part runs already");
        return status_failed;
    }
    part.config = *config;
    if (part.ready == nullptr) {
        part.ready = retry_ready_new_on(alloc_process());
        secrets_watch_app(part_secrets, part_secret_changed, nullptr);
    }
    part.stop = retry_stop_new();
    if (platform_thread_start(part_run, nullptr, 0, "spt session part", &part.thread, err) != status_ok) {
        retry_stop_free(part.stop);
        part.stop = nullptr;
        return status_failed;
    }
    return status_ok;
}

STATUS enum status spt_session_part_start(struct error *err) {
    static uint32_t prefer[1];
    const struct house_pc *services = house_pc_named(STR(HOUSE_PC_SERVICES));
    prefer[0] = services != nullptr ? services->member : 0;
    const struct spt_session_app_config config = {.a = alloc_heap(),
                                                  .device_name = STR(PART_DEVICE),
                                                  .initial_volume = PART_VOLUME,
                                                  .release = buildinfo_version(),
                                                  .client_id = STR(PART_WEB_CLIENT_ID),
                                                  .kept = spt_kept_playlists,
                                                  .kept_count = sizeof spt_kept_playlists / sizeof *spt_kept_playlists,
                                                  .prefer = prefer,
                                                  .prefer_count = services != nullptr ? 1 : 0};
    return spt_session_part_start_as(&config, err);
}

void spt_session_part_stop(void) {
    if (part.thread == nullptr) return;
    retry_stop_now(part.stop);
    platform_thread_join(part.thread);
    part.thread = nullptr;
    if (part.app != nullptr) spt_session_app_end(part.app);
    part.app = nullptr;
    spt_problem_clear(spt_problem_sign_in);
    spt_problem_clear(spt_problem_no_player);
    retry_stop_free(part.stop);
    part.stop = nullptr;
}

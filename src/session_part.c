// The music session's part (SES-1020's P14): what starts the session app (session_app.h) on each PC, in place of
// spt-session's pod. See spotify_player.h.
//
// It waits for the session's sign-in in ix/secrets, told as it comes and never asked for again and again. A login's new
// credentials are a change to the same secret: the part started once, so that changes nothing. Where the session runs is
// the backend's to say (session_app.c): one of the PCs that keep its databases.
#include "session_part.h"

#include "approval.h"
#include "buildinfo.h"
#include "cli.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/thread.h"
#include "problem.h"
#include "utils.h"

#include <authclient_link.h>
#include <retry.h>
#include <secrets/declare.h>
#include <stdatomic.h>

// The device the session plays as, and its first volume (app.toml's device: "Home", 70 %).
#define PART_DEVICE "Home"
#define PART_VOLUME ((uint16_t)(70U * 65535U / 100U))

#define PART_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(part, "spotify-player", PART_SECRETS);

// One an ix. ready is for the process's life, as what ix/secrets tells of its changes is.
static struct {
    struct spt_session_app_config config;
    struct retry_ready *ready; // told as one of the app's secrets changes
    struct retry_stop *stop;
    struct platform_thread *thread;
    struct spt_session_app *app; // the thread's; stopped, it stays, as the backend's job is its own
    struct buf library_file;     // config's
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
    while (!retry_stopped(part.stop)) {
        struct spt_session_app_config config = part.config;
        if (config.link == nullptr) config.link = authclient_link_ix();
        if (spt_session_app_start(&config, &part.app, &err) == status_ok) {
            spt_problem_clear(spt_problem_no_player);
            spt_log(spt_log_info, "The music session plays here once the backend gives it to this PC");
            return;
        }
        spt_log(spt_log_warn, "The music session can't be given to this PC, and is tried again: %s", err.text);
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
    if (part.thread != nullptr || part.app != nullptr) {
        error_set(err, "the music session's part has been started");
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

STATUS enum status spt_session_part_start(struct lang_world *world, struct error *err) {
    struct buf folder;
    buf_init(&folder, alloc_heap());
    buf_init(&part.library_file, alloc_process());
    struct error none; // no home: every session asks for the library anew
    if (spt_cli_default_cache_folder(&folder, &none) == status_ok) {
        platform_path_join(&part.library_file, buf_str(&folder), STR("session_library.json"));
    }
    buf_drop(&folder);
    // TRIAL ONLY, never to land: in the made-up PC alone, a made-up Spotify on its loopback, and no other can be reached.
    static const uint8_t key[] = {
            0xae, 0xae, 0x7d, 0x61, 0x95, 0x96, 0xff, 0xa5, 0x96, 0x25, 0x12, 0x5c, 0x31, 0x3e, 0x4d, 0xb1,
            0xd5, 0x7c, 0xd7, 0xe7, 0x4c, 0xe1, 0xa5, 0xb2, 0xc1, 0x52, 0x48, 0x9b, 0x86, 0x3b, 0x8d, 0xb2,
            0x7b, 0x33, 0xf9, 0x57, 0x6f, 0xbe, 0x0b, 0x1b, 0x44, 0xf8, 0x31, 0x76, 0x06, 0x96, 0x35, 0x7c,
            0x7f, 0xb2, 0xb9, 0x16, 0xb0, 0xa9, 0x23, 0x64, 0xfb, 0x5f, 0xf5, 0xc2, 0x8c, 0x63, 0xde, 0x12,
            0x4e, 0xd1, 0x7b, 0xa4, 0xe1, 0x7f, 0x3a, 0x63, 0x1e, 0x04, 0xc2, 0xf1, 0x4b, 0x2b, 0xc8, 0x59,
            0xfb, 0x68, 0x49, 0x84, 0x67, 0xf7, 0xb2, 0x1b, 0x68, 0xb4, 0xce, 0x49, 0x0a, 0xbe, 0x75, 0x70,
            0x49, 0x31, 0xfe, 0xab, 0xcf, 0x55, 0xc7, 0xfc, 0x28, 0x5f, 0x30, 0xb9, 0xe9, 0xd0, 0xe9, 0x4b,
            0x87, 0xe9, 0xde, 0x5c, 0x25, 0x53, 0x6a, 0xda, 0x94, 0x7c, 0x40, 0x5a, 0x45, 0x5a, 0xce, 0xbd,
            0x52, 0x3a, 0x66, 0x8f, 0x77, 0x19, 0x6c, 0x9e, 0xd5, 0x5f, 0x9c, 0xab, 0x32, 0x1e, 0x88, 0xf7,
            0x15, 0xa0, 0x2f, 0xbf, 0x80, 0x29, 0x30, 0x35, 0xfa, 0xf8, 0xf9, 0x9c, 0x0f, 0x8f, 0x7c, 0x7c,
            0x92, 0x1c, 0xd6, 0x9c, 0x03, 0xe9, 0xbe, 0x50, 0xbd, 0x83, 0xc9, 0x80, 0xdd, 0x6a, 0x38, 0xfb,
            0x8a, 0x92, 0xdc, 0x1a, 0xc5, 0x53, 0x50, 0xff, 0xa6, 0xe9, 0xf2, 0xfa, 0x92, 0x90, 0x1a, 0x89,
            0x1f, 0x58, 0xe2, 0xbf, 0x0d, 0xc1, 0xe5, 0xef, 0x2b, 0xeb, 0xe0, 0xd6, 0x1b, 0xb6, 0x15, 0x93,
            0x32, 0xd1, 0x6a, 0x61, 0xc9, 0x74, 0x71, 0x92, 0x4d, 0x3c, 0xc0, 0x82, 0x67, 0xcb, 0x6f, 0x4b,
            0xe8, 0x43, 0xba, 0xc6, 0xb6, 0xeb, 0xbe, 0xc2, 0xcc, 0x88, 0xd0, 0xd3, 0xba, 0x65, 0x43, 0xce,
            0xf7, 0x04, 0x84, 0x2a, 0x83, 0x1a, 0xf2, 0x33, 0xe1, 0x84, 0x7d, 0xe2, 0x2b, 0x2d, 0xae, 0x17};
    static const struct librespot_stand_in access = {.port = 4071, .server_key = key, .server_key_len = sizeof key};
    static const struct librespot_http_stand_in http = {.port = 4072};
    static const struct librespot_dealer_stand_in dealer = {.port = 4073};
    const bool made_up = platform_file_exists(STR("/home/nelson/spotify"));
    const struct spt_session_app_config config = {.a = alloc_heap(),
                                                  .ap_stand_in = made_up ? &access : nullptr,
                                                  .http_stand_in = made_up ? &http : nullptr,
                                                  .dealer_stand_in = made_up ? &dealer : nullptr,
                                                  .device_name = STR(PART_DEVICE),
                                                  .initial_volume = PART_VOLUME,
                                                  .release = buildinfo_version(),
                                                  .client_id = STR(SPT_WEB_CLIENT_ID),
                                                  .kept = spt_kept_playlists,
                                                  .kept_count = sizeof spt_kept_playlists / sizeof *spt_kept_playlists,
                                                  .world = world,
                                                  .library_file = buf_str(&part.library_file)};
    return spt_session_part_start_as(&config, err);
}

void spt_session_part_stop(void) {
    if (part.thread == nullptr) return;
    retry_stop_now(part.stop);
    platform_thread_join(part.thread);
    part.thread = nullptr;
    if (part.app != nullptr) spt_session_app_end(part.app);
    spt_problem_clear(spt_problem_sign_in);
    spt_problem_clear(spt_problem_no_player);
    retry_stop_free(part.stop);
    part.stop = nullptr;
}

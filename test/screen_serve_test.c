// The shared screen over the PCs' link (src/screen_serve.c and src/screen_pc.c, SES-1020's P13): one link in this
// process, which answers its own PC, stands for the PC holding the session and for each PC asking it ("one" runs
// spt's own side; "two" is a bare call that passes for another PC, as authclient_link_call.from allows a test).
//
// - only the PC in control changes the screen, it is kept, and every PC hears of it, of the PCs and of the playback;
// - spt's side takes control, sends its screen, gives it up when another PC takes it, and keeps it over a handover;
// - what the PCs are shown of a playback reads as one (src/session_shown.c).
#include "check.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "player.h"
#include "problem.h"
#include "screen_pc.h"
#include "screen_serve.h"
#include "session_shown.h"

#include <retry.h>
#include <stdatomic.h>

static struct retry_stop *paused;
static struct authclient_link *link;

// Whether cond says true within 5 s, looked at every 20 ms.
static bool within(bool (*cond)(void)) {
    for (int waited = 0; waited <= 5000; waited += 20) {
        if (cond()) return true;
        (void)retry_pause(paused, 20);
    }
    return false;
}

// --- The screen kept, in the test's memory

static struct {
    struct platform_mutex lock;
    struct buf kept;
} house = {.lock = PLATFORM_MUTEX_INIT};

STATUS static enum status house_load(void *ctx, struct buf *out, struct error *err) {
    (void)ctx, (void)err;
    platform_mutex_lock(&house.lock);
    buf_put(out, buf_str(&house.kept));
    platform_mutex_unlock(&house.lock);
    return status_ok;
}

STATUS static enum status house_keep(void *ctx, str screen_json, struct error *err) {
    (void)ctx, (void)err;
    platform_mutex_lock(&house.lock);
    buf_clear(&house.kept);
    buf_put(&house.kept, screen_json);
    platform_mutex_unlock(&house.lock);
    return status_ok;
}

static bool kept_is(str screen) {
    platform_mutex_lock(&house.lock);
    const bool same = str_eq(buf_str(&house.kept), screen);
    platform_mutex_unlock(&house.lock);
    return same;
}

// --- "two": the last line it was sent

static struct {
    struct platform_mutex lock;
    struct buf last;
    struct authclient_link_call call;
    struct platform_thread *thread;
} two = {.lock = PLATFORM_MUTEX_INIT};

static bool two_part(void *ctx, str bytes) {
    (void)ctx;
    platform_mutex_lock(&two.lock);
    buf_clear(&two.last);
    buf_put(&two.last, bytes);
    platform_mutex_unlock(&two.lock);
    return true;
}

static void two_run(void *arg) {
    (void)arg;
    struct error err;
    (void)authclient_link_ask(link, &two.call, &err);
}

static bool two_sees(const char *text) {
    platform_mutex_lock(&two.lock);
    const bool seen = str_find(buf_str(&two.last), str_from(text)) < two.last.len;
    platform_mutex_unlock(&two.lock);
    return seen;
}

STATUS static enum status say_as(str from, str line, struct error *err) {
    struct authclient_link_call call = {
        .pc = STR("one"), .kind = STR(SPT_SCREEN_SAY_KIND), .body = line, .from = from, .timeout_ms = 5000};
    return authclient_link_ask(link, &call, err);
}

static bool two_no_controller(void) { return two_sees("{\"controller\":null,\"screen\":null,\"pcs\":[]"); }
static bool two_in_control(void) { return two_sees("{\"controller\":\"two\","); }
static bool two_sees_library(void) { return two_sees("\"screen\":{\"made\":\"up\"}"); }
static bool two_sees_pcs(void) { return two_sees("\"pcs\":[{\"id\":\"two\",\"name\":\"two\",\"muted\":true}]"); }
static bool two_sees_playback(void) { return two_sees("\"playback\":{\"at_ms\":1}"); }
static bool two_sees_problem(void) { return two_sees("\"kind\":\"radio_stopped\",\"text\":\"made up\""); }
static bool two_sees_none(void) { return two_sees("\"problems\":[]"); }
static bool one_in_control(void) { return two_sees("{\"controller\":\"one\","); }
static bool two_sees_ones(void) { return one_in_control() && two_sees("\"screen\":{\"history\""); }
static bool kept_made_up(void) { return kept_is(STR("{\"made\":\"up\"}")); }

// --- "one", spt's own side

static struct spt_screen_link one;
static _Atomic bool held = true;

static str where(void *ctx, struct retry_stop *stop) {
    (void)stop;
    (void)ctx;
    return atomic_load(&held) ? STR("one") : STR("");
}

static bool one_settled(void) { return spt_screen_is_settled(&one); }
static bool one_locked(void) { return spt_screen_is_locked(&one); }
static bool one_unlocked(void) { return !spt_screen_is_locked(&one); }

static bool one_has_problem(void) {
    struct spt_problems now = {0};
    spt_problems_current(&now, alloc_heap());
    bool found = false;
    for (size_t i = 0; i < now.items.len; i++) found = found || now.items.items[i].kind.kind == spt_problem_screen;
    decl_drop(&spt_problems_decl, &now);
    return found;
}

// --- The playback the PCs are shown

static void a_playback_reads(void) {
    struct buf item, json;
    buf_init(&item, alloc_heap());
    buf_init(&json, alloc_heap());
    struct error err;
    CHECK(spt_shown_compact(STR("{\"type\": \"track\",\n \"id\": \"4iV5W9uYEdYUVa79Axb7Rh\", \"name\": \"A song\",\n"
                                "\"available_markets\": [\"US\"], \"duration_ms\": 60000, \"explicit\": false,\n"
                                "\"artists\": [{\"id\": \"0OdUWJ0sBjDrqHygGUXeCF\", \"name\": \"Somebody\"}],\n"
                                "\"album\": {\"id\": \"2up3OPMp9Tb4dAKM2erWXQ\", \"name\": \"An album\","
                                "\"available_markets\": [\"US\"], \"artists\": [], \"images\": []}}"),
                            &item, alloc_heap(), &err) == status_ok);
    CHECK(str_find(buf_str(&item), STR("available_markets")) == item.len);
    CHECK(str_find(buf_str(&item), STR("\n")) == item.len);
    const struct spt_shown_playback p = {.item_json = buf_str(&item),
                                         .context_uri = STR("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M"),
                                         .device_id = STR("home"),
                                         .device_name = STR("Home"),
                                         .progress_ms = 1234,
                                         .has_volume = true,
                                         .volume_percent = spt_shown_volume_percent(LIBRESPOT_MAX_VOLUME),
                                         .is_playing = true,
                                         .shuffle = true,
                                         .repeat_context = true};
    spt_shown_playback_write(&p, 5, &json);
    struct spt_playback read;
    if (spt_playback_read(buf_str(&json), &read, alloc_heap(), &err) == status_ok) {
        CHECK(read.is_playing && read.shuffle_state && read.repeat_state == spt_repeat_context);
        CHECK(read.has_progress && read.progress_ms == 1234 && read.timestamp_ms == 5);
        CHECK(read.device.has_id && str_eq(buf_str(&read.device.name), STR("Home")));
        CHECK(read.device.has_volume && read.device.volume_percent == 100);
        CHECK(read.has_context && str_eq(buf_str(&read.context_type), STR("playlist")));
        CHECK(read.has_item && read.item.kind == spt_playable_track && str_eq(buf_str(&read.item.name), STR("A song")));
        spt_playback_drop(&read);
    } else {
        (void)fprintf(stderr, "the playback: %s\n%.*s\n", err.text, (int)json.len, json.ptr);
        CHECK(false);
    }
    buf_drop(&json);
    buf_drop(&item);

    struct buf endpoint;
    buf_init(&endpoint, alloc_heap());
    CHECK(spt_shown_endpoint(STR("spotify:episode:abc"), &endpoint) && str_eq(buf_str(&endpoint), STR("episodes/abc")));
    CHECK(!spt_shown_endpoint(STR("spotify:local:x"), &endpoint) && !spt_shown_endpoint(STR(""), &endpoint));
    buf_drop(&endpoint);

    // the player's own word: playing, moved, then nothing loaded
    struct spt_shown shown;
    spt_shown_init(&shown, alloc_heap());
    struct librespot_player_event e = {.kind = librespot_player_playing, .position_ms = 10};
    CHECK(librespot_spotify_uri_read(STR("spotify:track:4iV5W9uYEdYUVa79Axb7Rh"), &e.track_id, &err) == status_ok);
    CHECK(spt_shown_told(&shown, &e, 100) && shown.is_playing && shown.position_ms == 10 && shown.at_ms == 100);
    CHECK(str_eq(buf_str(&shown.track_uri), STR("spotify:track:4iV5W9uYEdYUVa79Axb7Rh")));
    e.kind = librespot_player_preloading;
    CHECK(!spt_shown_told(&shown, &e, 200) && shown.at_ms == 100);
    e.kind = librespot_player_stopped;
    CHECK(spt_shown_told(&shown, &e, 300) && !shown.is_playing && shown.track_uri.len == 0);
    spt_shown_drop(&shown);
}

int main(void) {
    struct allocator *heap = alloc_heap();
    struct error err;
    paused = retry_stop_new();
    buf_init(&house.kept, heap);
    buf_init(&two.last, heap);
    link = authclient_link_new(&(struct authclient_link_config){.self = STR("one")});
    struct spt_screen_server *server = nullptr;
    const struct spt_screen_server_config config = {.a = heap, .link = link, .load = house_load, .keep = house_keep};
    CHECK(spt_screen_server_start(&config, &server, &err) == status_ok);
    CHECK(say_as(STR("two"), STR("{\"take\":{\"pc\":\"two\"}}\n"), &err) != status_ok);
    CHECK(str_find(error_text(&err), STR(SPT_CAST_NOT_HERE)) < error_text(&err).len);

    spt_screen_server_live(server, true);
    two.call = (struct authclient_link_call){
        .pc = STR("one"), .kind = STR(SPT_SCREEN_KIND), .from = STR("two"), .part = two_part};
    CHECK(platform_thread_start(two_run, nullptr, 0, "two", &two.thread, &err) == status_ok);
    CHECK(within(two_no_controller));

    // only the PC in control changes the screen, whatever name it says; it is kept
    CHECK(say_as(STR("two"), STR("{\"take\":{\"pc\":\"two\"}}\n"), &err) == status_ok);
    CHECK(within(two_in_control));
    CHECK(say_as(STR("three"), STR("{\"screen\":{\"pc\":\"two\",\"screen\":\"ignored\"}}\n"), &err) == status_ok);
    CHECK(say_as(STR("two"), STR("{\"screen\":{\"pc\":\"two\",\"screen\":{\"made\":\"up\"}}}\n"), &err) == status_ok);
    CHECK(within(two_sees_library) && within(kept_made_up));
    CHECK(say_as(STR("two"), STR("\"follow\"\n"), &err) != status_ok);

    // every PC hears of the PCs playing it and of the playback
    spt_screen_server_pcs(server, &(struct spt_cast_pc){.name = STR("two"), .muted = true}, 1);
    CHECK(within(two_sees_pcs));
    spt_screen_server_playback(server, STR("{\"at_ms\":1}"));
    CHECK(within(two_sees_playback) && two_sees_library());

    // and of the session's problems, which aren't this PC's own
    spt_session_problem_set(spt_problem_radio_stopped, STR("made up"));
    struct spt_problems problems = {0};
    spt_session_problems_current(&problems, heap);
    spt_screen_server_problems(server, &problems);
    CHECK(within(two_sees_problem) && !spt_problem_get(spt_problem_radio_stopped, &house.kept));
    spt_session_problem_clear(spt_problem_radio_stopped);
    spt_session_problems_current(&problems, heap);
    spt_screen_server_problems(server, &problems);
    CHECK(within(two_sees_none));

    // spt's side: locked while two is in control
    struct spt_configs configs;
    CHECK(spt_configs_load(&configs, nullptr, STR("spt-screen-test-not-there"), heap, &err) == status_ok);
    struct spt_state state;
    spt_state_init(&state, &configs, heap);
    struct spt_client client = {.a = heap, .state = &state};
    spt_screen_init_own(&one, &state, &client, (struct spt_cast_session){.link = link, .where = where},
                       STR("one"), heap);
    CHECK(spt_screen_start(&one, &err) == status_ok);
    CHECK(within(one_settled) && within(one_locked));
    struct spt_pc_list pcs = {0};
    spt_screen_pcs(&one, &pcs, heap);
    CHECK(pcs.items.len == 1 && pcs.items.items[0].muted);
    decl_drop(&spt_pc_list_decl, &pcs);

    // it takes control and its own screen is everyone's; two takes it back
    spt_screen_take_control(&one);
    CHECK(within(two_sees_ones) && one_unlocked());
    CHECK(say_as(STR("two"), STR("{\"take\":{\"pc\":\"two\"}}\n"), &err) == status_ok);
    CHECK(within(one_locked));

    // a handover: one in control as the session leaves keeps it once a PC holds it again
    spt_screen_take_control(&one);
    CHECK(within(one_in_control) && within(one_unlocked));
    atomic_store(&held, false);
    spt_screen_server_live(server, false);
    platform_thread_join(two.thread); // two's stream has ended
    CHECK(within(one_has_problem) && one_unlocked());
    two.call = (struct authclient_link_call){
        .pc = STR("one"), .kind = STR(SPT_SCREEN_KIND), .from = STR("two"), .part = two_part};
    spt_screen_server_live(server, true);
    CHECK(platform_thread_start(two_run, nullptr, 0, "two", &two.thread, &err) == status_ok);
    atomic_store(&held, true);
    CHECK(within(two_sees_ones) && one_unlocked());

    spt_screen_drop(&one);
    spt_state_drop(&state);
    spt_configs_drop(&configs);
    a_playback_reads();
    authclient_link_leave(link, &two.call);
    platform_thread_join(two.thread);
    spt_screen_server_end(server);
    authclient_link_free(link);
    buf_drop(&two.last);
    buf_drop(&house.kept);
    retry_stop_free(paused);
    spt_problems_finish();
    spt_session_problems_finish();
    return check_end("screen_serve_test");
}

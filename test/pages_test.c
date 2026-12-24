// A quit doesn't wait for a session that doesn't answer. On loopback, on made-up data.
#include "app_state.h"
#include "check.h"
#include "client.h"
#include "events.h"
#include "platform/ipc.h"
#include "platform/system.h"
#include "platform/test_waited.h"
#include "problem.h"
#include "relay.h"
#include "screen_pc.h"
#include "ui.h"

static struct spt_configs configs;
static struct spt_state state;
static struct spt_client client;
static struct buf base;
static uint16_t nobody; // a loopback port nobody listens on until a test does: free a moment ago

static void state_up(void) {
    struct buf cache;
    buf_init(&cache, alloc_heap());
    platform_temp_dir(&cache);
    buf_put(&cache, STR("/spt-pages-test-not-there"));
    struct error err;
    CHECK(spt_configs_load(&configs, nullptr, buf_str(&cache), alloc_heap(), &err) == status_ok);
    buf_drop(&cache);
    spt_state_init(&state, &configs, alloc_heap());
    spt_client_init_at(&client, &state, buf_str(&base), alloc_heap());
    client.relay.reconnect_ms = 200;
    client.relay.reconnect_interval_ms = 50;
}

static void state_down(void) {
    spt_client_drop(&client);
    spt_state_drop(&state);
    spt_configs_drop(&configs);
}

// A page's request on its way to a session that doesn't answer is given up as spt ends.
static void a_quit_is_quick(void) {
    state_up();
    client.relay.reconnect_ms = 60000;
    struct error err;
    CHECK(spt_client_start(&client, 1, &err) == status_ok);
    for (int i = 0; i < 3; i++) {
        struct spt_client_request r = {.kind = spt_request_get_browse_categories};
        spt_client_send(&client, &r);
    }
    struct platform_waited waited;
    platform_waited_begin(&waited);
    spt_client_stop(&client);
    CHECK(platform_waited_end(&waited) < 5000);
    state_down();
}

int main(void) {
    platform_saves_dir_for_test();
    secrets_for_test();
    struct error err;
    struct platform_tcp_listener was;
    bool in_use = false;
    CHECK(platform_tcp_listen(0, &was, &nobody, &in_use, &err) == status_ok);
    platform_tcp_listener_close(&was);
    buf_init(&base, alloc_heap());
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)nobody);
    CHECK(secrets_write(spt_relay_key_secret(), STR("made-up-key"), 0, &err) == status_ok);

    a_quit_is_quick();

    (void)secrets_remove(spt_relay_key_secret(), &err);
    secrets_for_test();
    buf_drop(&base);
    spt_problems_finish();
    return check_end("pages_test");
}

// The CLI's socket across the world's move (ORD-698): spt's save keeps it, the move hands it to the
// new build, the old spt leaves it, and the new build's spt answers `spt playback ...` at the same
// port, then closes it at its own end. As ix/save's handle test does, the new
// build is this process: what goes across is a real copy on Windows and the same descriptor on Unix.
// Nothing calls Spotify: the app is never started, only its save and its socket.
#include "app.h"
#include "check.h"
#include "cli.h"
#include "platform/file.h"
#include "platform/process.h"
#include "platform/system.h"
#include "platform/thread.h"
#include "problem.h"
#include "save.h"

static struct spt_configs configs;
static struct buf save_file, key_path;

static void configs_up(void) {
    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, alloc_heap());
    spt_keymap_config_default(&configs.keymap, alloc_heap());
    spt_theme_config_default(&configs.theme, alloc_heap());
    // a port the OS picks
    configs.app.client_port = 0;
    buf_init(&configs.config_folder, alloc_heap());
    buf_init(&configs.cache_folder, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-move-%llx", (unsigned long long)r);
    platform_path_join(&configs.cache_folder, buf_str(&temp), (str){leaf, (size_t)len});
    platform_path_join(&configs.config_folder, buf_str(&configs.cache_folder), STR("config"));
    buf_drop(&temp);
    CHECK(platform_dir_create_all(buf_str(&configs.config_folder), &err) == status_ok);
    buf_init(&key_path, alloc_heap());
    spt_relay_key_path(&key_path, spt_session_folder(&configs));
    buf_init(&save_file, alloc_heap());
    platform_path_join(&save_file, buf_str(&configs.cache_folder), STR("spotify-player-move.save"));
}

static void configs_down(void) {
    struct error err;
    CHECK(platform_dir_remove_all(buf_str(&configs.cache_folder), &err) == status_ok);
    buf_drop(&save_file);
    buf_drop(&key_path);
    spt_app_config_drop(&configs.app);
    spt_keymap_config_drop(&configs.keymap);
    spt_theme_config_drop(&configs.theme);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
}

// An spt with its save open (restored when restore) and its CLI's socket started, as run_app
// starts it; the relay is at a port where nothing listens, and nothing asks it.
static void spt_up(struct spt_app *app, struct spt_cli_server *server, bool restore) {
    spt_app_init_at(app, &configs, STR("http://127.0.0.1:9"), buf_str(&key_path), alloc_heap());
    struct error err;
    CHECK(spt_app_save(app, buf_str(&save_file), restore, &err) == status_ok);
    *server = (struct spt_cli_server){0};
    spt_cli_start_socket(server, app);
    CHECK(server->bound);
}

static void spt_down(struct spt_app *app, struct spt_cli_server *server) {
    spt_cli_server_stop(server);
    spt_app_drop(app);
}

// Whether an spt answers at port: a subcommand's empty datagram, answered with an empty one from
// the port, within a bounded wait (the receive is a thread's, stopped when it's late).
struct asked {
    struct platform_udp *u;
    uint16_t port;
    struct platform_queue *done; // bool: answered
};

static void ask_run(void *arg) {
    struct asked *q = arg;
    char got[8];
    size_t n = 1;
    struct platform_udp_peer from;
    enum platform_udp_failure why = platform_udp_other;
    struct error err;
    bool answered = platform_udp_receive(q->u, got, sizeof got, &n, &from, &why, &err) == status_ok && n == 0 &&
                    from.port == q->port;
    (void)platform_queue_send(q->done, &answered);
}

static bool answers_at(uint16_t port) {
    struct platform_udp client;
    uint16_t client_port = 0;
    bool in_use = false;
    struct error err;
    CHECK(platform_udp_bind(0, &client, &client_port, &in_use, &err) == status_ok);
    struct asked q = {&client, port, platform_queue_new(alloc_heap(), sizeof(bool))};
    struct platform_thread *t;
    CHECK(platform_thread_start(ask_run, &q, 0, "ask", &t, &err) == status_ok);
    CHECK(platform_udp_send_to(&client, platform_udp_loopback(port), STR(""), &err) == status_ok);
    bool answered = false;
    if (platform_queue_recv_ms(q.done, &answered, 10000) != platform_recv_got) {
        platform_udp_stop(&client);
        (void)platform_queue_recv_ms(q.done, &answered, 10000);
        answered = false;
    }
    platform_thread_join(t);
    platform_queue_unref(q.done);
    platform_udp_close(&client);
    return answered;
}

static void the_socket_goes_across_a_move(void) {
    // The old build: its spt keeps its socket in its save.
    struct spt_app old_app;
    struct spt_cli_server old_server;
    spt_up(&old_app, &old_server, false);
    uint16_t port = old_server.port;
    CHECK(port != 0);
    CHECK(answers_at(port));

    // The move: the old world hands what the saves keep to the new build, which confirms.
    struct error err;
    struct save_handing handing;
    CHECK(save_handing_start(5000, &handing, &err) == status_ok);
    CHECK(handing.os.len == 1);
    struct platform_process child = {0};
    CHECK(platform_process_open(platform_process_id(), &child, &err) == status_ok);
    struct buf table, left_out;
    buf_init(&table, alloc_heap());
    buf_init(&left_out, alloc_heap());
    save_handing_give(&handing, &child, &table, &left_out);
    CHECK(left_out.len == 0);
    save_handing_done(&handing);
    save_handing_end(&handing);
    platform_process_close(&child);

    // The old build's spt ends: the socket went to the new build, so it leaves it rather than
    // closing it (a save is open in one place at a time, so here the old spt ends first; in a move
    // its save is lent to the new build).
    spt_down(&old_app, &old_server);

    // The new world: the handles collected before any app starts; its spt takes the socket on its
    // restore, still bound at the port, and answers there.
    CHECK(save_handles_collect(buf_str(&table), &err) == status_ok);
    buf_drop(&table);
    buf_drop(&left_out);
    struct spt_app new_app;
    struct spt_cli_server new_server;
    spt_up(&new_app, &new_server, true);
    CHECK(new_server.port == 0);
    CHECK(save_handles_release() == 0);
    CHECK(answers_at(port));

    // The new build's spt ends with no move: the socket is closed, and the port is free again.
    spt_down(&new_app, &new_server);
    struct platform_udp again;
    uint16_t bound = 0;
    bool in_use = false;
    CHECK(platform_udp_bind(port, &again, &bound, &in_use, &err) == status_ok);
    CHECK(bound == port);
    platform_udp_close(&again);
}

// After a crash nothing comes across: the restore takes nothing, and spt binds the port again.
static void after_a_crash_it_binds_again(void) {
    struct spt_app app;
    struct spt_cli_server server;
    spt_up(&app, &server, true);
    CHECK(server.port != 0);
    CHECK(answers_at(server.port));
    spt_down(&app, &server);
}

int main(void) {
    configs_up();
    the_socket_goes_across_a_move();
    after_a_crash_it_binds_again();
    configs_down();
    spt_problems_finish();
    return check_end("move_test");
}

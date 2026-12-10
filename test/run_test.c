// spt's run (run.h) as main.c drives it: the command line's own exits, the folders and configs it
// makes, a subcommand's output and the failures it prints. The app itself is app_test's; nothing
// here calls Spotify or takes a terminal.
#include "check.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/system.h"
#include "run.h"

static struct buf run_out, run_err, run_log;

static void test_write(void *ctx, bool to_stderr, str text) {
    (void)ctx;
    buf_put(to_stderr ? &run_err : &run_out, text);
}

static void test_log_to(void *ctx, str path) {
    (void)ctx;
    buf_put(&run_log, path);
}

static int run(size_t count, const str *args) {
    run_out.len = 0;
    run_err.len = 0;
    run_log.len = 0;
    return spt_run(count, args, (struct spt_run_hooks){.write = test_write, .log_to = test_log_to});
}

#define RUN(...) run(sizeof(const str[]){__VA_ARGS__} / sizeof(str), (const str[]){__VA_ARGS__})

static bool text_is(struct buf *b, const char *want) {
    return str_eq(buf_str(b), str_from(want));
}

static void log_names_are_the_minutes(void) {
    struct buf name;
    buf_init(&name, alloc_heap());
    spt_run_log_name(1796907959, &name); // 2026-12-10 13:05:59
    CHECK(text_is(&name, "spotify-player-26-12-10-13-05.log"));
    name.len = 0;
    spt_run_log_name(951868740, &name); // 2000-02-29 23:59
    CHECK(text_is(&name, "spotify-player-00-02-29-23-59.log"));
    name.len = 0;
    spt_run_log_name(-3600, &name); // 1969-12-31 23:00
    CHECK(text_is(&name, "spotify-player-69-12-31-23-00.log"));
    buf_drop(&name);
}

static void the_command_line_s_own_exits(void) {
    CHECK(RUN(STR("--version")) == 0);
    CHECK(text_is(&run_out, "spotify_player dev\n") && run_err.len == 0);
    // entry's --restore is the run's, not clap's
    CHECK(RUN(STR("--restore"), STR("--version")) == 0);
    CHECK(text_is(&run_out, "spotify_player dev\n"));
    CHECK(RUN(STR("--bogus")) == 2);
    CHECK(run_out.len == 0 && run_err.len > 0);
}

static struct buf folder, config_folder, cache_folder;

static void folders_up(void) {
    buf_init(&folder, alloc_heap());
    buf_init(&config_folder, alloc_heap());
    buf_init(&cache_folder, alloc_heap());
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-run-%llx", (unsigned long long)r);
    platform_path_join(&folder, buf_str(&temp), (str){leaf, (size_t)len});
    buf_drop(&temp);
    platform_path_join(&config_folder, buf_str(&folder), STR("config"));
    platform_path_join(&cache_folder, buf_str(&folder), STR("cache"));
}

static void folders_down(void) {
    struct error err;
    CHECK(platform_dir_remove_all(buf_str(&folder), &err) == status_ok);
    buf_drop(&cache_folder);
    buf_drop(&config_folder);
    buf_drop(&folder);
}

static bool exists_in(struct buf *dir, const char *leaf) {
    struct buf path;
    buf_init(&path, alloc_heap());
    platform_path_join(&path, buf_str(dir), str_from(leaf));
    bool there = platform_file_exists(buf_str(&path)) || platform_is_dir(buf_str(&path));
    buf_drop(&path);
    return there;
}

static void the_folders_and_configs(void) {
    str c = buf_str(&config_folder), k = buf_str(&cache_folder);
    // the folders and app.toml are made before a subcommand runs, as run_command_line made them
    CHECK(RUN(STR("-c"), c, STR("-C"), k, STR("features")) == 0);
    CHECK(str_find(buf_str(&run_out), STR("Compile-time features:\n")) == 0 && run_err.len == 0);
    CHECK(exists_in(&config_folder, "app.toml"));
    CHECK(exists_in(&cache_folder, "audio") && exists_in(&cache_folder, "image"));
    CHECK(run_log.len == 0);

    CHECK(RUN(STR("-c"), c, STR("-C"), k, STR("-o"), STR("bogus"), STR("features")) == 1);
    CHECK(text_is(&run_err, "Error: Invalid override format: 'bogus'. Expected KEY=VALUE\n") && run_out.len == 0);
    // an unknown key is let be, as serde let it be; a path through a missing table is not
    CHECK(RUN(STR("-c"), c, STR("-C"), k, STR("-o"), STR("no_such_key=1"), STR("features")) == 0);
    CHECK(RUN(STR("-c"), c, STR("-C"), k, STR("-o"), STR("no_such.key=1"), STR("features")) == 1);
    CHECK(text_is(&run_err, "Error: Config key 'no_such' not found in path 'no_such.key'\n") &&
          run_out.len == 0);
    CHECK(RUN(STR("-c"), c, STR("-C"), k, STR("-o"), STR("client_port=8081"), STR("features")) == 0);

    // a broken app.toml is the run's error
    struct buf path;
    buf_init(&path, alloc_heap());
    platform_path_join(&path, c, STR("app.toml"));
    struct error err;
    CHECK(platform_file_write(buf_str(&path), STR("client_port = \"x\"\n"), &err) == status_ok);
    buf_drop(&path);
    CHECK(RUN(STR("-c"), c, STR("-C"), k, STR("features")) == 1);
    CHECK(str_find(buf_str(&run_err), STR("Error: ")) == 0);
}

int main(void) {
    buf_init(&run_out, alloc_heap());
    buf_init(&run_err, alloc_heap());
    buf_init(&run_log, alloc_heap());
    log_names_are_the_minutes();
    the_command_line_s_own_exits();
    folders_up();
    the_folders_and_configs();
    folders_down();
    buf_drop(&run_log);
    buf_drop(&run_err);
    buf_drop(&run_out);
    return check_end("run_test");
}

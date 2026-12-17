// spotify-player's run (run.h): lib.rs's run, run_command_line, init_app_logging and run_app.
#include "run.h"

#include <stdatomic.h>

#include <one_copy.h>

#include "app.h"
#include "cli.h"
#include "config.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/streams.h"
#include "platform/system.h"
#include "platform/text.h"
#include "spotify_player.h"
#include "utils.h"

static void run_write(struct spt_run_hooks hooks, bool to_stderr, str text) {
    if (hooks.write != nullptr && text.len > 0) hooks.write(hooks.ctx, to_stderr, text);
}

// "Error: <why>" on stderr, and the code it exits with.
static int run_failed(struct spt_run_hooks hooks, str why) {
    struct buf line;
    buf_init(&line, alloc_heap());
    buf_format(&line, "Error: %.*s\n", (int)why.len, why.ptr);
    run_write(hooks, true, buf_str(&line));
    buf_drop(&line);
    return 1;
}

static int64_t run_floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

void spt_run_log_name(int64_t local_secs, struct buf *out) {
    int64_t days = run_floor_div(local_secs, 86400);
    int64_t secs = local_secs - days * 86400;
    // the civil date of days since 1970-01-01 (Howard Hinnant's days_from_civil, inverted)
    int64_t z = days + 719468;
    int64_t era = run_floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t day = doy - (153 * mp + 2) / 5 + 1;
    int64_t month = mp < 10 ? mp + 3 : mp - 9;
    int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    // chrono's %y: the year's last two digits
    buf_format(out, "spotify-player-%02d-%02d-%02d-%02d-%02d.log", (int)(((year % 100) + 100) % 100), (int)month,
               (int)day, (int)(secs / 3600), (int)(secs % 3600 / 60));
}

// The folder one-copy's lock file goes in on macOS and Linux: the runtime folder when it is one,
// else the cache's (XDG_CACHE_HOME when it is absolute, else ~/.cache), as one-copy's Rust chose it.
static void run_lock_folder(struct buf *out) {
#ifdef _WIN32
    (void)out;
#else
    if (platform_env(platform_env_xdg_runtime, out) && out->len > 0 && platform_is_dir(buf_str(out))) return;
    buf_clear(out);
    if (platform_env(platform_env_xdg_cache, out) && platform_path_is_absolute(buf_str(out))) return;
    buf_clear(out);
    struct buf home;
    buf_init(&home, alloc_heap());
    (void)platform_env(platform_env_home, &home);
    platform_path_join(out, buf_str(&home), STR(".cache"));
    buf_drop(&home);
#endif
}

// One terminal UI at a time (FP-17): false when another copy holds it, said on stderr. A lock that
// can't be checked is said and the app starts anyway, as one_copy::claim_or_exit did.
static bool run_claim(struct spt_run_hooks hooks, struct one_copy_lock *lock) {
    struct buf scope, folder;
    buf_init(&scope, alloc_heap());
    buf_init(&folder, alloc_heap());
    (void)platform_env(platform_env_one_copy_scope, &scope);
    run_lock_folder(&folder);
    enum one_copy_why why = one_copy_os;
    struct error err;
    struct one_copy_place place = {.scope = buf_str(&scope), .folder = buf_str(&folder)};
    bool held = one_copy_claim(STR("spt"), place, lock, &why, &err) == status_ok;
    buf_drop(&folder);
    buf_drop(&scope);
    if (held) return true;
    if (why == one_copy_already_open) {
        run_write(hooks, true, STR("spt is already open\n"));
        return false;
    }
    struct buf line;
    buf_init(&line, alloc_heap());
    buf_format(&line, "spt: couldn't check for another open copy (%s); starting anyway\n", err.text);
    run_write(hooks, true, buf_str(&line));
    buf_drop(&line);
    return true;
}

// init_logging: a log file in the log folder, named for the minute it started.
STATUS static enum status run_logging(struct spt_run_hooks hooks, const struct spt_configs *configs,
                                      struct error *err) {
    str folder = configs->app.log_folder.some ? buf_str(&configs->app.log_folder.value)
                                              : buf_str(&configs->cache_folder);
    if (platform_dir_create_all(folder, err) != status_ok) return status_failed;
    int64_t secs = run_floor_div(platform_unix_ms(), 1000);
    struct buf name, path;
    buf_init(&name, alloc_heap());
    buf_init(&path, alloc_heap());
    spt_run_log_name(secs + platform_utc_offset(secs), &name);
    platform_path_join(&path, folder, buf_str(&name));
    if (hooks.log_to != nullptr) hooks.log_to(hooks.ctx, buf_str(&path));
    buf_drop(&path);
    buf_drop(&name);
    return status_ok;
}

// spt's one copy in the world's process (FP-17).
static atomic_bool run_world_open;

// The one copy claimed: one-copy's lock for a process of its own (w nullptr), else the process's.
static bool run_claim_here(struct spt_run_hooks hooks, struct lang_world *w, struct one_copy_lock *lock) {
    if (w == nullptr) return run_claim(hooks, lock);
    if (!atomic_exchange(&run_world_open, true)) return true;
    run_write(hooks, true, STR("spt is already open\n"));
    return false;
}

static void run_release(struct lang_world *w, struct one_copy_lock *lock) {
    if (w == nullptr) one_copy_drop(lock);
    else atomic_store(&run_world_open, false);
}

// Whether the world's run restores: asked (--restore), or its save says spt was open.
static bool run_restores(bool restore, struct lang_world *w, str path) {
    if (restore || w == nullptr) return restore;
    bool open = false;
    struct error err;
    if (spt_saved_open(path, &open, alloc_heap(), &err) != status_ok) {
        spt_log(spt_log_error, "Failed to read the save: %s", err.text);
        return false;
    }
    return open;
}

// run_app with the configs: the app started, attached and run until it stops. The configs'
// warnings go to the log once it is open (the Rust's came before its log, so they went nowhere).
// w is its World in the world (nullptr in a process of its own), places the world's run's.
static int run_app(struct spt_run_hooks hooks, const struct spt_configs *configs,
                   const struct platform_buf_list *warnings, bool restore, struct lang_world *w,
                   const struct spt_run_places *places) {
    struct one_copy_lock lock;
    if (!run_claim_here(hooks, w, &lock)) return 1;
    struct error err;
    // in the world spt_log's lines are the world's log's already
    if (w == nullptr && run_logging(hooks, configs, &err) != status_ok) {
        run_release(w, &lock);
        struct buf why;
        buf_init(&why, alloc_heap());
        buf_format(&why, "failed to initialize application's logging: %s", err.text);
        int code = run_failed(hooks, buf_str(&why));
        buf_drop(&why);
        return code;
    }
    struct buf text;
    buf_init(&text, alloc_heap());
    spt_app_config_write(&configs->app, &text);
    spt_log(spt_log_info, "Configurations: %.*s", (int)text.len, text.ptr);
    buf_drop(&text);
    for (size_t i = 0; i < warnings->len; i++) {
        spt_log(spt_log_warn, "%.*s", (int)warnings->items[i].len, warnings->items[i].ptr);
    }
    struct spt_app app;
    if (places != nullptr && places->relay.len > 0) {
        spt_app_init_at(&app, configs, places->relay, places->relay_key, alloc_heap());
    } else {
        spt_app_init(&app, configs, alloc_heap());
    }
    str path = places != nullptr ? places->save : STR("");
    if (spt_app_save(&app, path, run_restores(restore, w, path), &err) != status_ok) {
        spt_log(spt_log_error, "Failed to open the save: %s", err.text);
    }
    enum status s = spt_app_start(&app, &err);
    if (s == status_ok) s = spt_app_attach(&app, &err);
    // once the app is whole, since a command reads all of it
    struct spt_cli_server server = {0};
    struct error why;
    if (s == status_ok &&
        spt_cli_server_start(&server, configs, &app.client, &app, alloc_heap(), &why) != status_ok) {
        spt_log(spt_log_warn, "Commands won't reach this spt: %s", why.text);
    }
    if (s == status_ok) s = w == nullptr ? spt_app_run(&app, &err) : spt_app_run_in(&app, w, &err);
    spt_cli_server_stop(&server);
    spt_app_drop(&app);
    run_release(w, &lock);
    return s == status_ok ? 0 : run_failed(hooks, error_text(&err));
}

// The folders run_command_line makes: the config folder, and the cache's audio and image folders.
STATUS static enum status run_folders(const struct spt_cli_line *line, struct error *err) {
    if (platform_dir_create_all(buf_str(&line->config_folder), err) != status_ok) return status_failed;
    static const char *const leaves[] = {"audio", "image"};
    for (size_t i = 0; i < sizeof leaves / sizeof *leaves; i++) {
        struct buf path;
        buf_init(&path, alloc_heap());
        platform_path_join(&path, buf_str(&line->cache_folder), str_from(leaves[i]));
        enum status s = platform_dir_create_all(buf_str(&path), err);
        buf_drop(&path);
        if (s != status_ok) return status_failed;
    }
    return status_ok;
}

// Each --config-override KEY=VALUE, in order (apply_config_override).
STATUS static enum status run_overrides(const struct spt_cli_line *line, struct spt_configs *configs,
                                        struct error *err) {
    const struct decl_strs *o = &line->values.overrides;
    for (size_t i = 0; i < o->len; i++) {
        str text = o->items[i];
        size_t eq = 0;
        while (eq < text.len && text.ptr[eq] != '=') eq++;
        if (eq == text.len) {
            error_set(err, "Invalid override format: '%.*s'. Expected KEY=VALUE", (int)text.len, text.ptr);
            return status_failed;
        }
        str key = {text.ptr, eq};
        str value = {&text.ptr[eq + 1], text.len - eq - 1};
        if (spt_app_config_override(&configs->app, key, value, alloc_heap(), err) != status_ok) return status_failed;
    }
    return status_ok;
}

// spt_run, or spt_run_world with w and places.
static int run_main(size_t count, const str *args, struct spt_run_hooks hooks, struct lang_world *w,
                    const struct spt_run_places *places) {
    // entry's --restore, wherever it is, isn't clap's
    bool restore = false;
    str *kept = ALLOC(alloc_heap(), str, count > 0 ? count : 1);
    size_t kept_count = 0;
    for (size_t i = 0; i < count; i++) {
        if (str_eq(args[i], STR("--restore"))) restore = true;
        else kept[kept_count++] = args[i];
    }
    struct spt_cli_line line;
    struct error err;
    int code = 0;
    if (spt_cli_parse(kept_count, kept, &line, alloc_heap(), &err) != status_ok) {
        code = run_failed(hooks, error_text(&err));
        ALLOC_DROP(alloc_heap(), kept, count > 0 ? count : 1);
        return code;
    }
    struct spt_configs configs = {0};
    bool loaded = false;
    if (line.exit) {
        run_write(hooks, line.to_stderr, buf_str(&line.text));
        code = line.code;
    } else if (run_folders(&line, &err) != status_ok) {
        code = run_failed(hooks, error_text(&err));
    } else {
        struct platform_buf_list warnings;
        platform_buf_list_init(&warnings, alloc_heap());
        loaded = spt_configs_load(&configs, buf_str(&line.config_folder), buf_str(&line.cache_folder), &warnings,
                                  alloc_heap(), &err) == status_ok;
        // the log folder is the cache folder when app.toml names none
        if (loaded && !configs.app.log_folder.some) {
            configs.app.log_folder.some = true;
            buf_init(&configs.app.log_folder.value, alloc_heap());
            buf_put(&configs.app.log_folder.value, buf_str(&line.cache_folder));
        }
        if (!loaded || run_overrides(&line, &configs, &err) != status_ok) {
            code = run_failed(hooks, error_text(&err));
        } else if (line.command != spt_cli_none) {
            struct spt_cli_output out;
            spt_cli_output_init(&out, alloc_heap());
            if (spt_cli_handle_subcommand(&line, &configs, &out, alloc_heap(), &err) == status_ok) {
                run_write(hooks, false, buf_str(&out.out));
                run_write(hooks, true, buf_str(&out.err));
                code = out.code;
            } else {
                code = run_failed(hooks, error_text(&err));
            }
            spt_cli_output_drop(&out);
        } else {
            code = run_app(hooks, &configs, &warnings, restore, w, places);
        }
        platform_buf_list_drop(&warnings);
    }
    if (loaded) spt_configs_drop(&configs);
    spt_cli_line_drop(&line);
    ALLOC_DROP(alloc_heap(), kept, count > 0 ? count : 1);
    return code;
}

int spt_run(size_t count, const str *args, struct spt_run_hooks hooks) {
    return run_main(count, args, hooks, nullptr, nullptr);
}

// In the world what spt would print goes to the world's log, a line each.
static void run_world_write(void *ctx, bool to_stderr, str text) {
    (void)ctx;
    while (text.len > 0) {
        size_t end = 0;
        while (end < text.len && text.ptr[end] != '\n') end++;
        if (end > 0) spt_log(to_stderr ? spt_log_error : spt_log_info, "%.*s", (int)end, text.ptr);
        size_t next = end < text.len ? end + 1 : end;
        text = (str){&text.ptr[next], text.len - next};
    }
}

int spt_run_world(size_t count, const str *args, struct lang_world *w, const struct spt_run_places *places) {
    return run_main(count, args, (struct spt_run_hooks){.write = run_world_write}, w, places);
}

// Typed outside the world, what spt prints goes to the process's own stdout and stderr.
static void run_process_write(void *ctx, bool to_stderr, str text) {
    (void)ctx;
    struct error err;
    // stdout or stderr gone: there's nowhere left to say so
    (void)(to_stderr ? platform_stderr_write(text, &err) : platform_stdout_write(text, &err));
}

int spt_world_app(const str *args, size_t count, struct lang_world *w) {
    // in process exactly when w is the thread's World, as ix/tui's tui_init_native takes it
    if (w != nullptr && w == lang_world_current()) {
        // Started with streams of its own (typed in the shell, or in a pane), its words go there.
        if (platform_stdio_current() != nullptr)
            return run_main(count, args, (struct spt_run_hooks){.write = run_process_write}, w, nullptr);
        return spt_run_world(count, args, w, nullptr);
    }
    return spt_run(count, args, (struct spt_run_hooks){.write = run_process_write});
}

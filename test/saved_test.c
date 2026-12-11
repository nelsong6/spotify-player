// spt's save (saved.c, ORD-713): ix/save's kit on it (every field, save -> restore -> save the same
// bytes, every kept save restored), a restore that never fails (a theme that is gone), and the
// checkpoint: written as the state changes, read back by --restore, and saying to entry whether spt
// was open.
#include "check.h"
#include "platform.h"
#include "save/kit.h"
#include "problem.h"
#include "saved.h"

#include "save/save.h"

static struct allocator *heap;
static struct spt_configs configs;
static struct spt_state state;

static void state_up(void) {
    configs = (struct spt_configs){0};
    spt_app_config_default(&configs.app, heap);
    spt_keymap_config_default(&configs.keymap, heap);
    spt_theme_config_default(&configs.theme, heap);
    // a second theme beside the default (app.toml names "dracula", which isn't here, so the default is
    // the configured one)
    struct spt_theme *t = DECL_PUSH(configs.theme.themes, heap);
    buf_init(&t->name, heap);
    buf_put(&t->name, STR("solarized"));
    buf_init(&configs.config_folder, heap);
    buf_init(&configs.cache_folder, heap);
    struct buf temp;
    buf_init(&temp, heap);
    platform_temp_dir(&temp);
    platform_path_join(&configs.cache_folder, buf_str(&temp), STR("spt-saved-test-not-there"));
    buf_drop(&temp);
    spt_state_init(&state, &configs, heap);
}

static void state_down(void) {
    spt_state_drop(&state);
    spt_app_config_drop(&configs.app);
    spt_keymap_config_drop(&configs.keymap);
    spt_theme_config_drop(&configs.theme);
    buf_drop(&configs.config_folder);
    buf_drop(&configs.cache_folder);
}

// Together they set every field away from its default.
static struct spt_save sample_one(void) {
    return (struct spt_save){.open = true, .theme = STR("solarized")};
}

static struct spt_save sample_two(void) {
    static struct spt_save_handle cli = {.token = 7, .kind = platform_handle_socket};
    return (struct spt_save){.mouse_to_terminal = true, .cli_socket = &cli};
}

static void the_kit(void) {
    struct spt_save one = sample_one(), two = sample_two();
    const void *samples[] = {&one, &two};
    struct save_kit kit = {&spt_save_desc, spt_save_declaration, samples, 2, nullptr, nullptr};
    struct error err;
    if (save_kit_check(&kit, &err) != status_ok) {
        (void)fprintf(stderr, "the kit: %s\n", err.text);
        CHECK(false);
    }
}

static str theme_name(void) {
    return buf_str(&state.ui.theme->name);
}

static void a_restore(void) {
    // everything it holds
    struct spt_save s = sample_one();
    s.mouse_to_terminal = true;
    spt_save_restore(&s, &state);
    CHECK(str_eq(theme_name(), STR("solarized")));
    CHECK(!state.ui.mouse_capture);

    // a theme that is gone leaves the one shown; an empty one keeps it too
    s = (struct spt_save){.theme = STR("gone")};
    spt_save_restore(&s, &state);
    CHECK(str_eq(theme_name(), STR("solarized")));
    CHECK(state.ui.mouse_capture);
    state.ui.theme = &configs.theme.themes.items[0];

    // the state as a save: app.toml's theme is none, another is named
    spt_save_fill(&s, &state);
    CHECK(s.open && s.theme.len == 0 && !s.mouse_to_terminal);
    state.ui.theme = &configs.theme.themes.items[1];
    state.ui.mouse_capture = false;
    state.ui.is_running = false;
    spt_save_fill(&s, &state);
    CHECK(!s.open && str_eq(s.theme, STR("solarized")) && s.mouse_to_terminal);
    state.ui.theme = &configs.theme.themes.items[0];
    state.ui.mouse_capture = true;
    state.ui.is_running = true;
}

// The test's own save file in the temporary folder.
static struct buf save_path(void) {
    struct buf path;
    buf_init(&path, heap);
    platform_temp_dir(&path);
    buf_format(&path, "%cspt-saved-%u.save", platform_path_separator(), (unsigned)platform_process_id());
    struct error err;
    if (platform_file_exists(buf_str(&path))) (void)platform_file_remove(buf_str(&path), &err);
    return path;
}

static void the_checkpoint(void) {
    struct buf path = save_path();
    struct error err;

    // none yet: spt wasn't open, and --restore opens as configured, writing spt open
    bool open = true;
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && !open);
    struct spt_saving saving;
    CHECK(spt_saving_open(&saving, buf_str(&path), true, &state, heap, &err) == status_ok);
    CHECK(saving.open && str_eq(theme_name(), STR("default")) && state.ui.mouse_capture);
    spt_saving_close(&saving);
    spt_saving_close(&saving); // closing a closed one does nothing
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && open);

    // another theme and the mouse left to the terminal, then a release or a crash: entry starts it
    // again, and --restore brings both back
    CHECK(spt_saving_open(&saving, buf_str(&path), false, &state, heap, &err) == status_ok);
    state.ui.theme = &configs.theme.themes.items[1];
    state.ui.mouse_capture = false;
    spt_saving_write(&saving, &state);
    spt_saving_close(&saving);
    state.ui.theme = &configs.theme.themes.items[0];
    state.ui.mouse_capture = true;
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && open);
    CHECK(spt_saving_open(&saving, buf_str(&path), true, &state, heap, &err) == status_ok);
    CHECK(str_eq(theme_name(), STR("solarized")) && !state.ui.mouse_capture);

    // quit with `q`: not started again
    state.ui.is_running = false;
    spt_saving_write(&saving, &state);
    spt_saving_close(&saving);
    CHECK(spt_saved_open(buf_str(&path), &open, heap, &err) == status_ok && !open);

    // without --restore, the configured theme and mouse stand
    state.ui.theme = &configs.theme.themes.items[0];
    state.ui.mouse_capture = true;
    state.ui.is_running = true;
    CHECK(spt_saving_open(&saving, buf_str(&path), false, &state, heap, &err) == status_ok);
    CHECK(str_eq(theme_name(), STR("default")) && state.ui.mouse_capture);
    spt_saving_close(&saving);

    (void)platform_file_remove(buf_str(&path), &err);
    buf_drop(&path);
}

int main(void) {
    heap = alloc_heap();
    state_up();
    the_kit();
    a_restore();
    the_checkpoint();
    state_down();
    spt_problems_finish();
    return check_end("saved_test");
}

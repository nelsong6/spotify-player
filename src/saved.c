// spotify-player's save (saved.h).
#include "saved.h"

#include "utils.h"

#include "save/save.h"
#include "save/save.inc"

void spt_save_restore(const struct spt_save *s, struct spt_state *state) {
    if (s->theme.len > 0) {
        const struct spt_theme *theme = spt_theme_find(&state->configs->theme, s->theme);
        if (theme != nullptr) state->ui.theme = theme;
    }
    state->ui.mouse_capture = !s->mouse_to_terminal;
}

// The theme app.toml names, as the state starts with (spt_state_init).
static const struct spt_theme *saved_configured_theme(const struct spt_configs *configs) {
    const struct spt_theme *theme = spt_theme_find(&configs->theme, buf_str(&configs->app.theme));
    if (theme == nullptr && configs->theme.themes.len > 0) theme = &configs->theme.themes.items[0];
    return theme;
}

void spt_save_fill(struct spt_save *s, const struct spt_state *state) {
    const struct spt_theme *theme = state->ui.theme;
    *s = (struct spt_save){.open = state->ui.is_running,
                           .mouse_to_terminal = !state->ui.mouse_capture,
                           .theme = theme != nullptr && theme != saved_configured_theme(state->configs)
                                        ? buf_str(&theme->name)
                                        : (str){0}};
}

STATUS static enum status saved_file_open(str path, struct save_file *f, struct error *err) {
    bool held = false;
    return path.len == 0 ? save_open(STR(SPT_SAVE_APP), spt_save_declaration, f, &held, err)
                         : save_open_at(path, spt_save_declaration, f, &held, err);
}

STATUS enum status spt_saving_open(struct spt_saving *s, str path, bool restore, struct spt_state *state,
                                   struct allocator *a, struct error *err) {
    *s = (struct spt_saving){.a = a, .cli_taken = {platform_handle_none, -1}};
    if (saved_file_open(path, &s->file, err) != status_ok) return status_failed;
    s->open = true;
    if (restore) {
        struct spt_save saved = {0};
        enum save_got got = save_got_none;
        struct error why;
        if (save_read(&s->file, a, &spt_save_desc, &saved, &got, &why) != status_ok) {
            // saves, none whole: spt opens as configured, and says why
            spt_log(spt_log_error, "The save can't be restored: %s", why.text);
        } else if (got != save_got_none) {
            spt_state_lock(state);
            spt_save_restore(&saved, state);
            spt_state_unlock(state);
            // the CLI's socket, when a move handed it across (after a crash nothing came)
            struct platform_handle h;
            if (saved.cli_socket != nullptr &&
                save_handle_take(&s->file, saved.cli_socket->token, platform_handle_socket, &h)) {
                s->cli_taken = h;
            }
        }
        lang_clear(a, &spt_save_desc, &saved);
    }
    spt_saving_write(s, state);
    return status_ok;
}

void spt_saving_write(struct spt_saving *s, struct spt_state *state) {
    if (!s->open) return;
    spt_state_lock(state);
    struct spt_save save;
    spt_save_fill(&save, state);
    const struct spt_theme *theme = state->ui.theme;
    spt_state_unlock(state);
    struct spt_save_handle cli = {.token = s->cli_token, .kind = platform_handle_socket};
    if (s->cli_token != 0) save.cli_socket = &cli;
    // the theme's name lives in the configs, which outlive the state, so it holds past the lock
    if (s->written && s->was_open == save.open && s->was_mouse_to_terminal == save.mouse_to_terminal &&
        s->was_theme == theme && s->was_cli_token == s->cli_token) {
        return;
    }
    struct error err;
    if (save_write(&s->file, &spt_save_desc, &save, &err) != status_ok) {
        if (!s->failed) spt_log(spt_log_error, "The save can't be written: %s", err.text);
        s->failed = true;
        return;
    }
    s->written = true;
    s->was_open = save.open;
    s->was_mouse_to_terminal = save.mouse_to_terminal;
    s->was_theme = theme;
    s->was_cli_token = s->cli_token;
}

void spt_saving_close(struct spt_saving *s) {
    if (!s->open) return;
    struct error err;
    // a move that went through ends the old world with its saves lent to the new build, their
    // pages written already
    if (!save_lent() && save_flush(&s->file, &err) != status_ok) {
        spt_log(spt_log_error, "The save wasn't flushed: %s", err.text);
    }
    save_close(&s->file);
    // taken across, and no socket held it
    platform_handle_close(s->cli_taken);
    *s = (struct spt_saving){.a = s->a, .cli_taken = {platform_handle_none, -1}};
}

bool spt_saving_take_cli(struct spt_saving *s, struct platform_handle *out) {
    if (s->cli_taken.kind != platform_handle_socket) return false;
    *out = s->cli_taken;
    s->cli_taken = (struct platform_handle){platform_handle_none, -1};
    return true;
}

void spt_saving_keep_cli(struct spt_saving *s, struct platform_handle h, struct spt_state *state) {
    if (!s->open) return;
    struct error err;
    if (save_handle_keep(&s->file, h, &s->cli_token, &err) != status_ok) {
        // the socket is bound again after a move, as before
        spt_log(spt_log_error, "The CLI's socket can't be kept for a move: %s", err.text);
        s->cli_token = 0;
        return;
    }
    spt_saving_write(s, state);
}

bool spt_saving_let_go_cli(struct spt_saving *s) {
    if (!s->open || s->cli_token == 0) return false;
    bool handed = save_handle_handed(&s->file, s->cli_token);
    save_handle_forget(&s->file, s->cli_token);
    s->cli_token = 0;
    return handed;
}

STATUS enum status spt_saved_open(str path, bool *open, struct allocator *a, struct error *err) {
    *open = false;
    struct save_file f;
    if (saved_file_open(path, &f, err) != status_ok) return status_failed;
    struct spt_save saved = {0};
    enum save_got got = save_got_none;
    enum status s = save_read(&f, a, &spt_save_desc, &saved, &got, err);
    if (s == status_ok) *open = got != save_got_none && saved.open;
    lang_clear(a, &spt_save_desc, &saved);
    save_close(&f);
    return s;
}

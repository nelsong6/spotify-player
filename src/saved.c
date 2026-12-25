// spotify-player's save (saved.h).
#include "saved.h"

#include "platform/core.h"
#include "problem.h"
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

// The settings' theme, as the state starts with (spt_state_init).
static const struct spt_theme *saved_configured_theme(const struct spt_configs *configs) {
    const struct spt_theme *theme = spt_theme_find(&configs->theme, configs->app.theme);
    if (theme == nullptr && configs->theme.themes.len > 0) theme = &configs->theme.themes.items[0];
    return theme;
}

void spt_save_fill(struct spt_save *s, const struct spt_state *state) {
    const struct spt_theme *theme = state->ui.theme;
    const struct spt_settings *settings = &state->configs->app;
    *s = (struct spt_save){.open = state->ui.is_running,
                           .mouse_to_terminal = !state->ui.mouse_capture,
                           .theme = theme != nullptr && theme != saved_configured_theme(state->configs)
                                        ? buf_str(&theme->name)
                                        : (str){0},
                           // the settings changed are kept as they were read (only those, has_<name>
                           // set, are written); the save only reads them
                           .settings = lang_equal(&spt_settings_desc, settings, &spt_settings_defaults)
                                           ? nullptr
                                           : (struct spt_settings *)settings};
}

STATUS static enum status saved_file_open(str path, struct save_file *f, struct error *err) {
    bool held = false;
    return path.len == 0 ? save_open(STR(SPT_SAVE_APP), spt_save_declaration, f, &held, err)
                         : save_open_at(path, spt_save_declaration, f, &held, err);
}

void spt_saved_read(str path, struct spt_save *out, struct allocator *a) {
    *out = (struct spt_save){0};
    struct save_file f;
    bool held;
    struct error err;
    // a second run (a subcommand, or the world's run before it opens its own) reads the save the open spt holds
    enum status opened = path.len == 0 ? save_open_shared(STR(SPT_SAVE_APP), spt_save_declaration, &f, &held, &err)
                                       : save_open_shared_at(path, spt_save_declaration, &f, &held, &err);
    if (opened != status_ok) {
        spt_log(spt_log_warn, "The save can't be opened, so the settings are the defaults: %s", err.text);
        return;
    }
    enum save_got got = save_got_none;
    if (save_read(&f, a, &spt_save_desc, out, &got, &err) != status_ok) {
        spt_log(spt_log_warn, "The save can't be read, so the settings are the defaults: %s", err.text);
        lang_clear(a, &spt_save_desc, out);
    }
    save_close(&f);
}

// How long the next window says what the last one left undone.
#define SAVED_UNDONE_SHOWN_MS ((uint64_t)60 * 1000)
// A press older than this isn't told again, but named: he has pressed again, or changed his mind.
#define SAVED_AGAIN_MS ((int64_t)10 * 1000)

// What of the last window's words is told again; the rest is named with what else is undone.
static void saved_again(struct spt_saving *s, str left, struct buf *undone) {
    const int64_t now = platform_unix_ms();
    int64_t at = 0;
    str words;
    while (spt_changes_next(&left, &at, &words)) {
        if (at <= now && now - at <= SAVED_AGAIN_MS) {
            buf_put(&s->again, words);
            buf_put_byte(&s->again, '\n');
        } else {
            if (undone->len > 0) buf_put(undone, STR(", "));
            buf_put(undone, spt_changes_named(words));
        }
    }
}

STATUS enum status spt_saving_open(struct spt_saving *s, str path, bool restore, struct spt_state *state,
                                   struct allocator *a, struct error *err) {
    *s = (struct spt_saving){.a = a};
    buf_init(&s->was_undone, a);
    buf_init(&s->was_again, a);
    buf_init(&s->again, a);
    if (saved_file_open(path, &s->file, err) != status_ok) return status_failed;
    s->open = true;
    struct spt_save saved = {0};
    enum save_got got = save_got_none;
    struct error why;
    if (save_read(&s->file, a, &spt_save_desc, &saved, &got, &why) != status_ok) {
        // saves, none whole: spt opens as configured, and says why
        spt_log(spt_log_error, "The save can't be restored: %s", why.text);
    } else if (got != save_got_none) {
        if (restore) {
            spt_state_lock(state);
            spt_save_restore(&saved, state);
            spt_state_unlock(state);
        }
        struct buf undone;
        buf_init(&undone, a);
        buf_put(&undone, saved.undone);
        saved_again(s, saved.again, &undone);
        if (undone.len > 0) {
            struct buf text;
            buf_init(&text, a);
            buf_format(&text, "As spt closed last time, this may not have gone through: %.*s", (int)undone.len,
                       undone.ptr);
            spt_problem_show_for(spt_problem_command, buf_str(&text), SAVED_UNDONE_SHOWN_MS);
            buf_drop(&text);
        }
        buf_drop(&undone);
    }
    lang_clear(a, &spt_save_desc, &saved);
    spt_saving_write(s, state);
    return status_ok;
}

void spt_saving_write(struct spt_saving *s, struct spt_state *state) {
    if (!s->open || save_lent()) return;
    struct buf undone, again;
    buf_init(&undone, s->a);
    buf_init(&again, s->a);
    spt_changes_text(&state->changes, &undone, &again);
    spt_state_lock(state);
    struct spt_save save;
    spt_save_fill(&save, state);
    save.undone = buf_str(&undone);
    save.again = buf_str(&again);
    const struct spt_theme *theme = state->ui.theme;
    spt_state_unlock(state);
    // the theme's name lives in the configs, which outlive the state, so it holds past the lock
    if (s->written && s->was_open == save.open && s->was_mouse_to_terminal == save.mouse_to_terminal &&
        s->was_theme == theme && str_eq(buf_str(&s->was_undone), save.undone) &&
        str_eq(buf_str(&s->was_again), save.again)) {
        buf_drop(&undone);
        buf_drop(&again);
        return;
    }
    struct error err;
    if (save_write(&s->file, &spt_save_desc, &save, &err) != status_ok) {
        if (!s->failed) spt_log(spt_log_error, "The save can't be written: %s", err.text);
        s->failed = true;
        buf_drop(&undone);
        buf_drop(&again);
        return;
    }
    s->written = true;
    s->was_open = save.open;
    s->was_mouse_to_terminal = save.mouse_to_terminal;
    s->was_theme = theme;
    buf_clear(&s->was_undone);
    buf_put(&s->was_undone, save.undone);
    buf_clear(&s->was_again);
    buf_put(&s->was_again, save.again);
    buf_drop(&undone);
    buf_drop(&again);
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
    buf_drop(&s->was_undone);
    buf_drop(&s->was_again);
    buf_drop(&s->again);
    *s = (struct spt_saving){.a = s->a};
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

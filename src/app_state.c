// The app's shared state (state/mod.rs).
#include "app_state.h"

#include "drawn.h"
#include "spotify_player.h"

void spt_state_init(struct spt_state *s, const struct spt_configs *configs, struct allocator *a) {
    *s = (struct spt_state){.a = a, .configs = configs};
    platform_mutex_init(&s->lock);
    spt_ui_state_init(&s->ui, a);
    // the theme the settings name, else the default (always the first)
    s->ui.theme = spt_theme_find(&configs->theme, configs->app.theme);
    if (s->ui.theme == nullptr && configs->theme.themes.len > 0) s->ui.theme = &configs->theme.themes.items[0];
    spt_player_state_init(&s->player, a);
    spt_app_data_init(&s->data, buf_str(&configs->cache_folder), a);
    struct buf path;
    buf_init(&path, a);
    str session_file = configs->app.session_file;
    if (!SPT_OWN_SESSION) spt_session_path(&path, session_file, buf_str(&configs->cache_folder));
    spt_session_state_init(&s->session, buf_str(&path), a);
    buf_drop(&path);
    spt_request_tracker_init(&s->requests, a);
    spt_loads_init(&s->loads, a);
    spt_changes_init(&s->changes, a);
}

void spt_state_drop(struct spt_state *s) {
    spt_loads_drop(&s->loads);
    spt_changes_drop(&s->changes);
    spt_request_tracker_drop(&s->requests);
    spt_session_state_drop(&s->session);
    spt_app_data_drop(&s->data);
    spt_player_state_drop(&s->player);
    spt_ui_state_drop(&s->ui);
    platform_mutex_finish(&s->lock);
    *s = (struct spt_state){0};
}

void spt_state_lock(struct spt_state *s) {
    platform_mutex_lock(&s->lock);
}

void spt_state_unlock(struct spt_state *s) {
    platform_mutex_unlock(&s->lock);
    spt_drawn_changed();
}

void spt_state_unlock_read(struct spt_state *s) {
    platform_mutex_unlock(&s->lock);
}

void spt_state_playback_set(struct spt_state *s) {
    // a PC is never the session
    if (s->hooks.playback_set != nullptr) s->hooks.playback_set(s->hooks.ctx, spt_player_is_playing(&s->player));
}

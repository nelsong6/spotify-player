// The pages' keys (event/page.rs): a page's own commands, and the commands and actions of its
// focused window. The search page reads its keys itself while its input is focused.
#include <string.h>

#include "events_internal.h"
#include "utils.h"

// --- The library page ----------------------------------------------------------------------------------

// The playlists and folders shown in the folder, filtered by the search popup's query.
static void evpage_folder_items(struct spt_event *c, size_t folder_id, struct spt_items *out) {
    const struct spt_user_data *data = &c->s->data.user_data;
    const void **refs = data->playlists.len > 0 ? ALLOC(&c->scratch.base, const void *, data->playlists.len) : nullptr;
    size_t n = 0;
    for (size_t i = 0; i < data->playlists.len; i++) {
        if (spt_playlist_item_in_folder(&data->playlists.items[i], folder_id)) refs[n++] = &data->playlists.items[i];
    }
    spt_items_filtered_refs(c, spt_ev_item_folder_item, refs, n, out);
}

// The library window focused, filtered.
static void evpage_library_items(struct spt_event *c, const struct spt_library_page *library, struct spt_items *out) {
    const struct spt_user_data *data = &c->s->data.user_data;
    switch (library->focus) {
    case spt_library_focus_playlists: evpage_folder_items(c, library->playlist_folder_id, out); return;
    case spt_library_focus_saved_albums:
        spt_items_filtered(c, spt_ev_item_album, data->saved_albums.items, sizeof *data->saved_albums.items,
                           data->saved_albums.len, out);
        return;
    case spt_library_focus_followed_artists:
        spt_items_filtered(c, spt_ev_item_artist, data->followed_artists.items, sizeof *data->followed_artists.items,
                           data->followed_artists.len, out);
        return;
    }
}

// Two lower-cased texts, reused by each comparison.
struct evpage_sort_keys {
    struct buf x, y;
};

static int evpage_compare_lowercase(struct evpage_sort_keys *keys) {
    str x = buf_str(&keys->x), y = buf_str(&keys->y);
    int byte = memcmp(x.ptr, y.ptr, x.len < y.len ? x.len : y.len);
    if (byte != 0) return byte;
    return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
}

static int evpage_lowercase_pair(struct evpage_sort_keys *keys, str x, str y) {
    buf_clear(&keys->x);
    buf_clear(&keys->y);
    spt_lowercase(&keys->x, x);
    spt_lowercase(&keys->y, y);
    return evpage_compare_lowercase(keys);
}

// Folders first, then by the Display in lower case.
static int evpage_compare_alphabetically(const void *x, const void *y, void *ctx) {
    const struct spt_playlist_folder_item *a = x, *b = y;
    if (a->folder.some != b->folder.some) return a->folder.some ? -1 : 1;
    struct evpage_sort_keys *keys = ctx;
    struct buf ta, tb;
    buf_init(&ta, keys->x.a);
    buf_init(&tb, keys->x.a);
    spt_playlist_folder_item_display(&ta, a);
    spt_playlist_folder_item_display(&tb, b);
    int result = evpage_lowercase_pair(keys, buf_str(&ta), buf_str(&tb));
    buf_drop(&ta);
    buf_drop(&tb);
    return result;
}

static int evpage_compare_album_names(const void *x, const void *y, void *ctx) {
    return evpage_lowercase_pair(ctx, buf_str(&((const struct spt_album *)x)->name),
                               buf_str(&((const struct spt_album *)y)->name));
}

static int evpage_compare_artist_names(const void *x, const void *y, void *ctx) {
    return evpage_lowercase_pair(ctx, buf_str(&((const struct spt_artist *)x)->name),
                               buf_str(&((const struct spt_artist *)y)->name));
}

static int evpage_compare_usize(size_t x, size_t y) {
    return x < y ? -1 : x > y ? 1 : 0;
}

// Folders first (in their place), then the playlists by their folder and snapshot id.
static int evpage_compare_recent(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const struct spt_playlist_folder_item *a = x, *b = y;
    if (a->folder.some || b->folder.some) {
        if (a->folder.some && b->folder.some) return 0;
        return a->folder.some ? -1 : 1;
    }
    const struct spt_playlist *p = &a->playlist.value, *q = &b->playlist.value;
    if (p->current_folder_id != q->current_folder_id) {
        return evpage_compare_usize(p->current_folder_id, q->current_folder_id);
    }
    str s = buf_str(&p->snapshot_id), t = buf_str(&q->snapshot_id);
    int byte = memcmp(s.ptr, t.ptr, s.len < t.len ? s.len : t.len);
    if (byte != 0) return byte;
    return evpage_compare_usize(s.len, t.len);
}

// The newest added first.
static int evpage_compare_added(const void *x, const void *y, void *ctx) {
    (void)ctx;
    uint64_t a = ((const struct spt_album *)x)->added_at, b = ((const struct spt_album *)y)->added_at;
    return a > b ? -1 : a < b ? 1 : 0;
}

static void evpage_sort_library(struct spt_event *c, bool alphabetically) {
    struct spt_user_data *data = &c->s->data.user_data;
    struct allocator *a = &c->scratch.base;
    struct evpage_sort_keys keys;
    buf_init(&keys.x, a);
    buf_init(&keys.y, a);
    if (alphabetically) {
        spt_stable_sort(data->playlists.items, data->playlists.len, sizeof *data->playlists.items,
                        evpage_compare_alphabetically, &keys, a);
        spt_stable_sort(data->saved_albums.items, data->saved_albums.len, sizeof *data->saved_albums.items,
                        evpage_compare_album_names, &keys, a);
        spt_stable_sort(data->followed_artists.items, data->followed_artists.len,
                        sizeof *data->followed_artists.items, evpage_compare_artist_names, &keys, a);
        return;
    }
    spt_stable_sort(data->playlists.items, data->playlists.len, sizeof *data->playlists.items, evpage_compare_recent,
                    nullptr, a);
    spt_stable_sort(data->saved_albums.items, data->saved_albums.len, sizeof *data->saved_albums.items,
                    evpage_compare_added, nullptr, a);
}

static bool evpage_library_command(struct spt_event *c, struct spt_command command) {
    if (command.kind == spt_command_search) {
        spt_ui_new_search_popup(c->ui);
        return true;
    }
    if (command.kind == spt_command_sort_library_alphabetically) evpage_sort_library(c, true);
    if (command.kind == spt_command_sort_library_by_recent) evpage_sort_library(c, false);

    struct spt_library_page *library = &spt_ui_current_page(c->ui)->library.value.state;
    struct spt_items items;
    evpage_library_items(c, library, &items);
    switch (library->focus) {
    case spt_library_focus_playlists: return spt_event_playlist_list(c, command, &items);
    case spt_library_focus_saved_albums: return spt_event_album_list(c, command, &items);
    case spt_library_focus_followed_artists: return spt_event_artist_list(c, command, &items);
    }
    return false;
}

// --- The search page ---------------------------------------------------------------------------------------

// The search's results of the kind, unfiltered (none before they arrive). A search's playlists are
// wrapped as folder items, as the playlist list takes them.
static void evpage_search_items(struct spt_event *c, const struct spt_search_results *r, enum spt_search_focus focus,
                              struct spt_items *out) {
    *out = (struct spt_items){0};
    if (r == nullptr) return;
    switch (focus) {
    case spt_search_focus_input: return;
    case spt_search_focus_tracks:
        spt_items_all(c, spt_ev_item_track, r->tracks.items, sizeof *r->tracks.items, r->tracks.len, out);
        return;
    case spt_search_focus_albums:
        spt_items_all(c, spt_ev_item_album, r->albums.items, sizeof *r->albums.items, r->albums.len, out);
        return;
    case spt_search_focus_artists:
        spt_items_all(c, spt_ev_item_artist, r->artists.items, sizeof *r->artists.items, r->artists.len, out);
        return;
    case spt_search_focus_playlists: {
        size_t n = r->playlists.len;
        struct spt_playlist_folder_item *wrapped =
            n > 0 ? ALLOC(&c->scratch.base, struct spt_playlist_folder_item, n) : nullptr;
        // shallow: the wrappers only borrow the results' playlists
        for (size_t i = 0; i < n; i++) {
            wrapped[i] = (struct spt_playlist_folder_item){.playlist = {true, r->playlists.items[i]}};
        }
        spt_items_all(c, spt_ev_item_folder_item, wrapped, sizeof *wrapped, n, out);
        return;
    }
    case spt_search_focus_shows:
        spt_items_all(c, spt_ev_item_show, r->shows.items, sizeof *r->shows.items, r->shows.len, out);
        return;
    case spt_search_focus_episodes:
        spt_items_all(c, spt_ev_item_episode, r->episodes.items, sizeof *r->episodes.items, r->episodes.len, out);
        return;
    }
}

// The search input's keys: enter searches, backspace on an empty input goes back a page.
static bool evpage_search_input(struct spt_event *c, struct spt_search_variant *search, struct spt_key key) {
    struct spt_line_input *line = &search->line_input;
    bool plain = key.mod == spt_key_plain;
    if (plain && key.code.key == tui_key_enter) {
        if (line->line.len == 0) return true;
        struct buf query;
        buf_init(&query, c->a);
        spt_line_input_text(line, &query);
        buf_clear(&search->current_query);
        if (search->current_query.a == nullptr) buf_init(&search->current_query, c->a);
        buf_put(&search->current_query, buf_str(&query));
        if (spt_search_begin(&c->s->data.caches, buf_str(&query), c->now_ms)) {
            struct spt_client_request r = {.kind = spt_request_search, .text = query};
            spt_event_send(c, &r);
        } else {
            buf_drop(&query);
        }
        return true;
    }
    if (plain && key.code.key == tui_key_backspace) {
        if (line->line.len > 0) {
            (void)spt_event_line_input(line, key, c->a);
            return true;
        }
        struct spt_ui_state *ui = c->ui;
        if (ui->screen.history.len > 1) {
            decl_drop(&spt_page_decl, &ui->screen.history.items[ui->screen.history.len - 1]);
            ui->screen.history.len--;
            spt_ui_close_popup(ui);
        }
        return true;
    }
    return spt_event_line_input(line, key, c->a) != spt_input_none;
}

STATUS static enum status evpage_search_keys(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                             struct error *err) {
    *handled = false;
    struct spt_search_variant *search = &spt_ui_current_page(c->ui)->search.value;
    enum spt_search_focus focus = search->state.focus;
    if (focus == spt_search_focus_input && seq->len == 1) {
        *handled = evpage_search_input(c, search, seq->keys[0]);
        return status_ok;
    }

    const struct spt_keymap_config *keymap = &c->s->configs->keymap;
    struct spt_command command;
    enum spt_action action;
    enum spt_action_target target;
    bool is_command = spt_keymap_find_command(keymap, seq, &command);
    if (!is_command && !spt_keymap_find_action(keymap, seq, &action, &target)) return status_ok;
    if (focus == spt_search_focus_input) {
        error_set(err, "user's search input should be handled before");
        return status_failed;
    }

    struct spt_items items;
    evpage_search_items(c, spt_search_results(&c->s->data.caches, buf_str(&search->current_query), c->now_ms), focus,
                      &items);
    if (!is_command) {
        if (target != spt_action_target_selected_item) return status_ok;
        return spt_event_action_on_selected(c, action, &items, handled, err);
    }
    switch (focus) {
    case spt_search_focus_input: break;
    case spt_search_focus_tracks: *handled = spt_event_track_list(c, command, &items); break;
    case spt_search_focus_artists: *handled = spt_event_artist_list(c, command, &items); break;
    case spt_search_focus_albums: *handled = spt_event_album_list(c, command, &items); break;
    case spt_search_focus_playlists: *handled = spt_event_playlist_list(c, command, &items); break;
    case spt_search_focus_shows: *handled = spt_event_show_list(c, command, &items); break;
    case spt_search_focus_episodes: *handled = spt_event_episode_list(c, command, &items); break;
    }
    return status_ok;
}

// --- The context page ---------------------------------------------------------------------------------

STATUS static enum status evpage_context_command(struct spt_event *c, struct spt_command command, bool *handled,
                                                 struct error *err) {
    *handled = false;
    if (command.kind == spt_command_search) {
        spt_ui_new_search_popup(c->ui);
        *handled = true;
        return status_ok;
    }
    if (command.kind != spt_command_show_actions_on_current_context) {
        return spt_event_focused_context_command(c, command, handled, err);
    }
    struct spt_context_variant *page = &spt_ui_current_page(c->ui)->context.value;
    if (!page->id.some) return status_ok;
    struct buf uri;
    buf_init(&uri, &c->scratch.base);
    spt_context_id_uri(&uri, &page->id.value);
    const struct spt_context *ctx = spt_cache_get(&c->s->data.caches.context, buf_str(&uri), c->now_ms);
    if (ctx == nullptr) return status_ok;
    *handled = true;
    switch (ctx->kind) {
    case spt_context_playlist: spt_event_show_actions(c, spt_ev_item_playlist, &ctx->playlist, false); break;
    case spt_context_album: spt_event_show_actions(c, spt_ev_item_album, &ctx->album, false); break;
    case spt_context_artist: spt_event_show_actions(c, spt_ev_item_artist, &ctx->artist, false); break;
    case spt_context_show: spt_event_show_actions(c, spt_ev_item_show, &ctx->show, false); break;
    case spt_context_tracks: *handled = false; break;
    }
    return status_ok;
}

// --- The browse page ---------------------------------------------------------------------------------------

// The category's playlists, or nullptr before they arrive.
static const struct spt_playlist_list *evpage_category_playlists(struct spt_event *c,
                                                                  const struct spt_category *category) {
    const struct spt_browse_data *browse = &c->s->data.browse;
    for (size_t i = 0; i < browse->category_playlists.len; i++) {
        if (str_eq(buf_str(&browse->category_playlists.items[i].key), buf_str(&category->id))) {
            return &browse->category_playlists.items[i].value;
        }
    }
    return nullptr;
}

STATUS static enum status evpage_browse_action(struct spt_event *c, enum spt_action action, bool *handled,
                                               struct error *err) {
    *handled = false;
    struct spt_browse_page *browse = &spt_ui_current_page(c->ui)->browse.value.state;
    if (!browse->category_playlist_list.some) return status_ok;
    const struct spt_playlist_list *playlists =
        evpage_category_playlists(c, &browse->category_playlist_list.value.category);
    if (playlists == nullptr) return status_ok;
    struct spt_items items;
    spt_items_filtered(c, spt_ev_item_playlist, playlists->items.items, sizeof *playlists->items.items,
                       playlists->items.len, &items);
    size_t selected = spt_event_selected(c);
    if (selected >= items.len) return status_ok;
    // handled whether or not the playlist has the action, as in the Rust
    bool acted = false;
    enum status result = spt_event_action(c, action, spt_ev_item_playlist, items.items[selected], &acted, err);
    if (result != status_ok) return result;
    *handled = true;
    return status_ok;
}

static bool evpage_browse_command(struct spt_event *c, struct spt_command command) {
    struct spt_browse_page *browse = &spt_ui_current_page(c->ui)->browse.value.state;
    const struct spt_browse_data *data = &c->s->data.browse;
    struct spt_items items = {0};
    const struct spt_playlist_list *playlists = nullptr;
    if (browse->category_list.some) {
        if (data->categories.some) {
            spt_items_filtered(c, spt_ev_item_category, data->categories.value.items,
                               sizeof *data->categories.value.items, data->categories.value.len, &items);
        }
    } else if (browse->category_playlist_list.some) {
        playlists = evpage_category_playlists(c, &browse->category_playlist_list.value.category);
        if (playlists != nullptr) {
            spt_items_filtered(c, spt_ev_item_playlist, playlists->items.items, sizeof *playlists->items.items,
                               playlists->items.len, &items);
        }
    }
    size_t selected = spt_event_selected(c);
    if (selected >= items.len) return false;
    if (spt_event_navigate(c, command, selected, items.len)) return true;
    if (command.kind == spt_command_choose_selected) {
        if (browse->category_list.some) {
            const struct spt_category *category = items.items[selected];
            struct spt_client_request r = {.kind = spt_request_get_browse_category_playlists, .category.some = true};
            spt_event_copy(&spt_category_decl, category, &r.category.value, c->a);
            spt_event_send(c, &r);
            struct spt_page page = {.browse.some = true};
            page.browse.value.state.category_playlist_list.some = true;
            spt_event_copy(&spt_category_decl, category, &page.browse.value.state.category_playlist_list.value.category,
                           c->a);
            spt_ui_new_page(c->ui, &page);
        } else {
            const struct spt_playlist *playlist = items.items[selected];
            spt_event_browse_id(c, spt_context_playlist, buf_str(&playlist->id.id));
        }
    } else if (command.kind == spt_command_search) {
        spt_ui_new_search_popup(c->ui);
    } else {
        return false;
    }
    return true;
}

// --- The scrolled pages ---------------------------------------------------------------------------------

// The queue, the command help and the logs scroll over up to 10000 rows.
static bool evpage_scroll(struct spt_event *c, struct spt_command command) {
    size_t offset = 0;
    (void)spt_page_selected(spt_ui_current_page(c->ui), &offset);
    return spt_event_navigate(c, command, offset, 10000);
}

static bool evpage_command_help(struct spt_event *c, struct spt_command command) {
    if (command.kind == spt_command_search) {
        spt_ui_new_search_popup(c->ui);
        return true;
    }
    // esc (with no popup open) and the help key again close the help page, as in lazygit and k9s
    if (command.kind != spt_command_close_popup && command.kind != spt_command_open_command_help) {
        return evpage_scroll(c, command);
    }
    struct spt_ui_state *ui = c->ui;
    if (ui->screen.history.len > 1) {
        decl_drop(&spt_page_decl, &ui->screen.history.items[ui->screen.history.len - 1]);
        ui->screen.history.len--;
    }
    return true;
}

// --- Dispatch ---------------------------------------------------------------------------------------------

enum status spt_event_page_keys(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                struct error *err) {
    *handled = false;
    struct spt_page *page = spt_ui_current_page(c->ui);
    enum spt_page_type type = spt_page_type(page);
    // the search page reads the raw keys, not only the commands they map to
    if (type == spt_page_search) return evpage_search_keys(c, seq, handled, err);

    const struct spt_keymap_config *keymap = &c->s->configs->keymap;
    struct spt_command command;
    if (spt_keymap_find_command(keymap, seq, &command)) {
        switch (type) {
        case spt_page_library: *handled = evpage_library_command(c, command); return status_ok;
        case spt_page_context: return evpage_context_command(c, command, handled, err);
        case spt_page_browse: *handled = evpage_browse_command(c, command); return status_ok;
        // the lyrics page takes no commands
        case spt_page_lyrics: return status_ok;
        case spt_page_queue:
        case spt_page_logs: *handled = evpage_scroll(c, command); return status_ok;
        case spt_page_command_help: *handled = evpage_command_help(c, command); return status_ok;
        case spt_page_search: return status_ok;
        }
        return status_ok;
    }
    enum spt_action action;
    enum spt_action_target target;
    if (!spt_keymap_find_action(keymap, seq, &action, &target) || target != spt_action_target_selected_item) {
        return status_ok;
    }
    switch (type) {
    case spt_page_library: {
        struct spt_items items;
        evpage_library_items(c, &page->library.value.state, &items);
        return spt_event_action_on_selected(c, action, &items, handled, err);
    }
    case spt_page_context: return spt_event_focused_context_action(c, action, handled, err);
    case spt_page_browse: return evpage_browse_action(c, action, handled, err);
    case spt_page_search:
    case spt_page_lyrics:
    case spt_page_queue:
    case spt_page_command_help:
    case spt_page_logs: return status_ok;
    }
    return status_ok;
}

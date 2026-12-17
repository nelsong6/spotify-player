// The popups' keys (event/popup.rs) and the command palette (event/palette.rs): fzt's search over
// the menu in menu.yaml, and what its entries run.
//
// A palette entry's action is one of
// - a command, as named in the keymap config (NextTrack), run as if its key was pressed
// - action:<Action>, an action on the playing track (action:GoToRadio)
// - play:<playlist or album URI>, which plays it
// - radio:<playlist id>, a radio from a random song of that playlist
// - prompt:search / prompt:filter, which take a search term for Spotify or for the list on screen
#include <time.h>

#include "buildinfo.h"
#include "events_internal.h"
#include "fzt.h"
#include "platform/file.h"
#include "utils.h"

// --- A list popup (handle_command_for_list_popup) -------------------------------------------------------

// What a command did to a list of n items.
enum evpop_list_effect : uint8_t {
    evpop_list_none,   // not the list's command, or the list is empty
    evpop_list_moved,  // the selection moved to *id
    evpop_list_chosen, // *id was chosen
    evpop_list_closed,
    evpop_list_kept, // the list's command, with nothing to do
};

static enum evpop_list_effect evpop_list(struct spt_event *c, struct spt_command command, struct spt_list_state *list,
                                         size_t n, size_t *id) {
    size_t offset = c->ui->has_count ? c->ui->count_prefix : 1;
    size_t current = list->selected.some ? list->selected.value : 0;
    if (n == 0) return evpop_list_none;
    if (command.kind == spt_command_select_previous_or_scroll_up) {
        *id = current > offset ? current - offset : 0;
        list->selected = (typeof(list->selected)){true, *id};
        return evpop_list_moved;
    }
    if (command.kind == spt_command_select_next_or_scroll_down) {
        *id = current + offset < n - 1 ? current + offset : n - 1;
        list->selected = (typeof(list->selected)){true, *id};
        return evpop_list_moved;
    }
    if (command.kind == spt_command_choose_selected) {
        *id = current;
        return current < n ? evpop_list_chosen : evpop_list_kept;
    }
    if (command.kind == spt_command_close_popup) return evpop_list_closed;
    return evpop_list_none;
}

// A list whose choice only closes it or does what choose says: whether the command was the list's.
static bool evpop_simple_list(struct spt_event *c, struct spt_command command, struct spt_list_state *list, size_t n,
                              size_t *chosen, bool *was_chosen) {
    *was_chosen = false;
    size_t id = 0;
    switch (evpop_list(c, command, list, n, &id)) {
    case evpop_list_none: return false;
    case evpop_list_moved:
    case evpop_list_kept: return true;
    case evpop_list_closed: spt_ui_close_popup(c->ui); return true;
    case evpop_list_chosen:
        *chosen = id;
        *was_chosen = true;
        return true;
    }
    return false;
}

// --- The popups' own keys ------------------------------------------------------------------------------

static bool evpop_plain(const struct spt_key_sequence *seq, enum tui_key code) {
    return seq->len == 1 && seq->keys[0].mod == spt_key_plain && seq->keys[0].code.key == code;
}

// The query's last character taken off.
static void evpop_pop_char(struct buf *b) {
    size_t len = b->len;
    while (len > 0 && ((unsigned char)b->ptr[len - 1] & 0xC0) == 0x80) len--;
    b->len = len > 0 ? len - 1 : 0;
}

// Typing into a query: a character is added, backspace takes one off or (on an empty query) closes
// the popup. Whether the key was one of those; *changed when the query changed.
static bool evpop_query_key(struct spt_event *c, const struct spt_key_sequence *seq, struct buf *query,
                            bool *changed) {
    *changed = false;
    if (seq->len != 1 || seq->keys[0].mod != spt_key_plain) return false;
    struct tui_key_code code = seq->keys[0].code;
    if (code.key == tui_key_char) {
        if (query->a == nullptr) buf_init(query, c->a);
        spt_utf8_put(query, code.ch);
        *changed = true;
        return true;
    }
    if (code.key != tui_key_backspace) return false;
    if (query->len == 0) {
        spt_ui_close_popup(c->ui);
    } else {
        evpop_pop_char(query);
        *changed = true;
    }
    return true;
}

// handle_key_sequence_for_search_popup: the query, or else the page's keys.
STATUS static enum status evpop_search(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                       struct error *err) {
    bool changed = false;
    if (evpop_query_key(c, seq, &c->ui->screen.popup.value.search.value.query, &changed)) {
        if (changed) spt_page_select(spt_ui_current_page(c->ui), 0);
        *handled = true;
        return status_ok;
    }
    return spt_event_page_keys(c, seq, handled, err);
}

static bool evpop_create_playlist(struct spt_event *c, const struct spt_key_sequence *seq) {
    struct spt_playlist_create_popup *p = &c->ui->screen.popup.value.playlist_create.value;
    if (seq->len != 1) return false;
    if (evpop_plain(seq, tui_key_enter)) {
        struct spt_client_request r = {.kind = spt_request_create_playlist};
        buf_init(&r.text, c->a);
        buf_init(&r.desc, c->a);
        spt_line_input_text(&p->name, &r.text);
        spt_line_input_text(&p->desc, &r.desc);
        spt_event_send(c, &r);
        spt_ui_close_popup(c->ui);
        return true;
    }
    if (evpop_plain(seq, tui_key_tab) || evpop_plain(seq, tui_key_back_tab)) {
        p->current_field =
            p->current_field == spt_playlist_create_name ? spt_playlist_create_desc : spt_playlist_create_name;
        return true;
    }
    struct spt_line_input *in = p->current_field == spt_playlist_create_name ? &p->name : &p->desc;
    return spt_event_line_input(in, seq->keys[0], c->a) != spt_input_none;
}

// handle_item_action: the n-th action of the action list, on a copy of its item (the action may
// close the popup that holds it).
STATUS static enum status evpop_item_action(struct spt_event *c, size_t n, struct error *err) {
    struct spt_action_item item = {0};
    spt_event_copy(&spt_action_item_decl, &c->ui->screen.popup.value.action_list.value.t.item, &item, c->a);
    size_t count = 0;
    const enum spt_action *actions = spt_action_item_actions(&item, &count);
    enum spt_ev_item_kind kind = spt_ev_item_track;
    const void *record = nullptr;
    if (item.track.some) {
        record = &item.track.value.t.item;
    } else if (item.artist.some) {
        kind = spt_ev_item_artist;
        record = &item.artist.value.t.item;
    } else if (item.album.some) {
        kind = spt_ev_item_album;
        record = &item.album.value.t.item;
    } else if (item.playlist.some) {
        kind = spt_ev_item_playlist;
        record = &item.playlist.value.t.item;
    } else if (item.show.some) {
        kind = spt_ev_item_show;
        record = &item.show.value.t.item;
    } else if (item.episode.some) {
        kind = spt_ev_item_episode;
        record = &item.episode.value.t.item;
    }
    enum status result = status_ok;
    if (record != nullptr && n < count) {
        bool handled = false;
        result = spt_event_action(c, actions[n], kind, record, &handled, err);
    }
    decl_drop(&spt_action_item_decl, &item);
    return result;
}

STATUS static enum status evpop_action_list(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                            struct error *err) {
    size_t n = 0;
    (void)spt_action_item_actions(&c->ui->screen.popup.value.action_list.value.t.item, &n);
    struct spt_key first = seq->keys[0];
    if (seq->len > 0 && first.mod == spt_key_plain && first.code.key == tui_key_char && first.code.ch >= '0' &&
        first.code.ch <= '9' && (size_t)(first.code.ch - '0') < n) {
        *handled = true;
        return evpop_item_action(c, first.code.ch - '0', err);
    }
    struct spt_command command;
    if (!spt_keymap_find_command(&c->s->configs->keymap, seq, &command)) return status_ok;
    size_t id = 0;
    bool chosen = false;
    *handled = evpop_simple_list(c, command, &c->ui->screen.popup.value.action_list.value.t.list, n, &id, &chosen);
    return chosen ? evpop_item_action(c, id, err) : status_ok;
}

static void evpop_confirm(struct spt_event *c, const struct spt_key_sequence *seq) {
    const struct spt_confirmable *action = &c->ui->screen.popup.value.confirm_action.value.action;
    if (seq->len == 1 && seq->keys[0].mod == spt_key_plain && seq->keys[0].code.key == tui_key_char &&
        seq->keys[0].code.ch == 'y') {
        if (action->delete_track_from_playlist.some) {
            const struct spt_delete_track *d = &action->delete_track_from_playlist.value;
            struct spt_client_request r = {.kind = spt_request_delete_track_from_playlist};
            buf_init(&r.id, c->a);
            buf_init(&r.uri, c->a);
            buf_put(&r.id, buf_str(&d->playlist_id.id));
            buf_put(&r.uri, buf_str(&d->track_id.id));
            spt_event_send(c, &r);
        } else if (action->delete_from_library.some) {
            struct spt_client_request r = {.kind = spt_request_delete_from_library, .item_id.some = true};
            spt_event_copy(&spt_item_id_decl, &action->delete_from_library.value, &r.item_id.value, c->a);
            spt_event_send(c, &r);
        }
    }
    spt_ui_close_popup(c->ui);
}

// --- Lists ----------------------------------------------------------------------------------------------

static void evpop_artist_list(struct spt_event *c, struct spt_command command, bool *handled) {
    struct spt_artist_popup *p = &c->ui->screen.popup.value.artist_list.value.t;
    size_t id = 0;
    bool chosen = false;
    *handled = evpop_simple_list(c, command, &p->list, p->artists.len, &id, &chosen);
    if (!chosen) return;
    // the page or the action list takes the popup's place, so the artist is copied first
    struct spt_artist artist = {0};
    spt_event_copy(&spt_artist_decl, &p->artists.items[id], &artist, c->a);
    switch (p->action) {
    case spt_artist_popup_browse: spt_event_browse_id(c, spt_context_artist, buf_str(&artist.id.id)); break;
    case spt_artist_popup_show_actions: spt_event_show_actions(c, spt_ev_item_artist, &artist, false); break;
    }
    decl_drop(&spt_artist_decl, &artist);
}

// The user's playlist list: its items in the folder (only the ones the user may change, when adding
// to one) that the query matches, as pointers into the user data, from the event's scratch.
static size_t evpop_playlist_items(struct spt_event *c, const struct spt_playlist_popup_action *action,
                                   const struct spt_playlist_folder_item ***out) {
    const struct spt_user_data *data = &c->s->data.user_data;
    size_t folder = spt_playlist_popup_folder(action);
    struct buf lower;
    buf_init(&lower, &c->scratch.base);
    spt_lowercase(&lower, spt_playlist_popup_query(action));
    const struct spt_playlist_folder_item **items =
        data->playlists.len > 0 ? ALLOC(&c->scratch.base, const struct spt_playlist_folder_item *, data->playlists.len)
                                : nullptr;
    size_t count = 0;
    struct buf text;
    buf_init(&text, &c->scratch.base);
    for (size_t i = 0; i < data->playlists.len; i++) {
        const struct spt_playlist_folder_item *item = &data->playlists.items[i];
        if (!spt_playlist_item_in_folder(item, folder)) continue;
        if (!action->browse.some && !spt_playlist_item_modifiable(data, item)) continue;
        buf_clear(&text);
        spt_playlist_folder_item_display(&text, item);
        if (spt_query_matches(buf_str(&lower), buf_str(&text))) items[count++] = item;
    }
    *out = items;
    return count;
}

static void evpop_playlist_list(struct spt_event *c, struct spt_command command, bool *handled) {
    struct spt_playlist_popup *p = &c->ui->screen.popup.value.user_playlist_list.value.t;
    const struct spt_playlist_folder_item **items = nullptr;
    size_t n = evpop_playlist_items(c, &p->action, &items);
    size_t id = 0;
    bool chosen = false;
    *handled = evpop_simple_list(c, command, &p->list, n, &id, &chosen);
    if (!chosen) return;
    const struct spt_playlist_folder_item *item = items[id];
    if (item->folder.some) {
        // the same popup, in the folder, with the same query
        struct spt_playlist_popup_action *action = &p->action;
        size_t target = item->folder.value.target_id;
        if (action->browse.some) action->browse.value.folder_id = target;
        if (action->add_track.some) action->add_track.value.folder_id = target;
        if (action->add_episode.some) action->add_episode.value.folder_id = target;
        p->list = (struct spt_list_state){0};
        return;
    }
    str playlist = buf_str(&item->playlist.value.id.id);
    if (p->action.browse.some) {
        struct buf id_copy;
        buf_init(&id_copy, &c->scratch.base);
        buf_put(&id_copy, playlist);
        spt_event_browse_id(c, spt_context_playlist, buf_str(&id_copy));
        return;
    }
    struct spt_client_request r = {.kind = spt_request_add_playable_to_playlist};
    buf_init(&r.id, c->a);
    buf_init(&r.uri, c->a);
    buf_put(&r.id, playlist);
    if (p->action.add_track.some) {
        spt_id_uri(&r.uri, spt_id_track, buf_str(&p->action.add_track.value.track_id.id));
    } else {
        spt_id_uri(&r.uri, spt_id_episode, buf_str(&p->action.add_episode.value.episode_id.id));
    }
    spt_event_send(c, &r);
    spt_ui_close_popup(c->ui);
}

// handle_command_for_context_browsing_list_popup: the followed artists or saved albums.
static void evpop_browsing_list(struct spt_event *c, struct spt_command command, struct spt_list_state *list,
                                enum spt_context_kind kind, bool *handled) {
    const struct spt_user_data *data = &c->s->data.user_data;
    bool artists = kind == spt_context_artist;
    size_t n = artists ? data->followed_artists.len : data->saved_albums.len;
    size_t id = 0;
    bool chosen = false;
    *handled = evpop_simple_list(c, command, list, n, &id, &chosen);
    if (!chosen) return;
    struct buf copy;
    buf_init(&copy, &c->scratch.base);
    buf_put(&copy, buf_str(artists ? &data->followed_artists.items[id].id.id : &data->saved_albums.items[id].id.id));
    spt_event_browse_id(c, kind, buf_str(&copy));
}

// The theme list: each theme is drawn with as it's selected, and closing it goes back to the first
// (the one in use when it opened).
static void evpop_preview_theme(struct spt_event *c, size_t id) {
    if (id >= c->ui->local_items.len) return;
    const struct spt_theme *theme = spt_theme_find(&c->s->configs->theme, buf_str(&c->ui->local_items.items[id]));
    if (theme != nullptr) c->ui->theme = theme;
}

static void evpop_theme_list(struct spt_event *c, struct spt_command command, bool *handled) {
    size_t id = 0;
    switch (evpop_list(c, command, &c->ui->local_list, c->ui->local_items.len, &id)) {
    case evpop_list_none: *handled = false; return;
    case evpop_list_kept: break;
    case evpop_list_moved: evpop_preview_theme(c, id); break;
    case evpop_list_chosen: spt_ui_close_popup(c->ui); break;
    case evpop_list_closed:
        evpop_preview_theme(c, 0);
        spt_ui_close_popup(c->ui);
        break;
    }
    *handled = true;
}

static void evpop_output_list(struct spt_event *c, struct spt_command command, bool *handled) {
    size_t id = 0;
    bool chosen = false;
    *handled = evpop_simple_list(c, command, &c->ui->local_list, c->ui->local_items.len, &id, &chosen);
    if (!chosen) return;
    // the cast keeps its own lock: the output is turned on or off once the state's is let go
    if (c->output.a == nullptr) buf_init(&c->output, c->a);
    buf_clear(&c->output);
    buf_put(&c->output, buf_str(&c->ui->local_items.items[id]));
    c->after = spt_after_toggle_output;
}

// The PC list: the groups, then each PC playing the session.
static void evpop_pc_list(struct spt_event *c, struct spt_command command, bool *handled) {
    struct spt_pc_list pcs = {0};
    if (c->e->screen != nullptr) spt_screen_pcs(c->e->screen, &pcs, c->a);
    size_t id = 0;
    bool chosen = false;
    *handled = evpop_simple_list(c, command, &c->ui->screen.popup.value.pc_list.value,
                                 SPT_SCREEN_GROUP_COUNT + pcs.items.len, &id, &chosen);
    if (chosen && c->e->screen != nullptr) {
        if (id < SPT_SCREEN_GROUP_COUNT) {
            c->after = spt_after_set_group;
            c->group = (enum spt_screen_group)id;
        } else {
            const struct spt_pc *pc = &pcs.items.items[id - SPT_SCREEN_GROUP_COUNT];
            spt_event_copy(&spt_pc_decl, pc, &c->pc, c->a);
            c->muted = !pc->muted;
            c->after = spt_after_set_muted;
        }
    }
    decl_drop(&spt_pc_list_decl, &pcs);
}

// handle_key_sequence_for_popup.
enum status spt_event_popup_keys(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                 struct error *err) {
    struct spt_ui_state *ui = c->ui;
    *handled = false;
    if (seq->len == 0) return status_ok;
    struct spt_command command;
    bool has_command = spt_keymap_find_command(&c->s->configs->keymap, seq, &command);
    switch (ui->local_popup) {
    case spt_popup_shared: break;
    case spt_popup_info:
        spt_ui_close_popup(ui);
        *handled = true;
        return status_ok;
    case spt_popup_theme_list:
        if (has_command) evpop_theme_list(c, command, handled);
        return status_ok;
    case spt_popup_output_list:
        if (has_command) evpop_output_list(c, command, handled);
        return status_ok;
    }
    if (!ui->screen.popup.some) return status_ok;
    struct spt_popup *p = &ui->screen.popup.value;

    // the popups that read the keys themselves
    if (p->search.some) return evpop_search(c, seq, handled, err);
    if (p->command_palette.some) {
        *handled = true;
        return spt_event_palette_keys(c, seq, err);
    }
    if (p->playlist_create.some) {
        *handled = evpop_create_playlist(c, seq);
        return status_ok;
    }
    if (p->action_list.some) return evpop_action_list(c, seq, handled, err);
    if (p->confirm_action.some) {
        evpop_confirm(c, seq);
        *handled = true;
        return status_ok;
    }
    if (p->user_playlist_list.some) {
        struct spt_playlist_popup_action *action = &p->user_playlist_list.value.t.action;
        struct buf *query = action->browse.some      ? &action->browse.value.search_query
                            : action->add_track.some ? &action->add_track.value.search_query
                                                     : &action->add_episode.value.search_query;
        bool changed = false;
        if (evpop_query_key(c, seq, query, &changed)) {
            if (changed) {
                struct spt_list_state *list = &p->user_playlist_list.value.t.list;
                list->selected = (typeof(list->selected)){true, 0};
            }
            *handled = true;
            return status_ok;
        }
    }

    if (!has_command) return status_ok;
    if (p->artist_list.some) {
        evpop_artist_list(c, command, handled);
    } else if (p->user_playlist_list.some) {
        evpop_playlist_list(c, command, handled);
    } else if (p->user_followed_artist_list.some) {
        evpop_browsing_list(c, command, &p->user_followed_artist_list.value, spt_context_artist, handled);
    } else if (p->user_saved_album_list.some) {
        evpop_browsing_list(c, command, &p->user_saved_album_list.value, spt_context_album, handled);
    } else if (p->pc_list.some) {
        evpop_pc_list(c, command, handled);
    }
    return status_ok;
}

// --- The command palette ----------------------------------------------------------------------------------

#define PALETTE_MENU_FILE "menu.yaml"
#define PALETTE_EDIT_MENU "edit-menu"
#define PALETTE_INFO "info"

// The menu used until menu.yaml exists, and copied there by "edit menu".
static const unsigned char evpop_default_menu[] = {
#embed "../examples/menu.yaml"
};

static str evpop_default_menu_text(void) {
    return (str){(const char *)evpop_default_menu, sizeof evpop_default_menu};
}

struct spt_palette_session {
    struct fzt_host host;
    struct fzt_host_frame frame;
    // The frame's JSON as the popup shows it: a popup showing other JSON is another PC's palette.
    struct buf shown;
};

void spt_event_drop_palette(struct spt_events *e) {
    struct spt_palette_session *p = e->palette;
    if (p == nullptr) return;
    fzt_host_frame_drop(&p->frame);
    fzt_host_drop(&p->host);
    buf_drop(&p->shown);
    ALLOC_DROP(e->state->a, p, 1);
    e->palette = nullptr;
}

static void evpop_menu_path(struct spt_event *c, struct buf *out) {
    platform_path_join(out, buf_str(&c->s->configs->config_folder), STR(PALETTE_MENU_FILE));
}

// The menu: menu.yaml, read fresh so edits show up without a restart, else the default.
STATUS static enum status evpop_read_menu(struct spt_event *c, struct buf *out, struct error *err) {
    struct buf path;
    buf_init(&path, &c->scratch.base);
    evpop_menu_path(c, &path);
    if (!platform_file_exists(buf_str(&path))) {
        buf_put(out, evpop_default_menu_text());
        return status_ok;
    }
    struct error read;
    if (platform_file_read(buf_str(&path), out, &read) != status_ok) {
        error_set(err, "read %.*s: %s", (int)path.len, path.ptr, read.text);
        return status_failed;
    }
    return status_ok;
}

static void evpop_command(struct fzt_host_options *o, str name, str description, str action) {
    struct fzt_host_command *command = FZT_PUSH(&o->commands);
    fzt_set(&command->name, name);
    fzt_set(&command->description, description);
    fzt_set(&command->action, action);
}

// The popup shows the palette's frame now.
static void evpop_show_frame(struct spt_event *c) {
    struct spt_palette_session *palette = c->e->palette;
    buf_clear(&palette->shown);
    fzt_host_frame_json(&palette->frame, &palette->shown);
    struct spt_palette_popup *popup = &c->ui->screen.popup.value.command_palette.value;
    if (popup->shown.some) buf_drop(&popup->shown.value);
    popup->shown.some = true;
    buf_init(&popup->shown.value, c->a);
    buf_put(&popup->shown.value, buf_str(&palette->shown));
}

STATUS static enum status evpop_open_session(struct spt_event *c, struct error *err) {
    struct buf menu;
    buf_init(&menu, &c->scratch.base);
    if (evpop_read_menu(c, &menu, err) != status_ok) return status_failed;
    struct fzt_host_options opts = {0};
    fzt_set(&opts.title, STR("spt"));
    opts.width = 100;
    opts.height = 40;
    fzt_set(&opts.frontend, STR("spt"));
    fzt_set(&opts.version, buildinfo_version());
    evpop_command(&opts, STR("edit menu"), STR("Open " PALETTE_MENU_FILE " in your editor"), STR(PALETTE_EDIT_MENU));
    evpop_command(&opts, STR("info"), STR("Show this app's repo, build, install path and checkout"),
                  STR(PALETTE_INFO));
    struct spt_palette_session *palette = ALLOC(c->a, struct spt_palette_session, 1);
    *palette = (struct spt_palette_session){0};
    buf_init(&palette->shown, c->a);
    struct error opened;
    enum status s = fzt_host_open(&palette->host, buf_str(&menu), &opts, buildinfo_version(), &palette->frame, &opened);
    fzt_host_options_drop(&opts);
    if (s != status_ok) {
        fzt_host_frame_drop(&palette->frame);
        buf_drop(&palette->shown);
        ALLOC_DROP(c->a, palette, 1);
        error_set(err, "fzt: %s", opened.text);
        return status_failed;
    }
    c->e->palette = palette;
    return status_ok;
}

void spt_event_open_palette(struct spt_event *c) {
    spt_event_drop_palette(c->e);
    struct error err;
    enum status s = evpop_open_session(c, &err);
    struct spt_popup *p = spt_event_new_popup(c);
    p->command_palette.some = true;
    if (s == status_ok) {
        evpop_show_frame(c);
        return;
    }
    spt_log(spt_log_error, "Failed to open the command palette: %s", err.text);
    struct spt_palette_popup *popup = &p->command_palette.value;
    popup->failed.some = true;
    buf_init(&popup->failed.value, c->a);
    buf_put(&popup->failed.value, str_from(err.text));
}

// The key as fzt names it, false for one it doesn't take.
static bool evpop_fzt_key(struct spt_key key, struct fzt_key_event *ev) {
    if (key.mod != spt_key_plain) return false;
    const char *name = nullptr;
    switch (key.code.key) {
    case tui_key_char: {
        fzt_set(&ev->key, STR("char"));
        struct buf ch;
        buf_init(&ch, alloc_heap());
        spt_utf8_put(&ch, key.code.ch);
        fzt_set(&ev->ch, buf_str(&ch));
        buf_drop(&ch);
        return true;
    }
    case tui_key_enter: name = "enter"; break;
    case tui_key_esc: name = "esc"; break;
    case tui_key_up: name = "up"; break;
    case tui_key_down: name = "down"; break;
    case tui_key_left: name = "left"; break;
    case tui_key_right: name = "right"; break;
    case tui_key_tab: name = "tab"; break;
    case tui_key_back_tab: name = "backtab"; break;
    case tui_key_backspace: name = "backspace"; break;
    case tui_key_delete: name = "delete"; break;
    case tui_key_home: name = "home"; break;
    case tui_key_end: name = "end"; break;
    case tui_key_page_up: name = "pgup"; break;
    case tui_key_page_down: name = "pgdn"; break;
    case tui_key_insert:
    case tui_key_f:
    case tui_key_null:
    case tui_key_caps_lock:
    case tui_key_scroll_lock:
    case tui_key_num_lock:
    case tui_key_print_screen:
    case tui_key_pause:
    case tui_key_menu:
    case tui_key_keypad_begin:
    case tui_key_media:
    case tui_key_modifier: return false;
    }
    if (name == nullptr) return false;
    fzt_set(&ev->key, str_from(name));
    return true;
}

// search_spotify: a search page for the query, its results asked for.
static void evpop_search_spotify(struct spt_event *c, str text) {
    str query = fzt_trim_space(text);
    if (query.len == 0) return;
    struct spt_page page;
    spt_page_new_search(&page);
    struct spt_search_variant *search = &page.search.value;
    spt_line_input_set(&search->line_input, query, c->a);
    buf_init(&search->current_query, c->a);
    buf_put(&search->current_query, query);
    search->state.focus = spt_search_focus_tracks;
    spt_ui_new_page(c->ui, &page);
    if (spt_search_begin(&c->s->data.caches, query, c->now_ms)) {
        struct spt_client_request r = {.kind = spt_request_search};
        buf_init(&r.text, c->a);
        buf_put(&r.text, query);
        spt_event_send(c, &r);
    }
}

// edit_menu: menu.yaml opened with the system's default app, the default menu written there first.
STATUS static enum status evpop_edit_menu(struct spt_event *c, struct error *err) {
    struct buf path;
    buf_init(&path, &c->scratch.base);
    evpop_menu_path(c, &path);
    struct error inner;
    if (!platform_file_exists(buf_str(&path)) &&
        platform_file_write(buf_str(&path), evpop_default_menu_text(), &inner) != status_ok) {
        error_set(err, "write %.*s: %s", (int)path.len, path.ptr, inner.text);
        return status_failed;
    }
    if (c->e->hooks.open == nullptr) {
        error_set(err, "open %.*s: nothing opens files here", (int)path.len, path.ptr);
        return status_failed;
    }
    if (c->e->hooks.open(c->e->hooks.ctx, buf_str(&path), &inner) != status_ok) {
        error_set(err, "open %.*s: %s", (int)path.len, path.ptr, inner.text);
        return status_failed;
    }
    return status_ok;
}

// The info panel's lines, as buildinfo reads them now.
static void evpop_info(struct spt_event *c) {
    struct spt_ui_state *ui = c->ui;
    spt_ui_close_popup(ui);
    struct timespec now = {0};
    (void)timespec_get(&now, TIME_UTC);
    struct buildinfo_lines lines;
    buildinfo_read(STR("ix/spotify-player"), now, c->a, &lines);
    platform_buf_list_drop(&ui->info_labels);
    platform_buf_list_drop(&ui->info_values);
    platform_buf_list_init(&ui->info_labels, ui->a);
    platform_buf_list_init(&ui->info_values, ui->a);
    for (size_t i = 0; i < lines.len; i++) {
        platform_buf_list_push(&ui->info_labels, lines.line[i].label);
        platform_buf_list_push(&ui->info_values, lines.line[i].value);
    }
    buildinfo_lines_drop(&lines);
    ui->local_popup = spt_popup_info;
}

#define EVPOP_ACTION_(id, name) id,
static const enum spt_action evpop_actions[] = {SPT_ACTIONS(EVPOP_ACTION_)};
#undef EVPOP_ACTION_

static bool evpop_action_named(str name, enum spt_action *out) {
    for (size_t i = 0; i < sizeof evpop_actions / sizeof evpop_actions[0]; i++) {
        if (str_eq(spt_action_name(evpop_actions[i]), name)) {
            *out = evpop_actions[i];
            return true;
        }
    }
    return false;
}

// A command by its name alone: one that takes a value (VolumeChange { offset }) is no command's
// name, as serde reads it.
static bool evpop_command_named(str name, struct spt_command *out) {
    if (!spt_command_from_name(name, out)) return false;
    return out->kind != spt_command_volume_change && out->kind != spt_command_seek_forward &&
           out->kind != spt_command_seek_backward;
}

// play:<playlist or album URI>.
STATUS static enum status evpop_play(struct spt_event *c, str action, str uri, struct error *err) {
    bool album = str_starts_with(uri, STR("spotify:album:"));
    str type = {0}, id = {0};
    if (!spt_uri_split(uri, &type, &id) || !str_eq(type, album ? STR("album") : STR("playlist")) ||
        !spt_id_is_valid(album ? spt_id_album : spt_id_playlist, id)) {
        error_set(err, "`%.*s` needs a playlist or album URI", (int)action.len, action.ptr);
        return status_failed;
    }
    struct spt_player_request p = {.kind = spt_player_start_playback, .start.some = true};
    spt_context_id_set(&p.start.value.context, album ? spt_context_album : spt_context_playlist, id, c->a);
    spt_event_send_player(c, &p);
    return status_ok;
}

// run_action: what a picked entry runs.
STATUS static enum status evpop_run_action(struct spt_event *c, str action, struct error *err) {
    if (action.len == 0) return status_ok;
    if (str_starts_with(action, STR("play:"))) return evpop_play(c, action, str_slice(action, 5, action.len - 5), err);
    if (str_starts_with(action, STR("radio:"))) {
        str id = str_slice(action, 6, action.len - 6);
        if (!spt_id_is_valid(spt_id_playlist, id)) {
            error_set(err, "`%.*s` needs a playlist id", (int)action.len, action.ptr);
            return status_failed;
        }
        struct spt_client_request r = {.kind = spt_request_start_random_track_radio};
        buf_init(&r.id, c->a);
        buf_put(&r.id, id);
        spt_event_send(c, &r);
        return status_ok;
    }
    bool handled = false;
    if (str_starts_with(action, STR("action:"))) {
        str name = str_slice(action, 7, action.len - 7);
        enum spt_action a;
        if (!evpop_action_named(name, &a)) {
            error_set(err, "unknown action `%.*s` in " PALETTE_MENU_FILE, (int)name.len, name.ptr);
            return status_failed;
        }
        return spt_event_global_action(c, a, spt_action_target_playing_track, &handled, err);
    }
    struct spt_command command;
    if (!evpop_command_named(action, &command)) {
        error_set(err, "unknown command `%.*s` in " PALETTE_MENU_FILE, (int)action.len, action.ptr);
        return status_failed;
    }
    // as if its key was pressed: a page's own command is the page's
    const struct spt_keymap_config *keymap = &c->s->configs->keymap;
    for (size_t i = 0; i < keymap->keymaps.len; i++) {
        if (!spt_command_eq(keymap->keymaps.items[i].command, command)) continue;
        if (spt_event_page_keys(c, &keymap->keymaps.items[i].key_sequence, &handled, err) != status_ok) {
            return status_failed;
        }
        if (handled) return status_ok;
        break;
    }
    if (spt_event_global_command(c, command, &handled, err) != status_ok) return status_failed;
    if (!handled) {
        struct buf name;
        buf_init(&name, &c->scratch.base);
        spt_command_debug(&name, command);
        spt_log(spt_log_warn, "%.*s has nothing to act on here", (int)name.len, name.ptr);
    }
    return status_ok;
}

// The palette closed: its popup and its session.
static void evpop_close_palette(struct spt_event *c) {
    spt_ui_close_popup(c->ui);
    spt_event_drop_palette(c->e);
}

// A select pick: a prompt opens in the palette, anything else runs.
STATUS static enum status evpop_select(struct spt_event *c, str action, struct error *err) {
    if (!str_starts_with(action, STR("prompt:"))) {
        evpop_close_palette(c);
        return evpop_run_action(c, action, err);
    }
    str prompt = str_slice(action, 7, action.len - 7);
    str placeholder = {0};
    if (str_eq(prompt, STR("search"))) {
        placeholder = STR("search Spotify\xE2\x80\xA6");
    } else if (str_eq(prompt, STR("filter"))) {
        placeholder = STR("filter this list\xE2\x80\xA6");
    } else {
        error_set(err, "unknown prompt `%.*s` in " PALETTE_MENU_FILE, (int)prompt.len, prompt.ptr);
        return status_failed;
    }
    struct fzt_host_prompt p = {0};
    fzt_set(&p.mode, prompt);
    fzt_set(&p.action, prompt);
    fzt_set(&p.placeholder, placeholder);
    fzt_host_prompt(&c->e->palette->host, &p, &c->e->palette->frame);
    fzt_text_drop(&p.mode);
    fzt_text_drop(&p.action);
    fzt_text_drop(&p.icon);
    fzt_text_drop(&p.placeholder);
    evpop_show_frame(c);
    return status_ok;
}

// What was picked, once the popup has closed (the pick's text is copied out of the frame first).
STATUS static enum status evpop_pick(struct spt_event *c, str kind, str action, str text, struct error *err) {
    if (str_eq(kind, STR("select"))) return evpop_select(c, action, err);
    evpop_close_palette(c);
    if (str_eq(kind, STR("prompt"))) {
        if (str_eq(action, STR("search"))) {
            evpop_search_spotify(c, text);
        } else if (str_eq(action, STR("filter"))) {
            spt_ui_new_search_popup(c->ui);
            struct buf *query = &c->ui->screen.popup.value.search.value.query;
            buf_init(query, c->a);
            buf_put(query, text);
        } else {
            error_set(err, "unknown prompt `%.*s`", (int)action.len, action.ptr);
            return status_failed;
        }
        return status_ok;
    }
    if (str_eq(kind, STR("command"))) {
        if (str_eq(action, STR(PALETTE_EDIT_MENU))) return evpop_edit_menu(c, err);
        if (str_eq(action, STR(PALETTE_INFO))) evpop_info(c);
    }
    return status_ok;
}

enum status spt_event_palette_keys(struct spt_event *c, const struct spt_key_sequence *seq, struct error *err) {
    struct spt_palette_session *palette = c->e->palette;
    const struct spt_palette_popup *popup = &c->ui->screen.popup.value.command_palette.value;
    bool ours = palette != nullptr && popup->shown.some &&
                str_eq(buf_str(&popup->shown.value), buf_str(&palette->shown));
    if (!ours) {
        // it only says why it couldn't open, or shows another PC's palette: any key closes it
        evpop_close_palette(c);
        return status_ok;
    }
    if (seq->len == 0) return status_ok;
    struct fzt_key_event ev = {0};
    if (!evpop_fzt_key(seq->keys[seq->len - 1], &ev)) return status_ok;
    struct error inner;
    enum status s = fzt_host_key(&palette->host, &ev, &palette->frame, &inner);
    fzt_text_drop(&ev.key);
    fzt_text_drop(&ev.ch);
    if (s != status_ok) {
        error_set(err, "%s", inner.text);
        return status_failed;
    }
    if (!palette->frame.has_result) {
        evpop_show_frame(c);
        return status_ok;
    }
    // the pick, copied: closing the palette gives back its frame
    struct buf kind, action, text;
    buf_init(&kind, &c->scratch.base);
    buf_init(&action, &c->scratch.base);
    buf_init(&text, &c->scratch.base);
    buf_put(&kind, fzt_str(&palette->frame.result.kind));
    buf_put(&action, fzt_str(&palette->frame.result.action));
    buf_put(&text, fzt_str(&palette->frame.result.text));
    return evpop_pick(c, buf_str(&kind), buf_str(&action), buf_str(&text), err);
}

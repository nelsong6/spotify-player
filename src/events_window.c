// The windows' commands and actions (event/window.rs, page.rs's handle_navigation_command, and
// command.rs's construct_*_actions): what a key does to the selected item of a track table, an
// episode table or a list.
#include <string.h>

#include "events_internal.h"
#include "problem.h"
#include "platform/core.h"
#include "utils.h"

// --- Items -------------------------------------------------------------------------------------------

// The item's Display, as the search popup's query is matched against it.
static void evwin_item_text(struct spt_event *c, enum spt_ev_item_kind kind, const void *item, struct buf *out) {
    switch (kind) {
    case spt_ev_item_track:
        spt_track_display(out, item, c->s->configs->app.explicit_icon);
        return;
    case spt_ev_item_album: spt_album_display(out, item); return;
    case spt_ev_item_artist: buf_put(out, buf_str(&((const struct spt_artist *)item)->name)); return;
    case spt_ev_item_playlist: spt_playlist_display(out, item); return;
    case spt_ev_item_show: buf_put(out, buf_str(&((const struct spt_show *)item)->name)); return;
    case spt_ev_item_episode: spt_episode_display(out, item); return;
    case spt_ev_item_folder_item: spt_playlist_folder_item_display(out, item); return;
    case spt_ev_item_category: buf_put(out, buf_str(&((const struct spt_category *)item)->name)); return;
    }
}

void spt_items_filtered_refs(struct spt_event *c, enum spt_ev_item_kind kind, const void *const *refs, size_t count,
                             struct spt_items *out) {
    struct allocator *a = &c->scratch.base;
    *out = (struct spt_items){.kind = kind, .items = count > 0 ? ALLOC(a, const void *, count) : nullptr};
    struct buf query, text;
    buf_init(&query, a);
    buf_init(&text, a);
    spt_lowercase(&query, spt_ui_search_query(c->ui));
    for (size_t i = 0; i < count; i++) {
        buf_clear(&text);
        evwin_item_text(c, kind, refs[i], &text);
        if (spt_query_matches(buf_str(&query), buf_str(&text))) out->items[out->len++] = refs[i];
    }
}

// Pointers to each of count records of size bytes.
static const void **evwin_refs(struct spt_event *c, const void *records, size_t size, size_t count) {
    if (count == 0) return nullptr;
    const void **refs = ALLOC(&c->scratch.base, const void *, count);
    for (size_t i = 0; i < count; i++) refs[i] = &((const char *)records)[i * size];
    return refs;
}

void spt_items_filtered(struct spt_event *c, enum spt_ev_item_kind kind, const void *records, size_t size, size_t count,
                        struct spt_items *out) {
    spt_items_filtered_refs(c, kind, evwin_refs(c, records, size, count), count, out);
}

void spt_items_all(struct spt_event *c, enum spt_ev_item_kind kind, const void *records, size_t size, size_t count,
                   struct spt_items *out) {
    *out = (struct spt_items){.kind = kind, .items = evwin_refs(c, records, size, count), .len = count};
}

// --- The actions an item offers (construct_*_actions) --------------------------------------------------

#define WINDOW_ACTIONS_MAX 12

static size_t evwin_actions(struct spt_event *c, enum spt_ev_item_kind kind, const void *item,
                             enum spt_action out[WINDOW_ACTIONS_MAX]) {
    const struct spt_user_data *data = &c->s->data.user_data;
    size_t n = 0;
    switch (kind) {
    case spt_ev_item_track:
        out[n++] = spt_action_go_to_artist;
        out[n++] = spt_action_go_to_album;
        out[n++] = spt_action_go_to_radio;
        out[n++] = spt_action_show_actions_on_album;
        out[n++] = spt_action_show_actions_on_artist;
        out[n++] = spt_action_copy_link;
        out[n++] = spt_action_add_to_playlist;
        out[n++] = spt_action_add_to_queue;
        out[n++] = spt_user_data_is_liked(data, item) ? spt_action_delete_from_liked : spt_action_add_to_liked;
        return n;
    case spt_ev_item_album: {
        const struct spt_album *album = item;
        out[n++] = spt_action_go_to_artist;
        out[n++] = spt_action_go_to_radio;
        out[n++] = spt_action_show_actions_on_artist;
        out[n++] = spt_action_copy_link;
        out[n++] = spt_action_add_to_queue;
        bool saved = false;
        for (size_t i = 0; i < data->saved_albums.len && !saved; i++) {
            saved = str_eq(buf_str(&data->saved_albums.items[i].id.id), buf_str(&album->id.id));
        }
        out[n++] = saved ? spt_action_delete_from_library : spt_action_add_to_library;
        return n;
    }
    case spt_ev_item_artist: {
        const struct spt_artist *artist = item;
        out[n++] = spt_action_go_to_radio;
        out[n++] = spt_action_copy_link;
        bool followed = false;
        for (size_t i = 0; i < data->followed_artists.len && !followed; i++) {
            followed = str_eq(buf_str(&data->followed_artists.items[i].id.id), buf_str(&artist->id.id));
        }
        out[n++] = followed ? spt_action_unfollow : spt_action_follow;
        return n;
    }
    case spt_ev_item_playlist:
        out[n++] = spt_action_go_to_radio;
        out[n++] = spt_action_go_to_random_song_radio;
        out[n++] = spt_action_copy_link;
        out[n++] =
            spt_user_data_follows_playlist(data, item) ? spt_action_delete_from_library : spt_action_add_to_library;
        return n;
    case spt_ev_item_show: {
        const struct spt_show *show = item;
        out[n++] = spt_action_copy_link;
        bool saved = false;
        for (size_t i = 0; i < data->saved_shows.len && !saved; i++) {
            saved = str_eq(buf_str(&data->saved_shows.items[i].id.id), buf_str(&show->id.id));
        }
        out[n++] = saved ? spt_action_delete_from_library : spt_action_add_to_library;
        return n;
    }
    case spt_ev_item_episode: {
        const struct spt_episode *episode = item;
        out[n++] = spt_action_copy_link;
        out[n++] = spt_action_add_to_playlist;
        out[n++] = spt_action_add_to_queue;
        if (episode->show.some) {
            out[n++] = spt_action_show_actions_on_show;
            out[n++] = spt_action_go_to_show;
        }
        return n;
    }
    case spt_ev_item_folder_item:
    case spt_ev_item_category: return 0;
    }
    return 0;
}

#define WINDOW_ACTION_ITEM_(field)                                                                                     \
    case spt_ev_item_##field:                                                                                         \
        it->field.some = true;                                                                                         \
        spt_event_copy(&spt_##field##_decl, item, &it->field.value.t.item, c->a);                                      \
        for (size_t i = 0; i < n; i++) *DECL_PUSH(it->field.value.t.actions, c->a) = actions[i];                       \
        break;

void spt_event_show_actions(struct spt_event *c, enum spt_ev_item_kind kind, const void *item,
                            bool delete_from_playlist) {
    if (kind == spt_ev_item_folder_item) {
        const struct spt_playlist_folder_item *folder_item = item;
        if (!folder_item->playlist.some) return;
        kind = spt_ev_item_playlist;
        item = &folder_item->playlist.value;
    }
    if (kind == spt_ev_item_category) return;
    enum spt_action actions[WINDOW_ACTIONS_MAX + 1];
    size_t n = evwin_actions(c, kind, item, actions);
    if (delete_from_playlist) actions[n++] = spt_action_delete_from_playlist;
    struct spt_popup *p = spt_event_new_popup(c);
    p->action_list.some = true;
    struct spt_action_item *it = &p->action_list.value.t.item;
    switch (kind) {
        WINDOW_ACTION_ITEM_(track)
        WINDOW_ACTION_ITEM_(album)
        WINDOW_ACTION_ITEM_(artist)
        WINDOW_ACTION_ITEM_(playlist)
        WINDOW_ACTION_ITEM_(show)
        WINDOW_ACTION_ITEM_(episode)
    case spt_ev_item_folder_item:
    case spt_ev_item_category: break;
    }
}
#undef WINDOW_ACTION_ITEM_

// --- Navigation (handle_navigation_command) ------------------------------------------------------------

static size_t evwin_add(size_t x, size_t y) {
    return x > SIZE_MAX - y ? SIZE_MAX : x + y;
}

static size_t evwin_mul(size_t x, size_t y) {
    return y != 0 && x > SIZE_MAX / y ? SIZE_MAX : x * y;
}

bool spt_event_navigate(struct spt_event *c, struct spt_command command, size_t id, size_t len) {
    if (len == 0) return false;
    struct spt_page *page = spt_ui_current_page(c->ui);
    size_t count = c->ui->has_count ? c->ui->count_prefix : 1;
    size_t page_rows = evwin_mul(count, c->s->configs->app.page_size_in_rows);
    size_t to = 0;
    // the handlers test the few commands they take, as a switch would list the many they don't
    enum spt_command_kind k = command.kind;
    if (k == spt_command_select_next_or_scroll_down) {
        to = evwin_add(id, count);
    } else if (k == spt_command_select_previous_or_scroll_up) {
        to = id > count ? id - count : 0;
    } else if (k == spt_command_page_select_next_or_scroll_down) {
        to = evwin_add(id, page_rows);
    } else if (k == spt_command_page_select_previous_or_scroll_up) {
        to = id > page_rows ? id - page_rows : 0;
    } else if (k == spt_command_select_last_or_scroll_to_bottom) {
        to = len - 1;
    } else if (k != spt_command_select_first_or_scroll_to_top) {
        return false;
    }
    spt_page_select(page, to < len - 1 ? to : len - 1);
    return true;
}

// --- Playing ------------------------------------------------------------------------------------------

// The tracks context playing: id, or none.
static void evwin_set_tracks_id(struct spt_event *c, const struct spt_context_id *id) {
    struct spt_player_state *player = &c->s->player;
    if (player->has_tracks_id) decl_drop(&spt_tracks_id_decl, &player->tracks_id);
    player->tracks_id = (struct spt_tracks_id){0};
    player->has_tracks_id = id != nullptr && id->tracks.some;
    if (!player->has_tracks_id) return;
    buf_init(&player->tracks_id.uri, c->a);
    buf_put(&player->tracks_id.uri, buf_str(&id->tracks.value.uri));
    buf_init(&player->tracks_id.kind, c->a);
    buf_put(&player->tracks_id.kind, buf_str(&id->tracks.value.kind));
}

static void evwin_play(struct spt_event *c, struct spt_playback_start *start) {
    struct spt_player_request p = {.kind = spt_player_start_playback, .start = {true, *start}};
    *start = (struct spt_playback_start){0};
    spt_event_send_player(c, &p);
}

// A playback of the one item, of the type and id.
static void evwin_play_one(struct spt_event *c, enum spt_id_type type, str id) {
    evwin_set_tracks_id(c, nullptr);
    struct spt_playback_start start = {.is_uris = true};
    struct buf *uri = DECL_PUSH(start.uris, c->a);
    buf_init(uri, c->a);
    spt_id_uri(uri, type, id);
    evwin_play(c, &start);
}

static void evwin_queue(struct spt_event *c, enum spt_id_type type, str id) {
    struct spt_client_request r = {.kind = spt_request_add_playable_to_queue};
    buf_init(&r.uri, c->a);
    spt_id_uri(&r.uri, type, id);
    spt_event_send(c, &r);
}

static bool evwin_search_popup(const struct spt_event *c) {
    return c->ui->screen.popup.some && c->ui->screen.popup.value.search.some;
}

// --- Selected items -------------------------------------------------------------------------------------

enum status spt_event_action_on_selected(struct spt_event *c, enum spt_action action, const struct spt_items *items,
                                         bool *handled, struct error *err) {
    size_t id = spt_event_selected(c);
    if (id >= items->len) {
        *handled = false;
        return status_ok;
    }
    return spt_event_action(c, action, items->kind, items->items[id], handled, err);
}

bool spt_event_track_list(struct spt_event *c, struct spt_command command, const struct spt_items *tracks) {
    size_t id = spt_event_selected(c);
    if (id >= tracks->len) return false;
    if (spt_event_navigate(c, command, id, tracks->len)) return true;
    const struct spt_track *track = tracks->items[id];
    if (command.kind == spt_command_choose_selected) {
        // a track list (search results) plays the one track, in no tracks context
        evwin_play_one(c, spt_id_track, buf_str(&track->id.id));
    } else if (command.kind == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_track, track, false);
    } else if (command.kind == spt_command_add_selected_item_to_queue) {
        evwin_queue(c, spt_id_track, buf_str(&track->id.id));
    } else {
        return false;
    }
    return true;
}

bool spt_event_artist_list(struct spt_event *c, struct spt_command command, const struct spt_items *artists) {
    size_t id = spt_event_selected(c);
    if (id >= artists->len) return false;
    if (spt_event_navigate(c, command, id, artists->len)) return true;
    const struct spt_artist *artist = artists->items[id];
    if (command.kind == spt_command_choose_selected) {
        spt_event_browse_id(c, spt_context_artist, buf_str(&artist->id.id));
    } else if (command.kind == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_artist, artist, false);
    } else {
        return false;
    }
    return true;
}

bool spt_event_album_list(struct spt_event *c, struct spt_command command, const struct spt_items *albums) {
    size_t id = spt_event_selected(c);
    if (id >= albums->len) return false;
    if (spt_event_navigate(c, command, id, albums->len)) return true;
    const struct spt_album *album = albums->items[id];
    if (command.kind == spt_command_choose_selected) {
        spt_event_browse_id(c, spt_context_album, buf_str(&album->id.id));
    } else if (command.kind == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_album, album, false);
    } else if (command.kind == spt_command_add_selected_item_to_queue) {
        struct spt_client_request r = {.kind = spt_request_add_album_to_queue};
        buf_init(&r.id, c->a);
        buf_put(&r.id, buf_str(&album->id.id));
        spt_event_send(c, &r);
    } else {
        return false;
    }
    return true;
}

// A playlist list's items are folder items (a search's playlists are wrapped as playlists).
bool spt_event_playlist_list(struct spt_event *c, struct spt_command command, const struct spt_items *playlists) {
    size_t id = spt_event_selected(c);
    if (id >= playlists->len) return false;
    if (spt_event_navigate(c, command, id, playlists->len)) return true;
    const struct spt_playlist_folder_item *item = playlists->items[id];
    if (command.kind == spt_command_choose_selected) {
        if (item->playlist.some) {
            spt_event_browse_id(c, spt_context_playlist, buf_str(&item->playlist.value.id.id));
            return true;
        }
        // folders open only in the library page
        struct spt_page *page = spt_ui_current_page(c->ui);
        if (!page->library.some) return false;
        struct spt_library_page *library = &page->library.value.state;
        library->playlist_list.selected = (typeof(library->playlist_list.selected)){true, 0};
        library->focus = spt_library_focus_playlists;
        library->playlist_folder_id = item->folder.value.target_id;
        return true;
    }
    if (command.kind != spt_command_show_actions_on_selected_item) return false;
    if (item->playlist.some) spt_event_show_actions(c, spt_ev_item_playlist, &item->playlist.value, false);
    return true;
}

bool spt_event_show_list(struct spt_event *c, struct spt_command command, const struct spt_items *shows) {
    size_t id = spt_event_selected(c);
    if (id >= shows->len) return false;
    if (spt_event_navigate(c, command, id, shows->len)) return true;
    const struct spt_show *show = shows->items[id];
    if (command.kind == spt_command_choose_selected) {
        spt_event_browse_id(c, spt_context_show, buf_str(&show->id.id));
    } else if (command.kind == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_show, show, false);
    } else {
        return false;
    }
    return true;
}

bool spt_event_episode_list(struct spt_event *c, struct spt_command command, const struct spt_items *episodes) {
    size_t id = spt_event_selected(c);
    if (id >= episodes->len) return false;
    if (spt_event_navigate(c, command, id, episodes->len)) return true;
    const struct spt_episode *episode = episodes->items[id];
    if (command.kind == spt_command_choose_selected) {
        evwin_play_one(c, spt_id_episode, buf_str(&episode->id.id));
    } else if (command.kind == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_episode, episode, false);
    } else if (command.kind == spt_command_add_selected_item_to_queue) {
        evwin_queue(c, spt_id_episode, buf_str(&episode->id.id));
    } else {
        return false;
    }
    return true;
}

// handle_command_for_episode_table_window: a show's episodes play in the show.
static bool evwin_episode_table(struct spt_event *c, struct spt_command command, str show_id,
                                 const struct spt_items *episodes) {
    size_t id = spt_event_selected(c);
    if (id >= episodes->len) return false;
    if (spt_event_navigate(c, command, id, episodes->len)) return true;
    const struct spt_episode *episode = episodes->items[id];
    if (command.kind == spt_command_choose_selected) {
        evwin_set_tracks_id(c, nullptr);
        struct spt_playback_start start = {.offset.some = true};
        spt_context_id_set(&start.context, spt_context_show, show_id, c->a);
        buf_init(&start.offset.value, c->a);
        spt_id_uri(&start.offset.value, spt_id_episode, buf_str(&episode->id.id));
        evwin_play(c, &start);
    } else if (command.kind == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_episode, episode, false);
    } else if (command.kind == spt_command_add_selected_item_to_queue) {
        evwin_queue(c, spt_id_episode, buf_str(&episode->id.id));
    } else {
        return false;
    }
    return true;
}

// --- Track tables -------------------------------------------------------------------------------------

// The selected track of a playlist the user may change: its place among those shown and in the
// playlist.
struct evwin_selection {
    size_t visible, source, source_len;
    const struct spt_track *track;
};

static int evwin_compare_places(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const size_t a = ((const struct spt_track *)x)->place, b = ((const struct spt_track *)y)->place;
    return a < b ? -1 : a > b ? 1 : 0;
}

// Whether the tracks stand as they do in their playlist (not sorted here).
static bool evwin_in_playlist_order(const struct spt_track *tracks, size_t len) {
    for (size_t i = 1; i < len; i++) {
        if (tracks[i].place <= tracks[i - 1].place) return false;
    }
    return true;
}

// handle_playlist_modify_command: moving the track up or down, and its actions with
// DeleteFromPlaylist.
static bool evwin_playlist_modify(struct spt_event *c, const struct evwin_selection *sel, str playlist_id,
                                   struct spt_context *page, struct spt_command command) {
    struct spt_track *tracks = page->tracks.items;
    bool up = command.kind == spt_command_move_playlist_item_up;
    if (up || command.kind == spt_command_move_playlist_item_down) {
        bool moves = up ? sel->source > 0 : sel->source + 1 < sel->source_len;
        if (!moves) return true;
        if (!evwin_in_playlist_order(tracks, sel->source_len)) {
            // where it would go in the playlist can't be seen
            const size_t place = sel->track->place;
            spt_stable_sort(tracks, sel->source_len, sizeof *tracks, evwin_compare_places, nullptr, &c->scratch.base);
            size_t now = 0;
            while (now + 1 < sel->source_len && tracks[now].place != place) now++;
            if (!evwin_search_popup(c)) spt_page_select(spt_ui_current_page(c->ui), now);
            spt_problem_show_for(spt_problem_command,
                                 STR("The songs were sorted, and are in the playlist's order again: now it can be moved"),
                                 10000);
            return true;
        }
        // moved here at once, so the next key moves on from there; the places are the playlist's, which may hold what
        // isn't shown
        const size_t at = sel->source, other = up ? at - 1 : at + 1;
        struct spt_track moving = tracks[at];
        struct spt_client_request r = {.kind = spt_request_reorder_playlist_items};
        buf_init(&r.id, c->a);
        buf_put(&r.id, playlist_id);
        r.insert_index = tracks[other].place;
        r.range_start = moving.place;
        r.page = page->playlist.page;
        spt_event_send(c, &r);
        moving.place = tracks[other].place;
        tracks[at] = tracks[other];
        tracks[at].place = up ? tracks[at].place + 1 : tracks[at].place - 1;
        tracks[other] = moving;
        size_t to = up ? sel->visible - 1 : sel->visible + 1;
        if (!evwin_search_popup(c)) spt_page_select(spt_ui_current_page(c->ui), to);
        return true;
    }
    if (command.kind == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_track, sel->track, true);
        return true;
    }
    return false;
}

static bool evwin_modifiable(struct spt_event *c, str playlist_id) {
    const struct spt_user_data *data = &c->s->data.user_data;
    for (size_t i = 0; i < data->playlists.len; i++) {
        const struct spt_playlist_folder_item *item = &data->playlists.items[i];
        if (item->playlist.some && str_eq(buf_str(&item->playlist.value.id.id), playlist_id) &&
            spt_playlist_item_modifiable(data, item)) {
            return true;
        }
    }
    return false;
}

// PlayRandom and ChooseSelected: the tracks play from uri, in the context (or, for none and a
// tracks context, as a list of their URIs).
static void evwin_play_tracks(struct spt_event *c, const struct spt_context_id *context,
                               const struct spt_track *const *tracks, size_t len, str uri) {
    bool tracks_context = context != nullptr && context->tracks.some;
    evwin_set_tracks_id(c, tracks_context ? context : nullptr);
    struct spt_playback_start base = {0};
    if (context == nullptr || tracks_context) {
        base.is_uris = true;
        for (size_t i = 0; i < len; i++) {
            struct buf *u = DECL_PUSH(base.uris, c->a);
            buf_init(u, c->a);
            spt_id_uri(u, spt_id_track, buf_str(&tracks[i]->id.id));
        }
    } else {
        if (context->show.some) fault("a show's context is played by its episode table");
        spt_context_id_copy(&base.context, context, c->a);
    }
    struct spt_playback_start start = {0};
    spt_playback_start_at(&base, uri, c->s->configs->app.tracks_playback_limit, &start, c->a);
    decl_drop(&spt_playback_start_decl, &base);
    evwin_play(c, &start);
}

static struct spt_context *evwin_context(struct spt_event *c, const struct spt_context_id *id);

// handle_command_for_track_table_window: tracks is the table's whole list, filtered here by the
// search popup's query.
STATUS static enum status evwin_track_table(struct spt_event *c, struct spt_command command,
                                            const struct spt_context_id *context, const struct spt_track *const *tracks,
                                            size_t len, bool *handled, struct error *err) {
    *handled = false;
    size_t id = spt_event_selected(c);
    struct spt_items filtered;
    spt_items_filtered_refs(c, spt_ev_item_track, (const void *const *)tracks, len, &filtered);
    if (id >= filtered.len) return status_ok;
    const struct spt_track *selected = filtered.items[id];
    size_t source = 0;
    while (source < len && tracks[source] != selected) source++;

    if (context != nullptr && context->playlist.some) {
        str playlist_id = buf_str(&context->playlist.value.id);
        struct evwin_selection sel = {.visible = id, .source = source, .source_len = len, .track = selected};
        struct spt_context *page = evwin_context(c, context);
        if (page != nullptr && page->kind == spt_context_playlist && page->tracks.len == len &&
            evwin_modifiable(c, playlist_id) && evwin_playlist_modify(c, &sel, playlist_id, page, command)) {
            *handled = true;
            return status_ok;
        }
    }
    if (spt_event_navigate(c, command, id, filtered.len)) {
        *handled = true;
        return status_ok;
    }

    enum spt_command_kind k = command.kind;
    if (k == spt_command_play_random || k == spt_command_choose_selected) {
        const struct spt_track *playing = selected;
        if (k == spt_command_play_random) {
            uint64_t random = 0;
            if (platform_random(&random, sizeof random, err) != status_ok) return status_failed;
            playing = tracks[random % len];
        }
        struct buf uri;
        buf_init(&uri, &c->scratch.base);
        spt_id_uri(&uri, spt_id_track, buf_str(&playing->id.id));
        evwin_play_tracks(c, context, tracks, len, buf_str(&uri));
    } else if (k == spt_command_show_actions_on_selected_item) {
        spt_event_show_actions(c, spt_ev_item_track, selected, false);
    } else if (k == spt_command_add_selected_item_to_queue) {
        evwin_queue(c, spt_id_track, buf_str(&selected->id.id));
    } else if (k == spt_command_jump_to_highlight_track_in_context) {
        spt_ui_close_popup(c->ui);
        // the selection moves to the track, and the table scrolls it to the top
        struct spt_page *page = spt_ui_current_page(c->ui);
        spt_page_select(page, source);
        struct spt_window w = spt_page_focus_window(page);
        if (w.table == nullptr) fault("a track table's window is a table");
        w.table->offset = source;
    } else {
        return status_ok;
    }
    *handled = true;
    return status_ok;
}

// --- The focused context window -----------------------------------------------------------------------

// The context page's cached context, or nullptr.
static struct spt_context *evwin_context(struct spt_event *c, const struct spt_context_id *id) {
    struct buf uri;
    buf_init(&uri, &c->scratch.base);
    spt_context_id_uri(&uri, id);
    return spt_cache_get(&c->s->data.caches.context, buf_str(&uri), c->now_ms);
}

// The artist page's focus, false when the page has no artist window state.
static bool evwin_artist_focus(struct spt_event *c, enum spt_artist_focus *focus) {
    struct spt_context_variant *page = &spt_ui_current_page(c->ui)->context.value;
    if (!page->state.some || !page->state.value.artist.some) return false;
    *focus = page->state.value.artist.value.focus;
    return true;
}

// The artist's liked tracks, as pointers.
static size_t evwin_liked(struct spt_event *c, const struct spt_artist *artist, const struct spt_track ***out) {
    return spt_user_data_liked_by_artist(&c->s->data.user_data, buf_str(&artist->id.id), out, &c->scratch.base);
}

enum status spt_event_focused_context_action(struct spt_event *c, enum spt_action action, bool *handled,
                                             struct error *err) {
    *handled = false;
    struct spt_page *page = spt_ui_current_page(c->ui);
    if (!page->context.some || !page->context.value.id.some) return status_ok;
    const struct spt_context *ctx = evwin_context(c, &page->context.value.id.value);
    if (ctx == nullptr) return status_ok;
    struct spt_items items;
    switch (ctx->kind) {
    case spt_context_artist: {
        enum spt_artist_focus focus;
        if (!evwin_artist_focus(c, &focus)) return status_ok;
        switch (focus) {
        case spt_artist_focus_albums:
            spt_items_filtered(c, spt_ev_item_album, ctx->albums.items, sizeof *ctx->albums.items, ctx->albums.len,
                               &items);
            break;
        case spt_artist_focus_related_artists:
            spt_items_filtered(c, spt_ev_item_artist, ctx->related_artists.items, sizeof *ctx->related_artists.items,
                               ctx->related_artists.len, &items);
            break;
        case spt_artist_focus_top_tracks:
            spt_items_filtered(c, spt_ev_item_track, ctx->tracks.items, sizeof *ctx->tracks.items, ctx->tracks.len,
                               &items);
            break;
        case spt_artist_focus_liked_songs: {
            const struct spt_track **liked = nullptr;
            size_t n = evwin_liked(c, &ctx->artist, &liked);
            spt_items_filtered_refs(c, spt_ev_item_track, (const void *const *)liked, n, &items);
            break;
        }
        }
        break;
    }
    case spt_context_album:
    case spt_context_tracks:
    case spt_context_playlist:
        spt_items_filtered(c, spt_ev_item_track, ctx->tracks.items, sizeof *ctx->tracks.items, ctx->tracks.len,
                           &items);
        break;
    case spt_context_show:
        spt_items_filtered(c, spt_ev_item_episode, ctx->episodes.items, sizeof *ctx->episodes.items,
                           ctx->episodes.len, &items);
        break;
    }
    return spt_event_action_on_selected(c, action, &items, handled, err);
}

static int evwin_compare_tracks(const void *x, const void *y, void *ctx) {
    return spt_track_compare(*(const enum spt_track_order *)ctx, x, y);
}

// The sort commands' orders; false for any other command.
static bool evwin_sort_order(struct spt_command command, enum spt_track_order *order) {
    static const struct {
        enum spt_command_kind command;
        enum spt_track_order order;
    } evwin_sorts[] = {
        {spt_command_sort_track_by_title, spt_track_order_track_name},
        {spt_command_sort_track_by_album, spt_track_order_album},
        {spt_command_sort_track_by_artists, spt_track_order_artists},
        {spt_command_sort_track_by_added_date, spt_track_order_added_at},
        {spt_command_sort_track_by_duration, spt_track_order_duration},
    };
    for (size_t i = 0; i < sizeof evwin_sorts / sizeof *evwin_sorts; i++) {
        if (evwin_sorts[i].command == command.kind) {
            *order = evwin_sorts[i].order;
            return true;
        }
    }
    return false;
}

enum status spt_event_focused_context_command(struct spt_event *c, struct spt_command command, bool *handled,
                                              struct error *err) {
    *handled = false;
    struct spt_page *page = spt_ui_current_page(c->ui);
    if (!page->context.some) {
        error_set(err, "expect a context page");
        return status_failed;
    }
    if (!page->context.value.id.some) return status_ok;
    const struct spt_context_id *id = &page->context.value.id.value;

    // the sort commands change the context's tracks
    enum spt_track_order order;
    bool sorts = evwin_sort_order(command, &order);
    if (sorts || command.kind == spt_command_reverse_track_order) {
        size_t len = 0;
        struct spt_track *tracks = spt_app_data_context_tracks(&c->s->data, id, &len, c->now_ms);
        if (tracks != nullptr && sorts) {
            spt_stable_sort(tracks, len, sizeof *tracks, evwin_compare_tracks, &order, &c->scratch.base);
        } else if (tracks != nullptr) {
            for (size_t i = 0; i < len / 2; i++) {
                struct spt_track t = tracks[i];
                tracks[i] = tracks[len - 1 - i];
                tracks[len - 1 - i] = t;
            }
        }
        *handled = true;
        return status_ok;
    }

    const struct spt_context *ctx = evwin_context(c, id);
    if (ctx == nullptr) return status_ok;
    struct spt_items items;
    switch (ctx->kind) {
    case spt_context_artist: {
        enum spt_artist_focus focus;
        if (!evwin_artist_focus(c, &focus)) {
            error_set(err, "expect an arist context page with a state");
            return status_failed;
        }
        switch (focus) {
        case spt_artist_focus_albums:
            spt_items_filtered(c, spt_ev_item_album, ctx->albums.items, sizeof *ctx->albums.items, ctx->albums.len,
                               &items);
            *handled = spt_event_album_list(c, command, &items);
            return status_ok;
        case spt_artist_focus_related_artists:
            spt_items_filtered(c, spt_ev_item_artist, ctx->related_artists.items, sizeof *ctx->related_artists.items,
                               ctx->related_artists.len, &items);
            *handled = spt_event_artist_list(c, command, &items);
            return status_ok;
        case spt_artist_focus_top_tracks:
            spt_items_all(c, spt_ev_item_track, ctx->tracks.items, sizeof *ctx->tracks.items, ctx->tracks.len,
                          &items);
            return evwin_track_table(c, command, nullptr, (const struct spt_track *const *)items.items, items.len,
                                      handled, err);
        case spt_artist_focus_liked_songs: {
            const struct spt_track **liked = nullptr;
            size_t n = evwin_liked(c, &ctx->artist, &liked);
            return evwin_track_table(c, command, nullptr, liked, n, handled, err);
        }
        }
        return status_ok;
    }
    case spt_context_album:
    case spt_context_playlist:
    case spt_context_tracks:
        spt_items_all(c, spt_ev_item_track, ctx->tracks.items, sizeof *ctx->tracks.items, ctx->tracks.len, &items);
        return evwin_track_table(c, command, id, (const struct spt_track *const *)items.items, items.len, handled,
                                  err);
    case spt_context_show:
        spt_items_filtered(c, spt_ev_item_episode, ctx->episodes.items, sizeof *ctx->episodes.items,
                           ctx->episodes.len, &items);
        *handled = evwin_episode_table(c, command, buf_str(&ctx->show.id.id), &items);
        return status_ok;
    }
    return status_ok;
}

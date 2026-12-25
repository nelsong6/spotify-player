// The terminal's events (event/mod.rs, clipboard.rs): the event loop's step, the key sequence and
// count prefix, the mouse, the global commands and actions, and an action on an item.
#include "events.h"
#include "base/utf8.h"

#include <string.h>

#include "events_internal.h"
#include "platform/clipboard.h"
#include "platform/process.h"
#include "problem.h"
#include "spotify_player.h"
#include "utils.h"

// --- Requests ------------------------------------------------------------------------------------------

void spt_event_send(struct spt_event *c, struct spt_client_request *r) {
    c->e->hooks.send(c->e->hooks.ctx, r);
}

void spt_event_send_player(struct spt_event *c, struct spt_player_request *p) {
    // a seek in the next song doesn't count from this one's place
    if (p->kind == spt_player_next || p->kind == spt_player_previous || p->kind == spt_player_start_playback) {
        c->s->player.seek = (struct spt_player_wish){0};
    }
    struct spt_client_request r = {.kind = spt_request_player, .player = {true, *p}};
    *p = (struct spt_player_request){0};
    spt_event_send(c, &r);
}

static void events_send_kind(struct spt_event *c, enum spt_client_request_kind kind) {
    struct spt_client_request r = {.kind = kind};
    spt_event_send(c, &r);
}

static void events_buf(struct buf *b, str s, struct allocator *a) {
    buf_init(b, a);
    buf_put(b, s);
}

void spt_event_copy(const struct decl_type *type, const void *from, void *to, struct allocator *a) {
    struct buf json;
    buf_init(&json, a);
    decl_json_write(type, from, decl_json_compact, &json);
    struct error err;
    if (decl_json_read(type, buf_str(&json), to, a, &err) != status_ok) fault("a value didn't copy: %s", err.text);
    buf_drop(&json);
}

// The client and the desktop's clipboard.
static void events_client_send(void *ctx, struct spt_client_request *r) {
    spt_client_send(ctx, r);
}

STATUS static enum status events_clipboard_copy(void *ctx, str text, struct error *err) {
    (void)ctx;
    return platform_clipboard_set_text(text, err);
}

STATUS static enum status events_clipboard_paste(void *ctx, struct buf *out, struct error *err) {
    (void)ctx;
    return platform_clipboard_get_text(out, err);
}

struct spt_events_hooks spt_events_client_hooks(struct spt_client *c) {
    return (struct spt_events_hooks){.send = events_client_send,
                                     .copy = events_clipboard_copy,
                                     .paste = events_clipboard_paste,
                                     .ctx = c};
}

// --- Pages and popups ------------------------------------------------------------------------------------

struct spt_popup *spt_event_new_popup(struct spt_event *c) {
    spt_ui_close_popup(c->ui);
    c->ui->screen.popup.some = true;
    return &c->ui->screen.popup.value;
}

void spt_event_browse(struct spt_event *c, const struct spt_context_id *id) {
    struct spt_page page;
    spt_page_new_context(&page, true, id, c->a);
    spt_ui_new_page(c->ui, &page);
}

void spt_event_browse_id(struct spt_event *c, enum spt_context_kind kind, str id) {
    struct spt_context_id context = {0};
    spt_context_id_set(&context, kind, id, c->a);
    spt_event_browse(c, &context);
    decl_drop(&spt_context_id_decl, &context);
}

size_t spt_event_selected(struct spt_event *c) {
    size_t id = 0;
    if (!spt_page_selected(spt_ui_current_page(c->ui), &id)) return 0;
    return id;
}

// A context page browsing the tracks id, and its tracks asked for.
static void events_tracks_page(struct spt_event *c, str uri, str kind) {
    struct spt_context_id id = {0};
    spt_context_id_set_tracks(&id, uri, kind, c->a);
    spt_event_browse(c, &id);
    struct spt_client_request r = {.kind = spt_request_get_context, .context = {true, id}};
    spt_event_send(c, &r);
}

// handle_go_to_radio: the radio's page, its tracks asked for.
static void events_go_to_radio(struct spt_event *c, enum spt_id_type type, str id, str name) {
    struct buf uri, kind;
    buf_init(&uri, c->a);
    buf_init(&kind, c->a);
    buf_put(&uri, STR("radio:"));
    spt_id_uri(&uri, type, id);
    buf_format(&kind, "%.*s Radio", (int)name.len, name.ptr);
    events_tracks_page(c, buf_str(&uri), buf_str(&kind));
    buf_drop(&uri);
    buf_drop(&kind);
}

void spt_event_go_to_artist(struct spt_event *c, const struct spt_artist *artists, size_t count) {
    if (count == 1) {
        spt_event_browse_id(c, spt_context_artist, buf_str(&artists[0].id.id));
        return;
    }
    struct spt_popup *p = spt_event_new_popup(c);
    p->artist_list.some = true;
    p->artist_list.value.t.action = spt_artist_popup_browse;
    for (size_t i = 0; i < count; i++) {
        spt_event_copy(&spt_artist_decl, &artists[i], DECL_PUSH(p->artist_list.value.t.artists, c->a), c->a);
    }
}

// handle_show_actions_on_artist: the artist's actions, or a list to choose one from.
static void events_artist_actions(struct spt_event *c, const struct spt_artist *artists, size_t count) {
    if (count == 1) {
        spt_event_show_actions(c, spt_ev_item_artist, &artists[0], false);
        return;
    }
    struct spt_popup *p = spt_event_new_popup(c);
    p->artist_list.some = true;
    p->artist_list.value.t.action = spt_artist_popup_show_actions;
    for (size_t i = 0; i < count; i++) {
        spt_event_copy(&spt_artist_decl, &artists[i], DECL_PUSH(p->artist_list.value.t.artists, c->a), c->a);
    }
}

// The playlist list popup, adding the track or episode (uri_type) id to the chosen playlist.
static void events_add_to_playlist(struct spt_event *c, enum spt_id_type type, str id) {
    events_send_kind(c, spt_request_get_user_playlists);
    struct spt_popup *p = spt_event_new_popup(c);
    p->user_playlist_list.some = true;
    struct spt_playlist_popup_action *action = &p->user_playlist_list.value.t.action;
    if (type == spt_id_track) {
        action->add_track.some = true;
        events_buf(&action->add_track.value.track_id.id, id, c->a);
        buf_init(&action->add_track.value.search_query, c->a);
    } else {
        action->add_episode.some = true;
        events_buf(&action->add_episode.value.episode_id.id, id, c->a);
        buf_init(&action->add_episode.value.search_query, c->a);
    }
}

static void events_confirm(struct spt_event *c, struct spt_confirm_popup *confirm) {
    struct spt_popup *p = spt_event_new_popup(c);
    p->confirm_action.some = true;
    p->confirm_action.value = *confirm;
}

// The confirmation before deleting the item (of the kind and id) from the library.
static void events_confirm_delete(struct spt_event *c, enum spt_ev_item_kind kind, str id, str name) {
    struct spt_confirm_popup confirm = {.action.delete_from_library.some = true};
    buf_init(&confirm.message, c->a);
    buf_format(&confirm.message, "Delete %.*s from your library?", (int)name.len, name.ptr);
    struct spt_item_id *item = &confirm.action.delete_from_library.value;
    switch (kind) {
    case spt_ev_item_album:
        item->album.some = true;
        events_buf(&item->album.value.id, id, c->a);
        break;
    case spt_ev_item_playlist:
        item->playlist.some = true;
        events_buf(&item->playlist.value.id, id, c->a);
        break;
    case spt_ev_item_show:
        item->show.some = true;
        events_buf(&item->show.value.id, id, c->a);
        break;
    case spt_ev_item_track:
    case spt_ev_item_artist:
    case spt_ev_item_episode:
    case spt_ev_item_folder_item:
    case spt_ev_item_category: fault("no confirmation deletes this item from the library");
    }
    events_confirm(c, &confirm);
}

// --- Actions on an item (handle_action_in_context) ----------------------------------------------------

// Puts https://open.spotify.com/<type>/<id> on the clipboard, and closes the popup.
STATUS static enum status events_copy_link(struct spt_event *c, enum spt_id_type type, str id, struct error *err) {
    str word = spt_id_type_word(type);
    struct buf url;
    buf_init(&url, c->a);
    buf_format(&url, "https://open.spotify.com/%.*s/%.*s", (int)word.len, word.ptr, (int)id.len, id.ptr);
    enum status result = c->e->hooks.copy(c->e->hooks.ctx, buf_str(&url), err);
    buf_drop(&url);
    if (result != status_ok) return result;
    spt_ui_close_popup(c->ui);
    return status_ok;
}

static void events_queue_playable(struct spt_event *c, enum spt_id_type type, str id) {
    struct spt_client_request r = {.kind = spt_request_add_playable_to_queue};
    buf_init(&r.uri, c->a);
    spt_id_uri(&r.uri, type, id);
    spt_event_send(c, &r);
}

static void events_queue_album(struct spt_event *c, str id) {
    struct spt_client_request r = {.kind = spt_request_add_album_to_queue};
    events_buf(&r.id, id, c->a);
    spt_event_send(c, &r);
}

// AddToLibrary with the item: a copy of it, in its field of a context of its kind.
static void events_save(struct spt_event *c, enum spt_ev_item_kind kind, const void *item) {
    struct spt_client_request r = {.kind = spt_request_add_to_library, .item.some = true};
    struct spt_context *ctx = &r.item.value;
    switch (kind) {
    case spt_ev_item_track:
        ctx->kind = spt_context_tracks;
        spt_event_copy(&spt_track_decl, item, DECL_PUSH(ctx->tracks, c->a), c->a);
        break;
    case spt_ev_item_album:
        ctx->kind = spt_context_album;
        spt_event_copy(&spt_album_decl, item, &ctx->album, c->a);
        break;
    case spt_ev_item_artist:
        ctx->kind = spt_context_artist;
        spt_event_copy(&spt_artist_decl, item, &ctx->artist, c->a);
        break;
    case spt_ev_item_playlist:
        ctx->kind = spt_context_playlist;
        spt_event_copy(&spt_playlist_decl, item, &ctx->playlist, c->a);
        break;
    case spt_ev_item_show:
        ctx->kind = spt_context_show;
        spt_event_copy(&spt_show_decl, item, &ctx->show, c->a);
        break;
    case spt_ev_item_episode:
    case spt_ev_item_folder_item:
    case spt_ev_item_category: fault("this item isn't saved to the library");
    }
    spt_event_send(c, &r);
    spt_ui_close_popup(c->ui);
}

// DeleteFromLibrary with a track or artist id.
static void events_unsave(struct spt_event *c, enum spt_ev_item_kind kind, str id) {
    struct spt_client_request r = {.kind = spt_request_delete_from_library, .item_id.some = true};
    if (kind == spt_ev_item_track) {
        r.item_id.value.track.some = true;
        events_buf(&r.item_id.value.track.value.id, id, c->a);
    } else {
        r.item_id.value.artist.some = true;
        events_buf(&r.item_id.value.artist.value.id, id, c->a);
    }
    spt_event_send(c, &r);
    spt_ui_close_popup(c->ui);
}

STATUS static enum status events_track_action(struct spt_event *c, enum spt_action action,
                                              const struct spt_track *track, bool *handled, struct error *err) {
    str id = buf_str(&track->id.id);
    *handled = true;
    switch (action) {
    case spt_action_go_to_album:
        if (!track->album.some) {
            *handled = false;
            return status_ok;
        }
        spt_event_browse_id(c, spt_context_album, buf_str(&track->album.value.id.id));
        return status_ok;
    case spt_action_go_to_artist: spt_event_go_to_artist(c, track->artists.items, track->artists.len); return status_ok;
    case spt_action_add_to_queue:
        events_queue_playable(c, spt_id_track, id);
        spt_ui_close_popup(c->ui);
        return status_ok;
    case spt_action_copy_link: return events_copy_link(c, spt_id_track, id, err);
    case spt_action_add_to_playlist: events_add_to_playlist(c, spt_id_track, id); return status_ok;
    case spt_action_toggle_liked:
        if (spt_user_data_is_liked(&c->s->data.user_data, track)) {
            events_unsave(c, spt_ev_item_track, id);
        } else {
            events_save(c, spt_ev_item_track, track);
        }
        return status_ok;
    case spt_action_add_to_liked: events_save(c, spt_ev_item_track, track); return status_ok;
    case spt_action_delete_from_liked: events_unsave(c, spt_ev_item_track, id); return status_ok;
    case spt_action_go_to_radio: events_go_to_radio(c, spt_id_track, id, buf_str(&track->name)); return status_ok;
    case spt_action_show_actions_on_artist:
        events_artist_actions(c, track->artists.items, track->artists.len);
        return status_ok;
    case spt_action_show_actions_on_album:
        if (!track->album.some) {
            *handled = false;
            return status_ok;
        }
        spt_event_show_actions(c, spt_ev_item_album, &track->album.value, false);
        return status_ok;
    case spt_action_delete_from_playlist: {
        struct spt_page *page = spt_ui_current_page(c->ui);
        if (page->context.some && page->context.value.id.some && page->context.value.id.value.playlist.some) {
            struct spt_confirm_popup confirm = {.action.delete_track_from_playlist.some = true};
            buf_init(&confirm.message, c->a);
            buf_format(&confirm.message, "Delete %.*s from this playlist?", (int)track->name.len, track->name.ptr);
            struct spt_delete_track *d = &confirm.action.delete_track_from_playlist.value;
            events_buf(&d->playlist_id.id, buf_str(&page->context.value.id.value.playlist.value.id), c->a);
            events_buf(&d->track_id.id, id, c->a);
            events_confirm(c, &confirm);
        }
        return status_ok;
    }
    case spt_action_go_to_random_song_radio:
    case spt_action_go_to_show:
    case spt_action_add_to_library:
    case spt_action_delete_from_library:
    case spt_action_show_actions_on_show:
    case spt_action_follow:
    case spt_action_unfollow: *handled = false; return status_ok;
    }
}

STATUS static enum status events_album_action(struct spt_event *c, enum spt_action action,
                                              const struct spt_album *album, bool *handled, struct error *err) {
    str id = buf_str(&album->id.id);
    *handled = true;
    switch (action) {
    case spt_action_go_to_artist: spt_event_go_to_artist(c, album->artists.items, album->artists.len); return status_ok;
    case spt_action_go_to_radio: events_go_to_radio(c, spt_id_album, id, buf_str(&album->name)); return status_ok;
    case spt_action_show_actions_on_artist:
        events_artist_actions(c, album->artists.items, album->artists.len);
        return status_ok;
    case spt_action_add_to_library: events_save(c, spt_ev_item_album, album); return status_ok;
    case spt_action_delete_from_library:
        events_confirm_delete(c, spt_ev_item_album, id, buf_str(&album->name));
        return status_ok;
    case spt_action_copy_link: return events_copy_link(c, spt_id_album, id, err);
    case spt_action_add_to_queue:
        events_queue_album(c, id);
        spt_ui_close_popup(c->ui);
        return status_ok;
    case spt_action_go_to_album:
    case spt_action_go_to_random_song_radio:
    case spt_action_go_to_show:
    case spt_action_add_to_playlist:
    case spt_action_add_to_liked:
    case spt_action_delete_from_liked:
    case spt_action_delete_from_playlist:
    case spt_action_show_actions_on_album:
    case spt_action_show_actions_on_show:
    case spt_action_toggle_liked:
    case spt_action_follow:
    case spt_action_unfollow: *handled = false; return status_ok;
    }
}

STATUS static enum status events_artist_action(struct spt_event *c, enum spt_action action,
                                               const struct spt_artist *artist, bool *handled, struct error *err) {
    str id = buf_str(&artist->id.id);
    *handled = true;
    switch (action) {
    case spt_action_follow: events_save(c, spt_ev_item_artist, artist); return status_ok;
    case spt_action_unfollow: events_unsave(c, spt_ev_item_artist, id); return status_ok;
    case spt_action_copy_link: return events_copy_link(c, spt_id_artist, id, err);
    case spt_action_go_to_radio: events_go_to_radio(c, spt_id_artist, id, buf_str(&artist->name)); return status_ok;
    case spt_action_go_to_artist:
    case spt_action_go_to_album:
    case spt_action_go_to_random_song_radio:
    case spt_action_go_to_show:
    case spt_action_add_to_library:
    case spt_action_add_to_playlist:
    case spt_action_add_to_queue:
    case spt_action_add_to_liked:
    case spt_action_delete_from_liked:
    case spt_action_delete_from_library:
    case spt_action_delete_from_playlist:
    case spt_action_show_actions_on_album:
    case spt_action_show_actions_on_artist:
    case spt_action_show_actions_on_show:
    case spt_action_toggle_liked: *handled = false; return status_ok;
    }
}

STATUS static enum status events_playlist_action(struct spt_event *c, enum spt_action action,
                                                 const struct spt_playlist *playlist, bool *handled,
                                                 struct error *err) {
    str id = buf_str(&playlist->id.id);
    *handled = true;
    switch (action) {
    case spt_action_add_to_library: events_save(c, spt_ev_item_playlist, playlist); return status_ok;
    case spt_action_go_to_radio:
        events_go_to_radio(c, spt_id_playlist, id, buf_str(&playlist->name));
        return status_ok;
    case spt_action_go_to_random_song_radio: {
        struct spt_client_request r = {.kind = spt_request_start_random_track_radio};
        events_buf(&r.id, id, c->a);
        spt_event_send(c, &r);
        spt_ui_close_popup(c->ui);
        return status_ok;
    }
    case spt_action_copy_link: return events_copy_link(c, spt_id_playlist, id, err);
    case spt_action_delete_from_library:
        events_confirm_delete(c, spt_ev_item_playlist, id, buf_str(&playlist->name));
        return status_ok;
    case spt_action_go_to_artist:
    case spt_action_go_to_album:
    case spt_action_go_to_show:
    case spt_action_add_to_playlist:
    case spt_action_add_to_queue:
    case spt_action_add_to_liked:
    case spt_action_delete_from_liked:
    case spt_action_delete_from_playlist:
    case spt_action_show_actions_on_album:
    case spt_action_show_actions_on_artist:
    case spt_action_show_actions_on_show:
    case spt_action_toggle_liked:
    case spt_action_follow:
    case spt_action_unfollow: *handled = false; return status_ok;
    }
}

STATUS static enum status events_show_action(struct spt_event *c, enum spt_action action, const struct spt_show *show,
                                             bool *handled, struct error *err) {
    str id = buf_str(&show->id.id);
    *handled = true;
    switch (action) {
    case spt_action_copy_link: return events_copy_link(c, spt_id_show, id, err);
    case spt_action_add_to_library: events_save(c, spt_ev_item_show, show); return status_ok;
    case spt_action_delete_from_library:
        events_confirm_delete(c, spt_ev_item_show, id, buf_str(&show->name));
        return status_ok;
    case spt_action_go_to_artist:
    case spt_action_go_to_album:
    case spt_action_go_to_radio:
    case spt_action_go_to_random_song_radio:
    case spt_action_go_to_show:
    case spt_action_add_to_playlist:
    case spt_action_add_to_queue:
    case spt_action_add_to_liked:
    case spt_action_delete_from_liked:
    case spt_action_delete_from_playlist:
    case spt_action_show_actions_on_album:
    case spt_action_show_actions_on_artist:
    case spt_action_show_actions_on_show:
    case spt_action_toggle_liked:
    case spt_action_follow:
    case spt_action_unfollow: *handled = false; return status_ok;
    }
}

STATUS static enum status events_episode_action(struct spt_event *c, enum spt_action action,
                                                const struct spt_episode *episode, bool *handled, struct error *err) {
    str id = buf_str(&episode->id.id);
    *handled = true;
    switch (action) {
    case spt_action_go_to_show:
        if (!episode->show.some) {
            *handled = false;
            return status_ok;
        }
        spt_event_browse_id(c, spt_context_show, buf_str(&episode->show.value.id.id));
        return status_ok;
    case spt_action_add_to_queue:
        events_queue_playable(c, spt_id_episode, id);
        spt_ui_close_popup(c->ui);
        return status_ok;
    case spt_action_copy_link: return events_copy_link(c, spt_id_episode, id, err);
    case spt_action_add_to_playlist: events_add_to_playlist(c, spt_id_episode, id); return status_ok;
    case spt_action_show_actions_on_show:
        if (!episode->show.some) {
            *handled = false;
            return status_ok;
        }
        spt_event_show_actions(c, spt_ev_item_show, &episode->show.value, false);
        return status_ok;
    case spt_action_go_to_artist:
    case spt_action_go_to_album:
    case spt_action_go_to_radio:
    case spt_action_go_to_random_song_radio:
    case spt_action_add_to_library:
    case spt_action_add_to_liked:
    case spt_action_delete_from_liked:
    case spt_action_delete_from_library:
    case spt_action_delete_from_playlist:
    case spt_action_show_actions_on_album:
    case spt_action_show_actions_on_artist:
    case spt_action_toggle_liked:
    case spt_action_follow:
    case spt_action_unfollow: *handled = false; return status_ok;
    }
}

enum status spt_event_action(struct spt_event *c, enum spt_action action, enum spt_ev_item_kind kind, const void *item,
                             bool *handled, struct error *err) {
    switch (kind) {
    case spt_ev_item_track: return events_track_action(c, action, item, handled, err);
    case spt_ev_item_album: return events_album_action(c, action, item, handled, err);
    case spt_ev_item_artist: return events_artist_action(c, action, item, handled, err);
    case spt_ev_item_playlist: return events_playlist_action(c, action, item, handled, err);
    case spt_ev_item_show: return events_show_action(c, action, item, handled, err);
    case spt_ev_item_episode: return events_episode_action(c, action, item, handled, err);
    case spt_ev_item_folder_item: {
        const struct spt_playlist_folder_item *folder_item = item;
        if (folder_item->playlist.some) {
            return events_playlist_action(c, action, &folder_item->playlist.value, handled, err);
        }
        // a folder has no actions yet, as in the Rust
        *handled = false;
        return status_ok;
    }
    case spt_ev_item_category: break;
    }
    *handled = false;
    return status_ok;
}

// --- The global commands and actions -----------------------------------------------------------------

// What plays now, when it's a track or an episode (an unknown one counts as nothing).
static const struct spt_playable *events_playing(struct spt_event *c) {
    const struct spt_playable *p = spt_player_currently_playing(&c->s->player);
    if (p == nullptr || p->kind == spt_playable_unknown) return nullptr;
    return p;
}

// handle_global_action: an action on what plays now, for a keymap targeting it.
STATUS enum status spt_event_global_action(struct spt_event *c, enum spt_action action,
                                               enum spt_action_target target, bool *handled, struct error *err) {
    *handled = false;
    if (target != spt_action_target_playing_track) return status_ok;
    const struct spt_playable *p = events_playing(c);
    if (p == nullptr) return status_ok;
    if (p->kind == spt_playable_track) return spt_event_action(c, action, spt_ev_item_track, &p->track, handled, err);
    return spt_event_action(c, action, spt_ev_item_episode, &p->episode, handled, err);
}

// Asks for value: with a request of its own, or with the one that waits for its turn still.
static void events_wish(struct spt_event *c, struct spt_player_wish *wish, enum spt_player_request_kind kind,
                        int64_t value) {
    const bool sent = wish->waiting;
    *wish = (struct spt_player_wish){.some = true, .waiting = true, .value = value};
    if (sent) return;
    struct spt_player_request p = {.kind = kind};
    if (kind == spt_player_volume) p.volume = (uint8_t)value;
    else p.seek_ms = value;
    spt_event_send_player(c, &p);
}

static void events_volume(struct spt_event *c, int32_t offset) {
    struct spt_player_state *player = &c->s->player;
    if (!player->has_buffered || !player->buffered.has_volume) return;
    const bool wished = spt_player_wish_holds(&player->volume, c->now_ms);
    const int64_t volume = (wished ? player->volume.value : (int64_t)player->buffered.volume) + offset;
    events_wish(c, &player->volume, spt_player_volume, volume > 100 ? 100 : volume < 0 ? 0 : volume);
}

// SeekForward and SeekBackward: by the command's seconds (the app's seek_duration_secs when it
// gives none), count times.
static void events_seek(struct spt_event *c, struct spt_command command, bool forward) {
    struct spt_player_state *player = &c->s->player;
    uint16_t repeats = c->ui->has_count ? (uint16_t)c->ui->count_prefix : 1;
    int64_t progress = 0;
    if (!spt_player_progress_ms(player, c->now_ms, &progress)) return;
    const struct spt_player_wish *sought = &player->seek;
    if (spt_player_wish_holds(sought, c->now_ms)) {
        const bool plays = sought->over_ms != 0 && c->now_ms > sought->over_ms && spt_player_is_playing(player);
        progress = sought->value + (plays ? (int64_t)(c->now_ms - sought->over_ms) : 0);
    }
    uint16_t secs = command.has_duration ? command.duration : c->s->configs->app.seek_duration_secs;
    secs = (uint16_t)((uint32_t)secs * repeats);
    int64_t by = (int64_t)secs * 1000;
    const int64_t at = forward ? progress + by : progress - by;
    events_wish(c, &player->seek, spt_player_seek, at < 0 ? 0 : at);
}

static void events_new_page(struct spt_event *c, struct spt_page *page) {
    spt_ui_new_page(c->ui, page);
}

static void events_previous_page(struct spt_event *c) {
    struct spt_ui_state *ui = c->ui;
    if (ui->screen.history.len <= 1) return;
    decl_drop(&spt_page_decl, &ui->screen.history.items[ui->screen.history.len - 1]);
    ui->screen.history.len--;
    spt_ui_close_popup(ui);
}

// The link's type and id: regex https://open.spotify.com/(?P<type>.*?)/(?P<id>[[:alnum:]]*).* found
// anywhere in the text.
static bool events_spotify_link(str text, str *type, str *id) {
    static const char prefix[] = "https://open.spotify.com/";
    size_t prefix_len = sizeof prefix - 1;
    for (size_t start = 0; start + prefix_len <= text.len; start++) {
        bool at = true;
        for (size_t k = 0; k < prefix_len && at; k++) {
            char ch = text.ptr[start + k];
            // the dots match any character but a newline
            at = prefix[k] == '.' ? ch != '\n' : ch == prefix[k];
        }
        if (!at) continue;
        size_t type_start = start + prefix_len, type_end = type_start;
        while (type_end < text.len && text.ptr[type_end] != '/' && text.ptr[type_end] != '\n') type_end++;
        if (type_end == text.len || text.ptr[type_end] != '/') continue;
        size_t id_start = type_end + 1, id_end = id_start;
        while (id_end < text.len) {
            char ch = text.ptr[id_end];
            bool alnum = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
            if (!alnum) break;
            id_end++;
        }
        *type = str_slice(text, type_start, type_end - type_start);
        *id = str_slice(text, id_start, id_end - id_start);
        return true;
    }
    return false;
}

// Said on the screen for a while: a key he pressed did nothing, and why.
static void events_say(str text) {
    spt_problem_show_for(spt_problem_command, text, 10000);
}

// OpenSpotifyLinkFromClipboard: a track link plays the track; a playlist, artist or album link
// opens its page. The clipboard may hold anything of his, a password too, and the lines are kept for
// good: neither they nor an error say what it held, nor how long it was.
STATUS static enum status events_open_link(struct spt_event *c, struct error *err) {
    struct buf content;
    buf_init(&content, c->a);
    struct error cause;
    if (c->e->hooks.paste(c->e->hooks.ctx, &content, &cause) != status_ok) {
        buf_drop(&content);
        events_say(STR("The clipboard can't be read just now"));
        error_set(err, "get clipboard's content: %s", cause.text);
        return status_failed;
    }
    str type, id;
    enum status result = status_ok;
    if (!events_spotify_link(buf_str(&content), &type, &id)) {
        events_say(STR("There is no Spotify link on the clipboard"));
        spt_log(spt_log_warn, "the clipboard held no Spotify link");
    } else if (str_eq(type, STR("track"))) {
        // a track from a link plays in no tracks context
        if (c->s->player.has_tracks_id) decl_drop(&spt_tracks_id_decl, &c->s->player.tracks_id);
        c->s->player.has_tracks_id = false;
        struct spt_player_request p = {.kind = spt_player_start_playback, .start.some = true};
        p.start.value.is_uris = true;
        struct buf *uri = DECL_PUSH(p.start.value.uris, c->a);
        buf_init(uri, c->a);
        spt_id_uri(uri, spt_id_track, id);
        spt_event_send_player(c, &p);
    } else if (str_eq(type, STR("playlist"))) {
        spt_event_browse_id(c, spt_context_playlist, id);
    } else if (str_eq(type, STR("artist"))) {
        spt_event_browse_id(c, spt_context_artist, id);
    } else if (str_eq(type, STR("album"))) {
        spt_event_browse_id(c, spt_context_album, id);
    } else {
        events_say(STR("The link on the clipboard is to no song, playlist, artist or album"));
        error_set(err, "the clipboard's Spotify link is to no track, playlist, artist or album");
        result = status_failed;
    }
    buf_drop(&content);
    return result;
}

// LyricsPage: the lyrics of the track playing.
static void events_lyrics_page(struct spt_event *c) {
    const struct spt_playable *p = events_playing(c);
    if (p == nullptr || p->kind != spt_playable_track) return;
    const struct spt_track *t = &p->track;
    struct spt_page page = {.lyrics.some = true};
    struct spt_lyrics_variant *l = &page.lyrics.value;
    buf_init(&l->track_uri, c->a);
    spt_id_uri(&l->track_uri, spt_id_track, buf_str(&t->id.id));
    events_buf(&l->track, buf_str(&t->name), c->a);
    buf_init(&l->artists, c->a);
    for (size_t i = 0; i < t->artists.len; i++) {
        if (i > 0) buf_put(&l->artists, STR(", "));
        buf_put(&l->artists, buf_str(&t->artists.items[i].name));
    }
    events_new_page(c, &page);
    struct spt_client_request r = {.kind = spt_request_get_lyrics};
    events_buf(&r.id, buf_str(&t->id.id), c->a);
    spt_event_send(c, &r);
}

// SwitchTheme: the themes by name, the current one first.
static void events_theme_list(struct spt_event *c) {
    struct spt_ui_state *ui = c->ui;
    spt_ui_close_popup(ui);
    platform_buf_list_drop(&ui->local_items);
    platform_buf_list_init(&ui->local_items, ui->a);
    const struct spt_theme_config *themes = &c->s->configs->theme;
    str current = ui->theme != nullptr ? buf_str(&ui->theme->name) : STR("");
    size_t first = themes->themes.len;
    for (size_t i = 0; i < themes->themes.len && first == themes->themes.len; i++) {
        if (str_eq(buf_str(&themes->themes.items[i].name), current)) first = i;
    }
    if (first < themes->themes.len) platform_buf_list_push(&ui->local_items, current);
    for (size_t i = 0; i < themes->themes.len; i++) {
        if (i != first) platform_buf_list_push(&ui->local_items, buf_str(&themes->themes.items[i].name));
    }
    ui->local_popup = spt_popup_theme_list;
}

// JumpToCurrentTrackInContext: selects what plays in the context page shown.
static bool events_jump_to_playing(struct spt_event *c) {
    const struct spt_playable *p = events_playing(c);
    if (p == nullptr) return false;
    struct spt_page *page = spt_ui_current_page(c->ui);
    if (!page->context.some || !page->context.value.id.some) return true;
    size_t len = 0;
    struct spt_track *tracks = spt_app_data_context_tracks(&c->s->data, &page->context.value.id.value, &len);
    struct buf uri;
    buf_init(&uri, &c->scratch.base);
    for (size_t i = 0; i < len; i++) {
        buf_clear(&uri);
        spt_id_uri(&uri, spt_id_track, buf_str(&tracks[i].id.id));
        if (str_eq(buf_str(&uri), buf_str(&p->uri))) {
            spt_page_select(page, i);
            break;
        }
    }
    return true;
}

static void events_show_actions_on_playing(struct spt_event *c) {
    const struct spt_playable *p = events_playing(c);
    if (p == nullptr) return;
    if (p->kind == spt_playable_track) {
        spt_event_show_actions(c, spt_ev_item_track, &p->track, false);
    } else {
        spt_event_show_actions(c, spt_ev_item_episode, &p->episode, false);
    }
}

static void events_group(struct spt_event *c, enum spt_screen_group group) {
    if (c->e->screen == nullptr) return;
    c->after = spt_after_set_group;
    c->group = group;
}

// handle_global_command: a command that isn't the page's or the popup's.
STATUS enum status spt_event_global_command(struct spt_event *c, struct spt_command command, bool *handled,
                                                struct error *err) {
    struct spt_ui_state *ui = c->ui;
    *handled = true;
    switch (command.kind) {
    case spt_command_quit:
        if (c->e->cast != nullptr) c->after = spt_after_leave;
        ui->is_running = false;
        break;
    case spt_command_next_track:
        spt_event_send_player(c, &(struct spt_player_request){.kind = spt_player_next});
        break;
    case spt_command_previous_track:
        spt_event_send_player(c, &(struct spt_player_request){.kind = spt_player_previous});
        break;
    case spt_command_resume_pause:
        spt_event_send_player(c, &(struct spt_player_request){.kind = spt_player_resume_pause});
        break;
    case spt_command_repeat: spt_event_send_player(c, &(struct spt_player_request){.kind = spt_player_repeat}); break;
    case spt_command_shuffle: spt_event_send_player(c, &(struct spt_player_request){.kind = spt_player_shuffle}); break;
    case spt_command_volume_change: events_volume(c, command.offset); break;
    case spt_command_mute:
        spt_event_send_player(c, &(struct spt_player_request){.kind = spt_player_toggle_mute});
        break;
    case spt_command_seek_start:
        events_wish(c, &c->s->player.seek, spt_player_seek, 0);
        break;
    case spt_command_seek_forward: events_seek(c, command, true); break;
    case spt_command_seek_backward: events_seek(c, command, false); break;
    case spt_command_open_command_help: {
        struct spt_page page;
        spt_page_new_scroll(&page, spt_page_command_help);
        events_new_page(c, &page);
        break;
    }
    case spt_command_open_logs: {
        struct spt_page page;
        spt_page_new_scroll(&page, spt_page_logs);
        events_new_page(c, &page);
        break;
    }
    // applied to the terminal by the UI loop, which owns the terminal's output
    case spt_command_toggle_mouse_capture: ui->mouse_capture = !ui->mouse_capture; break;
    case spt_command_cycle_continue_mode:
        spt_session_cycle_continue_mode(&c->s->session);
        // ix's own session has it in the house's record
        if (SPT_OWN_SESSION) events_send_kind(c, spt_request_keep_continue_mode);
        break;
    case spt_command_open_command_palette: spt_event_open_palette(c); break;
    case spt_command_toggle_visualization: ui->screen.visualization = !ui->screen.visualization; break;
    case spt_command_play_here:
        if (c->e->cast != nullptr) c->after = spt_after_toggle_listening;
        break;
    case spt_command_cycle_ascii_cover: ui->screen.ascii_cover = spt_ascii_cover_next(ui->screen.ascii_cover); break;
    case spt_command_refresh_playback: events_send_kind(c, spt_request_get_current_playback); break;
    case spt_command_refresh_library: events_send_kind(c, spt_request_refresh_library); break;
    case spt_command_approve_spotify: events_send_kind(c, spt_request_approve); break;
    case spt_command_show_actions_on_current_track: events_show_actions_on_playing(c); break;
    case spt_command_currently_playing_context_page: {
        struct spt_page page;
        spt_page_new_context(&page, false, nullptr, c->a);
        events_new_page(c, &page);
        break;
    }
    case spt_command_browse_user_playlists: {
        events_send_kind(c, spt_request_get_user_playlists);
        struct spt_popup *p = spt_event_new_popup(c);
        p->user_playlist_list.some = true;
        p->user_playlist_list.value.t.action.browse.some = true;
        buf_init(&p->user_playlist_list.value.t.action.browse.value.search_query, c->a);
        break;
    }
    case spt_command_browse_user_followed_artists:
        events_send_kind(c, spt_request_get_user_followed_artists);
        spt_event_new_popup(c)->user_followed_artist_list.some = true;
        break;
    case spt_command_browse_user_saved_albums:
        events_send_kind(c, spt_request_get_user_saved_albums);
        spt_event_new_popup(c)->user_saved_album_list.some = true;
        break;
    case spt_command_top_track_page:
        events_tracks_page(c, STR(SPT_USER_TOP_TRACKS_URI), STR(SPT_USER_TOP_TRACKS_KIND));
        break;
    case spt_command_recently_played_track_page:
        events_tracks_page(c, STR(SPT_USER_RECENTLY_PLAYED_TRACKS_URI), STR(SPT_USER_RECENTLY_PLAYED_TRACKS_KIND));
        break;
    case spt_command_liked_track_page:
        events_tracks_page(c, STR(SPT_USER_LIKED_TRACKS_URI), STR(SPT_USER_LIKED_TRACKS_KIND));
        break;
    case spt_command_library_page: {
        struct spt_page page;
        spt_page_new_library(&page);
        events_new_page(c, &page);
        break;
    }
    case spt_command_search_page: {
        struct spt_page page;
        spt_page_new_search(&page);
        buf_init(&page.search.value.current_query, c->a);
        events_new_page(c, &page);
        break;
    }
    case spt_command_browse_page: {
        struct spt_page page = {.browse.some = true};
        page.browse.value.state.category_list.some = true;
        events_new_page(c, &page);
        events_send_kind(c, spt_request_get_browse_categories);
        break;
    }
    case spt_command_previous_page: events_previous_page(c); break;
    case spt_command_open_spotify_link_from_clipboard: return events_open_link(c, err);
    case spt_command_lyrics_page: events_lyrics_page(c); break;
    case spt_command_play_here_on_pc: spt_event_new_popup(c)->pc_list.some = true; break;
    case spt_command_play_here_outputs:
        if (c->e->cast != nullptr) c->after = spt_after_output_list;
        break;
    case spt_command_delete_play: c->after = spt_after_plays_open; break;
    case spt_command_play_here_everywhere: events_group(c, spt_group_everywhere); break;
    case spt_command_play_here_nowhere: events_group(c, spt_group_nowhere); break;
    case spt_command_play_here_only_here: events_group(c, spt_group_only_here); break;
    case spt_command_play_here_all_but_here: events_group(c, spt_group_all_but_here); break;
    case spt_command_follow_spotify:
        if (c->e->screen != nullptr) c->after = spt_after_follow_spotify;
        break;
    case spt_command_switch_theme: events_theme_list(c); break;
    case spt_command_focus_next_window:
        if (!spt_ui_has_focused_popup(ui)) spt_page_focus_next(spt_ui_current_page(ui));
        break;
    case spt_command_focus_previous_window:
        if (!spt_ui_has_focused_popup(ui)) spt_page_focus_previous(spt_ui_current_page(ui));
        break;
    case spt_command_queue: {
        struct spt_page page;
        spt_page_new_scroll(&page, spt_page_queue);
        events_new_page(c, &page);
        events_send_kind(c, spt_request_get_current_user_queue);
        break;
    }
    case spt_command_create_playlist: {
        struct spt_popup *p = spt_event_new_popup(c);
        p->playlist_create.some = true;
        p->playlist_create.value.current_field = spt_playlist_create_name;
        break;
    }
    case spt_command_jump_to_current_track_in_context: *handled = events_jump_to_playing(c); break;
    case spt_command_close_popup: spt_ui_close_popup(ui); break;
    case spt_command_none:
    case spt_command_play_random:
    case spt_command_select_next_or_scroll_down:
    case spt_command_select_previous_or_scroll_up:
    case spt_command_page_select_next_or_scroll_down:
    case spt_command_page_select_previous_or_scroll_up:
    case spt_command_select_first_or_scroll_to_top:
    case spt_command_select_last_or_scroll_to_bottom:
    case spt_command_choose_selected:
    case spt_command_search:
    case spt_command_show_actions_on_selected_item:
    case spt_command_show_actions_on_current_context:
    case spt_command_add_selected_item_to_queue:
    case spt_command_jump_to_highlight_track_in_context:
    case spt_command_sort_track_by_title:
    case spt_command_sort_track_by_artists:
    case spt_command_sort_track_by_album:
    case spt_command_sort_track_by_duration:
    case spt_command_sort_track_by_added_date:
    case spt_command_reverse_track_order:
    case spt_command_sort_library_alphabetically:
    case spt_command_sort_library_by_recent:
    case spt_command_move_playlist_item_up:
    case spt_command_count:
    case spt_command_move_playlist_item_down: *handled = false; break;
    }
    return status_ok;
}

// --- Keys ------------------------------------------------------------------------------------------------

enum spt_input_effect spt_event_line_input(struct spt_line_input *in, struct spt_key key, struct allocator *a) {
    if (key.mod != spt_key_plain) return spt_input_none;
    switch (key.code.key) {
    case tui_key_char: {
        struct buf ch;
        buf_init(&ch, a);
        utf8_encode(&ch, key.code.ch);
        enum spt_input_effect effect = spt_line_input_key(in, spt_input_char, buf_str(&ch), a);
        buf_drop(&ch);
        return effect;
    }
    case tui_key_backspace: return spt_line_input_key(in, spt_input_backspace, STR(""), a);
    case tui_key_left: return spt_line_input_key(in, spt_input_left, STR(""), a);
    case tui_key_right: return spt_line_input_key(in, spt_input_right, STR(""), a);
    case tui_key_enter:
    case tui_key_up:
    case tui_key_down:
    case tui_key_home:
    case tui_key_end:
    case tui_key_page_up:
    case tui_key_page_down:
    case tui_key_tab:
    case tui_key_back_tab:
    case tui_key_delete:
    case tui_key_insert:
    case tui_key_f:
    case tui_key_null:
    case tui_key_esc:
    case tui_key_caps_lock:
    case tui_key_scroll_lock:
    case tui_key_num_lock:
    case tui_key_print_screen:
    case tui_key_pause:
    case tui_key_menu:
    case tui_key_keypad_begin:
    case tui_key_media:
    case tui_key_modifier: return spt_input_none;
    }
}

static bool events_has_popup(const struct spt_ui_state *ui) {
    return ui->screen.popup.some || ui->local_popup != spt_popup_shared;
}

// handle_key_event: the key joins the keys pressed toward a sequence (or starts one), goes to the
// popup or the page, then to the global commands. Once handled, the keys and the count are
// cleared; a digit not handled adds to the count instead.
STATUS static enum status events_key(struct spt_event *c, struct tui_key_event event, struct error *err) {
    struct spt_ui_state *ui = c->ui;
    const struct spt_keymap_config *keymap = &c->s->configs->keymap;
    struct spt_key key = spt_key_from_event(event);
    struct spt_key_sequence seq = ui->input;
    if (!spt_key_sequence_push(&seq, key) || !spt_keymap_has_prefix(keymap, &seq)) {
        seq = (struct spt_key_sequence){.len = 1, .keys = {key}};
    }

    bool handled = false;
    enum status result = events_has_popup(ui) ? spt_event_popup_keys(c, &seq, &handled, err)
                                              : spt_event_page_keys(c, &seq, &handled, err);
    if (result != status_ok) return result;
    if (!handled) {
        struct spt_command command;
        enum spt_action action;
        enum spt_action_target target;
        if (spt_keymap_find_command(keymap, &seq, &command)) {
            result = spt_event_global_command(c, command, &handled, err);
        } else if (spt_keymap_find_action(keymap, &seq, &action, &target)) {
            result = spt_event_global_action(c, action, target, &handled, err);
        }
        if (result != status_ok) return result;
    }

    if (handled) {
        ui->input.len = 0;
        ui->has_count = false;
        return status_ok;
    }
    bool digit = key.mod == spt_key_plain && key.code.key == tui_key_char && key.code.ch >= '0' && key.code.ch <= '9';
    if (!digit) {
        ui->input = seq;
        ui->has_count = false;
        return status_ok;
    }
    size_t value = key.code.ch - '0';
    ui->input.len = 0;
    if (ui->has_count) {
        ui->count_prefix = ui->count_prefix * 10 + value;
    } else if (value > 0) {
        ui->has_count = true;
        ui->count_prefix = value;
    }
    return status_ok;
}

// Whether what is typed goes into a field: the search page's, or a popup's.
static bool events_typing(struct spt_event *c) {
    struct spt_ui_state *ui = c->ui;
    if (ui->local_popup != spt_popup_shared) return false;
    if (!ui->screen.popup.some) {
        const struct spt_page *page = spt_ui_current_page(ui);
        return page->search.some && page->search.value.state.focus == spt_search_focus_input;
    }
    const struct spt_popup *p = &ui->screen.popup.value;
    return p->search.some || p->user_playlist_list.some || p->playlist_create.some || p->command_palette.some;
}

// The most of a paste that is typed, in characters: a long text pasted by mistake would hold the window up.
#define EVENTS_PASTE_MAX 500

// A paste, into the field that is typed in: each character as its key, what ends a line as a space.
STATUS static enum status events_paste(struct spt_event *c, str text, struct error *err) {
    while (text.len > 0 && (unsigned char)text.ptr[text.len - 1] <= ' ') text.len--;
    size_t count = 0;
    for (size_t at = 0; at < text.len && count < EVENTS_PASTE_MAX && events_typing(c); count++) {
        size_t n = 0;
        const uint32_t ch = utf8_decode(text, at, &n);
        at += n;
        const uint32_t typed = ch < ' ' || ch == 0x7f ? ' ' : ch;
        if (events_key(c, tui_key_new(tui_char(typed), 0), err) != status_ok) return status_failed;
    }
    return status_ok;
}

// --- The mouse ---------------------------------------------------------------------------------------------

// handle_mouse_event: scrolling changes the volume (when the app says so), and a click on the
// progress bar seeks to its place.
static void events_mouse(struct spt_event *c, struct tui_mouse_event event) {
    const struct spt_settings *app = &c->s->configs->app;
    if ((event.kind == tui_mouse_scroll_up || event.kind == tui_mouse_scroll_down) && app->enable_mouse_scroll_volume) {
        const int32_t step = app->volume_scroll_step;
        events_volume(c, event.kind == tui_mouse_scroll_up ? step : -step);
        return;
    }
    if (event.kind != tui_mouse_down || event.button != tui_mouse_left) return;
    struct tui_rect bar = c->ui->progress_bar;
    if (event.row != bar.y || event.column < bar.x || event.column >= bar.x + bar.width) return;
    const struct spt_playable *p = events_playing(c);
    if (p == nullptr) return;
    int64_t duration = spt_duration_ms(p->kind == spt_playable_track ? p->track.duration : p->episode.duration);
    int64_t position = duration * (int64_t)(event.column - bar.x) / (int64_t)bar.width;
    events_wish(c, &c->s->player.seek, spt_player_seek, position);
}

// --- The loop's step -------------------------------------------------------------------------------------

// What's done once the lock is let go.
static void events_after(struct spt_events *e, struct spt_event *c) {
    switch (c->after) {
    case spt_after_nothing: return;
    case spt_after_set_muted:
        if (e->screen != nullptr) spt_screen_set_muted(e->screen, &c->pc, c->muted);
        return;
    case spt_after_toggle_output:
        if (e->cast != nullptr) spt_cast_toggle_output(e->cast, buf_str(&c->output));
        return;
    case spt_after_leave: spt_cast_leave(e->cast); return;
    case spt_after_toggle_listening: spt_cast_toggle_listening(e->cast); return;
    case spt_after_set_group: spt_screen_set_group(e->screen, c->group); return;
    case spt_after_follow_spotify: spt_screen_follow_spotify(e->screen); return;
    case spt_after_plays_open: spt_event_plays_open(e); return;
    case spt_after_plays_forget: spt_event_plays_forget(e); return;
    case spt_after_plays_close: spt_event_plays_drop(e); return;
    case spt_after_output_list: {
        struct platform_buf_list names;
        platform_buf_list_init(&names, e->state->a);
        spt_cast_output_names(e->cast, &names);
        struct spt_ui_state *ui = &e->state->ui;
        spt_state_lock(e->state);
        spt_ui_close_popup(ui);
        platform_buf_list_drop(&ui->local_items);
        ui->local_items = names;
        ui->local_popup = spt_popup_output_list;
        spt_state_unlock(e->state);
        return;
    }
    }
}

void spt_events_handle(struct spt_events *e, const struct tui_event *event, uint64_t now_ms) {
    bool input = event->kind == tui_event_key || event->kind == tui_event_mouse || event->kind == tui_event_paste;
    if (input && e->screen != nullptr && spt_screen_is_locked(e->screen)) {
        // while another PC is in control, space takes control and nothing else does anything
        const struct tui_key_event *k = &event->key;
        if (event->kind == tui_event_key && k->kind == tui_key_press && k->code.key == tui_key_char &&
            k->code.ch == ' ' && k->modifiers == 0) {
            spt_screen_take_control(e->screen);
        }
        return;
    }
    // a key let go, or the mouse passing over, is no press
    const bool pressed = event->kind == tui_event_paste ||
                         (event->kind == tui_event_key && event->key.kind == tui_key_press) ||
                         (event->kind == tui_event_mouse && event->mouse.kind != tui_mouse_moved &&
                          event->mouse.kind != tui_mouse_up);
    if (pressed && e->screen != nullptr) spt_screen_pressed(e->screen);
    struct spt_state *s = e->state;
    struct spt_event c = {.e = e, .s = s, .ui = &s->ui, .a = s->a, .now_ms = now_ms};
    tui_arena_init(&c.scratch, s->a);
    struct error err;
    enum status result = status_ok;
    spt_state_lock(s);
    const size_t pages = s->ui.screen.history.len;
    const enum spt_page_type page = spt_page_type(spt_ui_current_page(&s->ui));
    switch (event->kind) {
    case tui_event_mouse: events_mouse(&c, event->mouse); break;
    case tui_event_resize: s->ui.orientation = spt_orientation_from_size(event->width, event->height); break;
    case tui_event_key:
        // only a press, so a key isn't handled again as it repeats or is let go
        if (event->key.kind == tui_key_press) result = events_key(&c, event->key, &err);
        break;
    case tui_event_paste: result = events_paste(&c, buf_str(&event->paste), &err); break;
    case tui_event_focus_gained:
    case tui_event_focus_lost:
    case tui_event_clipboard: break;
    }
    const bool went = pages != s->ui.screen.history.len || page != spt_page_type(spt_ui_current_page(&s->ui));
    spt_state_unlock(s);
    tui_arena_drop(&c.scratch);
    if (result != status_ok) spt_log(spt_log_error, "Failed to handle terminal event: %s", err.text);
    events_after(e, &c);
    decl_drop(&spt_pc_decl, &c.pc);
    buf_drop(&c.output);
    if (e->screen != nullptr && went) spt_screen_went(e->screen);
    if (e->screen != nullptr) spt_screen_changed(e->screen);
}

void spt_events_drop(struct spt_events *e) {
    spt_event_drop_palette(e);
    spt_event_plays_drop(e);
}

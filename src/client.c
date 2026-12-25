// A PC's client (client/mod.rs, client/handlers.rs, client/pc_side.rs).
#include "client.h"

#include "approval.h"
#include "asks.h"
#include "drawn.h"
#include "last_session.h"
#include "platform/core.h"
#include "platform/file.h"
#include "problem.h"
#include "spotify_player.h"
#include "stb_image_world.h"
#include "utils.h"
#include "yyjson.h"

#include <string.h>

DECL_DESCRIBE_CHOICE(spt_player_request_kind, SPT_PLAYER_REQUEST_KINDS);
DECL_DESCRIBE(spt_player_request, SPT_PLAYER_REQUEST_FIELDS);
DECL_DESCRIBE_CHOICE(spt_client_request_kind, SPT_CLIENT_REQUEST_KINDS);
DECL_DESCRIBE(spt_client_request, SPT_CLIENT_REQUEST_FIELDS);

// How long a failed command stays on screen.
#define CLIENT_COMMAND_FAILURE_SHOWN_MS ((uint64_t)15 * 1000)
// How long an end waits for what was asked for last to go through.
#define CLIENT_LAST_CHANGES_MS ((uint64_t)2 * 1000)
// How soon a context page asks again for data it still lacks.
#define CLIENT_CONTEXT_REFRESH_THROTTLE_MS ((uint64_t)5 * 1000)

// --- Requests ----------------------------------------------------------------------------------------

str spt_client_request_action(const struct spt_client_request *r) {
    switch (r->kind) {
    case spt_request_get_current_user:
    case spt_request_get_current_playback:
    case spt_request_get_current_user_queue:
    case spt_request_show_saved_radio:
    case spt_request_take_session:
    case spt_request_follow_session_playback: return (str){0};
    case spt_request_keep_continue_mode: return STR("set what plays after the end");
    case spt_request_mute_pc: return STR("mute a PC");
    case spt_request_steer: return spt_changes_named(buf_str(&r->text));
    case spt_request_get_browse_categories:
    case spt_request_get_browse_category_playlists: return STR("load the categories");
    case spt_request_refresh_library: return STR("refresh the library");
    case spt_request_approve: return STR("get Spotify's approval, on its page in this PC's browser");
    case spt_request_get_user_playlists:
    case spt_request_get_user_saved_albums:
    case spt_request_get_user_saved_shows:
    case spt_request_get_user_followed_artists: return STR("load the library");
    case spt_request_get_context: return STR("load the page");
    case spt_request_start_random_track_radio: return STR("start a radio");
    case spt_request_search: return STR("search");
    case spt_request_add_playable_to_queue:
    case spt_request_add_album_to_queue: return STR("add to the queue");
    case spt_request_add_playable_to_playlist: return STR("add to the playlist");
    case spt_request_delete_track_from_playlist: return STR("remove from the playlist");
    case spt_request_reorder_playlist_items: return STR("reorder the playlist");
    case spt_request_add_to_library: return STR("save to the library");
    case spt_request_delete_from_library: return STR("remove from the library");
    case spt_request_get_lyrics: return STR("load the lyrics");
    case spt_request_create_playlist: return STR("create the playlist");
    case spt_request_player: break;
    }
    if (!r->player.some) return STR("play");
    switch (r->player.value.kind) {
    case spt_player_next: return STR("skip to the next song");
    case spt_player_previous: return STR("go back a song");
    case spt_player_resume:
    case spt_player_resume_pause:
    case spt_player_start_playback: return STR("play");
    case spt_player_pause: return STR("pause");
    case spt_player_seek: return STR("seek");
    case spt_player_repeat: return STR("change repeat");
    case spt_player_shuffle: return STR("change shuffle");
    case spt_player_volume: return STR("change the volume");
    case spt_player_toggle_mute: return STR("mute");
    }
    return STR("play");
}

// Whether the request changes something, on Spotify or in the session, rather than reading it.
static bool client_changes(enum spt_client_request_kind kind) {
    switch (kind) {
    case spt_request_player:
    case spt_request_steer:
    case spt_request_mute_pc:
    case spt_request_start_random_track_radio:
    case spt_request_add_playable_to_queue:
    case spt_request_add_album_to_queue:
    case spt_request_add_playable_to_playlist:
    case spt_request_delete_track_from_playlist:
    case spt_request_reorder_playlist_items:
    case spt_request_add_to_library:
    case spt_request_delete_from_library:
    case spt_request_create_playlist:
    case spt_request_keep_continue_mode: return true;
    case spt_request_take_session:
    case spt_request_get_current_user:
    case spt_request_get_browse_categories:
    case spt_request_get_browse_category_playlists:
    case spt_request_refresh_library:
    case spt_request_approve:
    case spt_request_get_user_playlists:
    case spt_request_get_user_saved_albums:
    case spt_request_get_user_saved_shows:
    case spt_request_get_user_followed_artists:
    case spt_request_get_context:
    case spt_request_get_current_playback:
    case spt_request_follow_session_playback:
    case spt_request_search:
    case spt_request_get_current_user_queue:
    case spt_request_get_lyrics:
    case spt_request_show_saved_radio: return false;
    }
    return false;
}

// What the request loads, as a page asks after it (loads.h), appended to out; false for one no page waits on.
static bool client_load_key(const struct spt_client_request *r, struct buf *out) {
    switch (r->kind) {
    case spt_request_get_browse_categories: buf_put(out, STR(SPT_LOAD_CATEGORIES)); return true;
    case spt_request_get_browse_category_playlists:
        buf_put(out, STR(SPT_LOAD_CATEGORY));
        if (r->category.some) buf_put(out, buf_str(&r->category.value.id));
        return true;
    case spt_request_get_user_playlists: buf_put(out, STR(SPT_LOAD_PLAYLISTS)); return true;
    case spt_request_get_user_saved_albums: buf_put(out, STR(SPT_LOAD_ALBUMS)); return true;
    case spt_request_get_user_followed_artists: buf_put(out, STR(SPT_LOAD_ARTISTS)); return true;
    case spt_request_get_context:
        if (r->context.some) spt_context_id_uri(out, &r->context.value);
        return r->context.some;
    case spt_request_search:
        buf_put(out, STR(SPT_LOAD_SEARCH));
        buf_put(out, buf_str(&r->text));
        return true;
    case spt_request_get_lyrics: spt_id_uri(out, spt_id_track, buf_str(&r->id)); return true;
    case spt_request_show_saved_radio: buf_put(out, STR(SPT_LOAD_SAVED_RADIO)); return true;
    case spt_request_get_current_user: buf_put(out, STR(SPT_LOAD_USER)); return true;
    case spt_request_player:
    case spt_request_steer:
    case spt_request_mute_pc:
    case spt_request_start_random_track_radio:
    case spt_request_add_playable_to_queue:
    case spt_request_add_album_to_queue:
    case spt_request_add_playable_to_playlist:
    case spt_request_delete_track_from_playlist:
    case spt_request_reorder_playlist_items:
    case spt_request_add_to_library:
    case spt_request_delete_from_library:
    case spt_request_create_playlist:
    case spt_request_refresh_library:
    case spt_request_approve:
    case spt_request_get_user_saved_shows:
    case spt_request_get_current_playback:
    case spt_request_follow_session_playback:
    case spt_request_get_current_user_queue:
    case spt_request_take_session:
    case spt_request_keep_continue_mode: return false;
    }
    return false;
}

// The innermost cause of an error, as problem::reason shows it: the contexts the client and
// rspotify put before it left out.
static str client_cause(const struct error *err) {
    static const char *const contexts[] = {
        "http error: request: ",
        "http error: ",
        "store user's playlists into the cache folder: ",
        "store user's followed artists into the cache folder: ",
        "store user's saved albums into the cache folder: ",
        "store user's saved shows into the cache folder: ",
        "store user's saved tracks into the cache folder: ",
    };
    str reason = str_from(err->text);
    for (bool again = true; again;) {
        again = false;
        for (size_t i = 0; i < sizeof contexts / sizeof contexts[0]; i++) {
            str prefix = str_from(contexts[i]);
            if (reason.len >= prefix.len && str_eq(str_slice(reason, 0, prefix.len), prefix)) {
                reason = str_slice(reason, prefix.len, reason.len - prefix.len);
                again = true;
            }
        }
    }
    return reason;
}

// An answer of Spotify's that isn't a success ("status code 403 Forbidden: Restriction violated"), in words.
static void client_refusal(struct buf *out, str status) {
    int code = 0;
    size_t at = 0;
    for (; at < status.len && status.ptr[at] >= '0' && status.ptr[at] <= '9'; at++) {
        code = code * 10 + (status.ptr[at] - '0');
    }
    // Spotify's own words, when it gave any, tell a song it won't play from a skip it doesn't allow
    size_t colon = str_find(status, STR(": "));
    str said = colon < status.len ? str_slice(status, colon + 2, status.len - colon - 2) : (str){0};
    if (code == 401) buf_put(out, STR("the music session's Spotify sign-in isn't taken"));
    else if (code == 403) buf_put(out, STR("Spotify doesn't allow it"));
    else if (code == 404) buf_put(out, STR("Spotify doesn't find it"));
    else if (code == 429) buf_put(out, STR("Spotify has asked the house to wait before it asks for more"));
    else if (code >= 500) buf_put(out, STR("Spotify, or the way to it, has trouble of its own"));
    else buf_put(out, STR("Spotify refused it"));
    if (said.len > 0) buf_format(out, ": %.*s", (int)said.len, said.ptr);
    buf_format(out, " (%d)", code);
}

// Why a request failed, as the screen says it, appended to out: the log has the error itself.
static void client_reason(const struct error *err, struct buf *out) {
    str cause = client_cause(err);
    // the Web API's answer, and one to the session's player (a list's songs)
    const str status = STR("status code "), player = STR("Response status code: ");
    const size_t code = str_starts_with(cause, status) ? status.len : str_starts_with(cause, player) ? player.len : 0;
    if (code > 0) {
        client_refusal(out, str_slice(cause, code, cause.len - code));
    } else if (str_starts_with(cause, STR("gave up on the session"))) {
        buf_put(out, STR("the music session can't be reached"));
    } else if (str_starts_with(cause, STR(SPT_RELAY_UNANSWERED))) {
        buf_put(out, STR("the music session gave no answer"));
    } else if (str_starts_with(cause, STR("read the relay's key"))) {
        buf_put(out, STR("ix has no key to the music session yet"));
    } else if (str_eq(cause, STR("no playback found"))) {
        buf_put(out, STR("nothing is playing"));
    } else if (str_eq(cause, STR("no Spotify device to play on"))) {
        buf_put(out, STR("Spotify doesn't see the music session just now"));
    } else {
        buf_put(out, cause);
    }
}

// --- The client --------------------------------------------------------------------------------------

// --- The last session, as every PC has it (last_session.h)

STATUS static enum status client_keep_read(void *ctx, struct spt_saved_session *out, bool *found, struct allocator *a,
                                           struct error *err) {
    struct spt_client *c = ctx;
    *out = (struct spt_saved_session){0};
    struct spt_rec_last_session saved;
    platform_mutex_lock(&c->keep_lock);
    struct spt_last_follow *follow = c->keep_follow;
    platform_mutex_unlock(&c->keep_lock);
    if (spt_last_session_take(follow, c->a, &saved, found, c->relay.stop, err) != status_ok) {
        return status_failed;
    }
    if (*found) spt_last_session_saved(&saved, out, a);
    lang_clear(c->a, &spt_rec_last_session_desc, &saved);
    return status_ok;
}

STATUS static enum status client_keep_radio(void *ctx, const struct spt_saved_radio *radio, struct error *err) {
    const struct spt_client *c = ctx;
    return spt_last_session_record_radio(radio, c->relay.stop, err);
}

STATUS static enum status client_keep_mode(void *ctx, enum spt_continue_mode mode, struct error *err) {
    const struct spt_client *c = ctx;
    return spt_last_session_record_mode(mode, c->relay.stop, err);
}

void spt_client_init_at(struct spt_client *c, struct spt_state *state, str base, struct allocator *a) {
    // the throttle counts from the start, as PlayerEventHandlerState::new sets it
    *c = (struct spt_client){.a = a, .state = state, .last_get_context_ms = platform_timer_ms()};
    platform_mutex_init(&c->keep_lock);
    spt_relay_init(&c->relay, base, a);
    c->web = (struct spt_web){.relay = &c->relay, .a = a};
    c->changed = retry_ready_new();
}

void spt_client_init_own(struct spt_client *c, struct spt_state *state, struct spt_cast_session session,
                         struct allocator *a) {
    *c = (struct spt_client){.a = a, .state = state, .last_get_context_ms = platform_timer_ms()};
    platform_mutex_init(&c->keep_lock);
    spt_relay_init_own(&c->relay, session, a);
    c->web = (struct spt_web){.relay = &c->relay, .a = a};
    c->changed = retry_ready_new();
}

void spt_client_init(struct spt_client *c, struct spt_state *state, struct allocator *a) {
    if (SPT_OWN_SESSION) {
        spt_client_init_own(c, state, spt_cast_session_ix(), a);
        c->keep = (struct spt_client_keep){
            .ctx = c, .read = client_keep_read, .radio = client_keep_radio, .mode = client_keep_mode};
        return;
    }
    struct buf base;
    buf_init(&base, a);
    spt_relay_base_url(&base, state->configs->app.cast_server);
    spt_client_init_at(c, state, buf_str(&base), a);
    buf_drop(&base);
}

// There is a newer one, on the follow's thread: a worker takes it.
static void client_keep_changed(void *ctx) {
    struct spt_client_request r = {.kind = spt_request_take_session};
    spt_client_send(ctx, &r);
}

STATUS enum status spt_client_keep_watch(struct spt_client *c, struct error *err) {
    if (c->keep.ctx != c) return status_ok; // none, or a test's
    platform_mutex_lock(&c->keep_lock);
    const enum status st = c->keep_follow != nullptr
                               ? status_ok
                               : spt_last_session_follow(client_keep_changed, c, &c->keep_follow, err);
    platform_mutex_unlock(&c->keep_lock);
    return st;
}

void spt_client_drop(struct spt_client *c) {
    spt_client_stop(c);
    spt_relay_drop(&c->relay);
    platform_mutex_finish(&c->keep_lock);
    retry_ready_free(c->changed);
    *c = (struct spt_client){0};
}

static uint64_t client_now(void) {
    return platform_timer_ms();
}

static const struct spt_configs *client_configs(struct spt_client *c) {
    return c->state->configs;
}

static str client_cache_folder(struct spt_client *c) {
    return buf_str(&client_configs(c)->cache_folder);
}

// --- The player --------------------------------------------------------------------------------------

static void client_metadata_copy(const struct spt_playback_metadata *from, struct spt_playback_metadata *to,
                                 struct allocator *a) {
    *to = *from;
    buf_init(&to->device_name, a);
    buf_put(&to->device_name, buf_str(&from->device_name));
    buf_init(&to->device_id, a);
    buf_put(&to->device_id, buf_str(&from->device_id));
}

// The device a player request acts on: the playback's, or Spotify's active one.
static const str *client_device(const struct spt_playback_metadata *m, str *slot) {
    if (m == nullptr || !m->has_device_id) return nullptr;
    *slot = buf_str(&m->device_id);
    return slot;
}

static enum spt_repeat_state client_repeat_next(enum spt_repeat_state now) {
    return now == spt_repeat_off ? spt_repeat_track : now == spt_repeat_track ? spt_repeat_context : spt_repeat_off;
}

// How the music is to be after a press, as the session is told it; empty: as it is already.
static void client_player_words(const struct spt_player_request *r, const struct spt_playback_metadata *p,
                                struct buf *out) {
    switch (r->kind) {
    case spt_player_next: buf_put(out, STR("next")); break;
    case spt_player_previous: buf_put(out, STR("previous")); break;
    case spt_player_resume:
        if (!p->is_playing) buf_put(out, STR("play"));
        break;
    case spt_player_pause:
        if (p->is_playing) buf_put(out, STR("pause"));
        break;
    case spt_player_resume_pause: buf_put(out, p->is_playing ? STR("pause") : STR("play")); break;
    case spt_player_seek: buf_format(out, "seek/%lld", r->seek_ms > 0 ? (long long)r->seek_ms : 0LL); break;
    case spt_player_repeat:
        buf_put(out, STR("repeat/"));
        buf_put(out, spt_repeat_state_decl.words[client_repeat_next(p->repeat_state)]);
        break;
    case spt_player_shuffle: buf_put(out, p->shuffle_state ? STR("shuffle/off") : STR("shuffle/on")); break;
    case spt_player_volume: buf_format(out, "volume/%u", (unsigned)r->volume); break;
    case spt_player_toggle_mute: buf_format(out, "volume/%u", p->has_mute ? (unsigned)p->mute_state : 0U); break;
    case spt_player_start_playback: break;
    }
}

// The same press as Spotify's Web API takes it, which tells the device.
STATUS static enum status client_player_web(struct spt_web *w, const struct spt_player_request *r,
                                            const struct spt_playback_metadata *p, struct error *err) {
    str slot = {0};
    const str *device = client_device(p, &slot);
    switch (r->kind) {
    case spt_player_next: return spt_web_next(w, device, err);
    case spt_player_previous: return spt_web_previous(w, device, err);
    case spt_player_resume: return p->is_playing ? status_ok : spt_web_resume(w, device, err);
    case spt_player_pause: return p->is_playing ? spt_web_pause(w, device, err) : status_ok;
    case spt_player_resume_pause: return p->is_playing ? spt_web_pause(w, device, err) : spt_web_resume(w, device, err);
    case spt_player_seek: return spt_web_seek(w, r->seek_ms, device, err);
    case spt_player_repeat: return spt_web_repeat(w, client_repeat_next(p->repeat_state), device, err);
    case spt_player_shuffle: return spt_web_shuffle(w, !p->shuffle_state, device, err);
    case spt_player_volume: return spt_web_volume(w, r->volume, device, err);
    case spt_player_toggle_mute: return spt_web_volume(w, p->has_mute ? (uint8_t)p->mute_state : 0, device, err);
    case spt_player_start_playback: break;
    }
    error_set(err, "`StartPlayback` should be handled earlier");
    return status_failed;
}

// What it changes of what is shown, before the session says so.
static void client_player_shown(const struct spt_player_request *r, struct spt_playback_metadata *p) {
    switch (r->kind) {
    case spt_player_resume: p->is_playing = true; break;
    case spt_player_pause: p->is_playing = false; break;
    case spt_player_resume_pause: p->is_playing = !p->is_playing; break;
    case spt_player_repeat: p->repeat_state = client_repeat_next(p->repeat_state); break;
    case spt_player_shuffle: p->shuffle_state = !p->shuffle_state; break;
    case spt_player_volume:
        p->has_volume = true;
        p->volume = r->volume;
        p->has_mute = false;
        break;
    case spt_player_toggle_mute:
        if (!p->has_mute) p->mute_state = p->has_volume ? p->volume : 0;
        p->has_mute = !p->has_mute;
        break;
    case spt_player_next:
    case spt_player_previous:
    case spt_player_seek:
    case spt_player_start_playback: break;
    }
}

// A press under way to the session.
struct client_press {
    struct spt_changes *changes;
    str name, words;
};

// Whether the next window may say it again, should this one end now.
static void client_press_unheard(void *ctx, bool certain) {
    const struct client_press *p = ctx;
    spt_changes_words(p->changes, p->name, certain ? p->words : STR(""));
    spt_drawn_changed(); // the save says so with the next turn
}

// Tells ix's own session how the music is to be, over the PCs' link, again every second for 30 s while no PC has it (an
// update of ix, a PC that went off). Should this window end meanwhile, the next one says it, but what isn't to be said twice
// only where it is certain that no session has heard it.
STATUS static enum status client_steer(struct spt_client *c, str name, str words, struct error *err) {
    struct client_press press = {.changes = &c->state->changes, .name = name, .words = words};
    const struct spt_relay_unheard unheard = {.tell = client_press_unheard, .ctx = &press};
    const bool once = !spt_changes_twice(words);
    if (!once) client_press_unheard(&press, true);
    enum spt_steered how = spt_steered_done;
    if (spt_relay_steer(&c->relay, words, once ? &unheard : nullptr, &how, err) != status_ok) return status_failed;
    if (how == spt_steered_unheard) {
        error_set(err, "no PC plays the music aloud");
        return status_failed;
    }
    if (how == spt_steered_nothing && !str_eq(words, STR("pause"))) {
        error_set(err, "no song is on");
        return status_failed;
    }
    return status_ok;
}

// Whether the session is one of an older ix, on another PC, that doesn't know what it was told.
static bool client_unknown(enum status st, const struct error *err) {
    return st != status_ok && str_starts_with(error_text(err), STR(SPT_STEER_UNKNOWN));
}

// The device to start a playback on when nothing is loaded: the session's player, by the config's
// device name.
STATUS static enum status client_session_device(struct spt_client *c, struct buf *id, struct error *err) {
    bool found = false;
    if (spt_web_find_device(&c->web, client_configs(c)->app.device_name, id, &found, err) != status_ok) {
        return status_failed;
    }
    if (!found) {
        error_set(err, "no Spotify device to play on");
        return status_failed;
    }
    return status_ok;
}

// Starts a playback the way round Spotify's Web API, which tells the device: the one that plays (playback; nullptr: nothing
// is loaded). Where a window asks and nothing is loaded, as while the radio sits at its saved spot, it is the session's
// speaker, not whatever device Spotify has active.
STATUS static enum status client_start_web(struct spt_client *c, const struct spt_player_request *r,
                                           const struct spt_playback_metadata *playback, struct error *err) {
    struct buf found;
    buf_init(&found, c->a);
    str slot = {0};
    const str *device = client_device(playback, &slot);
    enum status st = status_ok;
    if (playback == nullptr && c->state != nullptr) {
        st = client_session_device(c, &found, err);
        slot = buf_str(&found);
        device = &slot;
    }
    if (st == status_ok) st = spt_web_start_playback(&c->web, &r->start.value, device, err);
    // the player doesn't keep the shuffle a playback starts with, so it's set again
    if (st == status_ok && playback != nullptr) {
        st = spt_web_shuffle(&c->web, r->shuffle.some ? r->shuffle.value : playback->shuffle_state, device, err);
    }
    buf_drop(&found);
    return st;
}

// Starts one on ix's own session, which loads it itself: the way round Spotify is two or three requests of the ten in 30 s.
STATUS static enum status client_start_own(struct spt_client *c, const struct spt_player_request *r, struct error *err) {
    struct buf words;
    buf_init(&words, c->a);
    buf_put(&words, STR(SPT_STEER_START));
    enum status st = spt_web_start_body(&r->start.value, &words, err);
    if (st == status_ok) st = client_steer(c, STR("play"), buf_str(&words), err);
    buf_drop(&words);
    if (st == status_ok && r->shuffle.some) { // else it stays as it is there, as repeat does
        const str shuffle = r->shuffle.value ? STR("shuffle/on") : STR("shuffle/off");
        st = client_steer(c, spt_changes_named(shuffle), shuffle, err);
    }
    return st;
}

STATUS enum status spt_client_handle_player(struct spt_client *c, const struct spt_player_request *r, bool *has,
                                            struct spt_playback_metadata *playback, struct error *err) {
    struct spt_web *w = &c->web;
    // a request that needs no playback
    if (r->kind == spt_player_start_playback) {
        if (!r->start.some) {
            error_set(err, "`StartPlayback` without a playback to start");
            return status_failed;
        }
        const bool own = c->relay.own && c->state != nullptr;
        enum status st = own ? client_start_own(c, r, err) : status_ok;
        if (!own || client_unknown(st, err)) st = client_start_web(c, r, *has ? playback : nullptr, err);
        if (st != status_ok) return status_failed;
        if (*has) spt_playback_metadata_drop(playback);
        *has = false;
        return status_ok;
    }
    if (!*has) {
        error_set(err, "no playback found");
        return status_failed;
    }
    // What a window shows as playing here is ix's own session's (client_follow), so it is told itself: Spotify's way round
    // takes some 400 ms. The command line's playback, asked for without a window, may be a phone's.
    if (c->relay.own && c->state != nullptr) {
        const struct spt_client_request press = {.kind = spt_request_player, .player = {.some = true, .value = *r}};
        struct buf words;
        buf_init(&words, c->a);
        client_player_words(r, playback, &words);
        enum status st = status_ok;
        if (words.len > 0) st = client_steer(c, spt_client_request_action(&press), buf_str(&words), err);
        buf_drop(&words);
        if (client_unknown(st, err)) st = client_player_web(w, r, playback, err);
        if (st != status_ok) return status_failed;
    } else if (client_player_web(w, r, playback, err) != status_ok) {
        return status_failed;
    }
    client_player_shown(r, playback);
    return status_ok;
}

// A copy of a declared value, through its JSON.
static void client_copy(const struct decl_type *type, const void *from, void *to, struct allocator *a) {
    struct buf json;
    buf_init(&json, a);
    decl_json_write(type, from, decl_json_compact, &json);
    struct error err;
    if (decl_json_read(type, buf_str(&json), to, a, &err) != status_ok) fault("a value didn't copy: %s", err.text);
    buf_drop(&json);
}

// The radio page a playback about to start is of, copied, when it is the one made last here. Under the lock.
static bool client_radio_of(struct spt_state *s, const struct spt_player_request *r, struct spt_saved_radio *out,
                            struct allocator *a) {
    *out = (struct spt_saved_radio){0};
    const struct spt_saved_session *session = &s->session.session;
    if (r->kind != spt_player_start_playback || !r->start.some || !r->start.value.is_uris || !session->radio.some ||
        !spt_saved_radio_is(&session->radio.value, r->start.value.uris.items, r->start.value.uris.len)) {
        return false;
    }
    client_copy(&spt_saved_radio_decl, &session->radio.value, out, a);
    return true;
}

// Its playback has started: the page is the session's, for every PC and the next radio's playlist.
static void client_radio_started(struct spt_client *c, struct spt_saved_radio *radio) {
    struct error err;
    if (c->keep.radio == nullptr) return;
    if (c->keep.radio(c->keep.ctx, radio, &err) == status_ok) {
        spt_problem_clear(spt_problem_saved_session);
        return;
    }
    struct buf text;
    buf_init(&text, c->a);
    buf_format(&text, "The radio's page isn't kept: %s", err.text);
    spt_log(spt_log_warn, "%.*s", (int)text.len, text.ptr);
    spt_problem_set(spt_problem_saved_session, buf_str(&text));
    buf_drop(&text);
}

STATUS static enum status client_player_do(struct spt_client *c, const struct spt_player_request *r,
                                           struct error *err) {
    struct spt_state *s = c->state;
    spt_state_lock(s);
    bool has = s->player.has_buffered;
    struct spt_playback_metadata playback = {0};
    if (has) client_metadata_copy(&s->player.buffered, &playback, c->a);
    spt_state_unlock(s);

    // nothing of ours is loaded: play resumes the session's radio where it left off
    if ((r->kind == spt_player_resume || r->kind == spt_player_resume_pause) && !has) {
        return c->relay.own ? client_steer(c, STR("play"), STR("play"), err) : spt_relay_resume(&c->relay, err);
    }
    if (spt_client_handle_player(c, r, &has, &playback, err) != status_ok) {
        if (has) spt_playback_metadata_drop(&playback);
        return status_failed;
    }
    spt_state_lock(s);
    if (r->kind == spt_player_start_playback) spt_session_record_start(&s->session, &r->start.value);
    if (r->kind == spt_player_seek) spt_player_sought(&s->player, r->seek_ms, client_now());
    if (s->player.has_buffered) spt_playback_metadata_drop(&s->player.buffered);
    s->player.has_buffered = has;
    s->player.buffered = has ? playback : (struct spt_playback_metadata){0};
    spt_state_playback_set(s);
    spt_state_unlock(s);
    return status_ok;
}

// The volume, or a seek, with the newest value asked for.
STATUS static enum status client_player_wish(struct spt_client *c, struct spt_player_request r, struct error *err) {
    struct spt_state *s = c->state;
    struct spt_player_wish *wish = r.kind == spt_player_volume ? &s->player.volume : &s->player.seek;
    spt_state_lock(s);
    if (r.kind == spt_player_volume) r.volume = (uint8_t)spt_player_wish_take(wish, r.volume);
    else r.seek_ms = spt_player_wish_take(wish, r.seek_ms);
    spt_state_unlock_read(s);
    const enum status result = client_player_do(c, &r, err);
    spt_state_lock(s);
    spt_player_wish_over(wish, client_now());
    spt_state_unlock(s);
    return result;
}

STATUS static enum status client_player(struct spt_client *c, const struct spt_player_request *r, struct error *err) {
    if (r->kind == spt_player_volume || r->kind == spt_player_seek) return client_player_wish(c, *r, err);
    if (c->keep.radio == nullptr) return client_player_do(c, r, err);
    struct spt_saved_radio radio;
    spt_state_lock(c->state);
    const bool has = client_radio_of(c->state, r, &radio, c->a);
    spt_state_unlock(c->state);
    const enum status result = client_player_do(c, r, err);
    if (has && result == status_ok) client_radio_started(c, &radio);
    decl_drop(&spt_saved_radio_decl, &radio);
    return result;
}

// --- The session's playback ------------------------------------------------------------------------

// What an item is called, for telling one playback from the next.
static str client_item_name(const struct spt_player_state *p) {
    const struct spt_playable *item = spt_player_currently_playing(p);
    if (item == nullptr || item->kind == spt_playable_unknown) return (str){0};
    return buf_str(&item->name);
}

// apply_playback: the playback set, the buffered metadata reset to it (keeping a mute the app made);
// whether a new item plays.
static bool client_apply_playback(struct spt_state *s, bool has, struct spt_playback *playback) {
    struct spt_player_state *p = &s->player;
    struct buf previous;
    buf_init(&previous, s->a);
    buf_put(&previous, client_item_name(p));
    spt_player_set_playback(p, has, playback, client_now());
    str current = client_item_name(p);
    bool new_playback = !str_eq(buf_str(&previous), current) && current.len > 0;
    buf_drop(&previous);
    bool had_mute = p->has_buffered && p->buffered.has_mute;
    uint32_t mute = had_mute ? p->buffered.mute_state : 0;
    if (p->has_buffered) spt_playback_metadata_drop(&p->buffered);
    p->has_buffered = p->has_playback;
    p->buffered = (struct spt_playback_metadata){0};
    if (p->has_playback) {
        spt_playback_metadata_of(&p->playback, &p->buffered, s->a);
        if (had_mute) {
            p->buffered.has_volume = true;
            p->buffered.volume = mute;
        }
        p->buffered.has_mute = had_mute;
        p->buffered.mute_state = mute;
    }
    return new_playback;
}

STATUS static enum status client_new_playback(struct spt_client *c, struct error *err);

STATUS static enum status client_follow(struct spt_client *c, const struct spt_session_playback *pushed,
                                        int64_t progress_ahead_ms, struct error *err) {
    struct spt_state *s = c->state;
    struct spt_queue queue = {0};
    bool has_queue = false;
    if (pushed->queue.some && !str_eq(buf_str(&pushed->queue.value), STR("null"))) {
        if (spt_queue_read(buf_str(&pushed->queue.value), &queue, s->a, err) != status_ok) return status_failed;
        has_queue = true;
    }
    struct spt_playback playback = {0};
    bool has_playback = false;
    if (pushed->playback.some && !str_eq(buf_str(&pushed->playback.value), STR("null"))) {
        if (spt_playback_read(buf_str(&pushed->playback.value), &playback, s->a, err) != status_ok) {
            if (has_queue) spt_queue_drop(&queue);
            return status_failed;
        }
        has_playback = true;
        if (playback.is_playing && playback.has_progress) playback.progress_ms += progress_ahead_ms;
    }
    spt_state_lock(s);
    spt_player_set_queue(&s->player, has_queue, &queue);
    bool new_playback = client_apply_playback(s, has_playback, &playback);
    s->player.following = pushed->following;
    if (pushed->following || (pushed->left_off && !c->relay.own)) {
        // nothing of ours is loaded on Spotify, so play resumes the saved session, taking control back; ix's own does
        // that itself, whatever is pressed
        if (s->player.has_buffered) spt_playback_metadata_drop(&s->player.buffered);
        s->player.has_buffered = false;
    }
    spt_state_playback_set(s);
    spt_state_unlock(s);
    return new_playback ? client_new_playback(c, err) : status_ok;
}

// The cover of what plays, from the playback's JSON: its image's URL and the file it's kept in.
static bool client_cover(const struct spt_playback *playback, struct buf *url, struct buf *file) {
    yyjson_doc *doc = yyjson_read(playback->json.ptr, playback->json.len, 0);
    yyjson_val *item = yyjson_obj_get(yyjson_doc_get_root(doc), "item");
    bool episode = yyjson_is_obj(yyjson_obj_get(item, "show"));
    yyjson_val *owner = yyjson_obj_get(item, episode ? "show" : "album");
    yyjson_val *image = yyjson_arr_get(yyjson_obj_get(owner, "images"), 0);
    yyjson_val *image_url = yyjson_obj_get(image, "url");
    bool found = yyjson_is_str(image_url);
    if (found) {
        buf_put(url, (str){yyjson_get_str(image_url), yyjson_get_len(image_url)});
        yyjson_val *name = yyjson_obj_get(owner, "name");
        yyjson_val *by = episode ? yyjson_obj_get(owner, "publisher")
                                 : yyjson_obj_get(yyjson_arr_get(yyjson_obj_get(owner, "artists"), 0), "name");
        yyjson_val *id = yyjson_obj_get(owner, "id");
        str id_text = yyjson_is_str(id) ? (str){yyjson_get_str(id), yyjson_get_len(id)} : (str){0};
        struct buf raw;
        buf_init(&raw, file->a);
        buf_format(&raw, "%s-%s-cover-%.*s.jpg", yyjson_is_str(name) ? yyjson_get_str(name) : "",
                   yyjson_is_str(by) ? yyjson_get_str(by) : "", (int)(id_text.len < 6 ? id_text.len : 6),
                   id_text.ptr != nullptr ? id_text.ptr : "");
        // what isn't valid in a file name on every platform; on Windows a `:` would save the cover
        // into an NTFS alternate data stream
        for (size_t i = 0; i < raw.len; i++) {
            if (strchr("/\\:*?\"<>|", raw.ptr[i]) == nullptr || raw.ptr[i] == 0) buf_put_byte(file, raw.ptr[i]);
        }
        buf_drop(&raw);
    }
    yyjson_doc_free(doc);
    return found;
}

// retrieve_image: the cover from its file when it's there, else from Spotify's image servers
// through the relay, then saved to the file when asked.
STATUS static enum status client_retrieve_image(struct spt_client *c, str url, str path, bool saved, struct buf *bytes,
                                                struct error *err) {
    struct error why;
    if (platform_file_read(path, bytes, &why) == status_ok) return status_ok;
    buf_clear(bytes);
    spt_log(spt_log_info, "Retrieving image from url: %.*s", (int)url.len, url.ptr);
    if (spt_relay_image(&c->relay, url, bytes, err) != status_ok) return status_failed;
    if (!saved) return status_ok;
    spt_log(spt_log_info, "Saving the retrieved image into %.*s", (int)path.len, path.ptr);
    return platform_file_write(path, buf_str(bytes), err);
}

// The cover decoded to RGB and kept in the images cache.
STATUS static enum status client_decode_cover(struct spt_client *c, str url, str path, struct error *err) {
    struct buf bytes;
    buf_init(&bytes, c->a);
    if (client_retrieve_image(c, url, path, false, &bytes, err) != status_ok) {
        buf_drop(&bytes);
        return status_failed;
    }
    uint32_t width = 0, height = 0;
    struct error why;
    uint8_t *rgba = stb_image_world_rgba(buf_str(&bytes), &width, &height, &why);
    buf_drop(&bytes);
    if (rgba == nullptr) {
        error_set(err, "Failed to load image from memory: %s", why.text);
        return status_failed;
    }
    struct spt_cover_image image = {.width = width, .height = height};
    buf_init(&image.rgb, c->a);
    size_t pixels = (size_t)width * height;
    buf_reserve(&image.rgb, pixels * 3);
    // RGBA to RGB, as image keeps a JPEG's pixels
    for (size_t i = 0; i < pixels; i++) buf_put(&image.rgb, (str){(const char *)&rgba[i * 4], 3});
    stb_image_world_free(rgba);
    spt_state_lock(c->state);
    spt_cache_insert(&c->state->data.caches.images, url, &image, SPT_TTL_MS, client_now());
    spt_state_unlock(c->state);
    return status_ok;
}

// handle_new_playback_event: the cover kept in the cache folder (enable_cover_image_cache), and the
// artist's genres, which the Web API gives once the cover is shown.
STATUS static enum status client_new_playback(struct spt_client *c, struct error *err) {
    struct spt_state *s = c->state;
    struct buf url, file, artist_id, artist_name;
    buf_init(&url, c->a);
    buf_init(&file, c->a);
    buf_init(&artist_id, c->a);
    buf_init(&artist_name, c->a);
    spt_state_lock(s);
    const struct spt_playable *item = spt_player_currently_playing(&s->player);
    bool known = item != nullptr && item->kind != spt_playable_unknown;
    bool has_cover = known && client_cover(&s->player.playback, &url, &file);
    if (known && item->kind == spt_playable_track && item->track.artists.len > 0) {
        buf_put(&artist_id, buf_str(&item->track.artists.items[0].id.id));
        buf_put(&artist_name, buf_str(&item->track.artists.items[0].name));
    }
    bool genres_cached = artist_name.len == 0 || spt_cache_get(&s->data.caches.genres, buf_str(&artist_name),
                                                               client_now()) != nullptr;
    spt_state_unlock(s);
    enum status result = status_ok;
    if (known && !has_cover) {
        error_set(err, "missing image");
        result = status_failed;
    }
    struct buf path;
    buf_init(&path, c->a);
    if (has_cover) {
        struct buf folder;
        buf_init(&folder, c->a);
        platform_path_join(&folder, client_cache_folder(c), STR("image"));
        platform_path_join(&path, buf_str(&folder), buf_str(&file));
        buf_drop(&folder);
    }
    if (result == status_ok && has_cover && client_configs(c)->app.enable_cover_image_cache) {
        struct buf bytes;
        buf_init(&bytes, c->a);
        result = client_retrieve_image(c, buf_str(&url), buf_str(&path), true, &bytes, err);
        buf_drop(&bytes);
    }
    // the cover decoded for the ASCII cover, unless it's in memory
    if (result == status_ok && has_cover) {
        spt_state_lock(s);
        bool decoded = spt_cache_get(&s->data.caches.images, buf_str(&url), client_now()) != nullptr;
        spt_state_unlock(s);
        if (!decoded) result = client_decode_cover(c, buf_str(&url), buf_str(&path), err);
    }
    buf_drop(&path);
    if (result == status_ok && known && !genres_cached && artist_id.len > 0) {
        struct buf endpoint, body;
        buf_init(&endpoint, c->a);
        buf_init(&body, c->a);
        buf_format(&endpoint, "artists/%.*s", (int)artist_id.len, artist_id.ptr);
        struct error ignored;
        if (spt_web_get(&c->web, buf_str(&endpoint), &body, &ignored) == status_ok) {
            yyjson_doc *doc = yyjson_read(body.ptr, body.len, 0);
            yyjson_val *root = yyjson_doc_get_root(doc);
            struct spt_genres genres = {0};
            size_t at = 0, max = 0;
            yyjson_val *genre = nullptr;
            yyjson_arr_foreach(yyjson_obj_get(root, "genres"), at, max, genre) {
                if (!yyjson_is_str(genre)) continue;
                struct buf *g = DECL_PUSH(genres.genres, c->a);
                buf_init(g, c->a);
                buf_put(g, (str){yyjson_get_str(genre), yyjson_get_len(genre)});
            }
            yyjson_val *name = yyjson_obj_get(root, "name");
            if (genres.genres.len > 0 && yyjson_is_str(name)) {
                spt_state_lock(s);
                spt_cache_insert(&s->data.caches.genres, (str){yyjson_get_str(name), yyjson_get_len(name)}, &genres,
                                 SPT_TTL_MS, client_now());
                spt_state_unlock(s);
            }
            decl_drop(&spt_genres_decl, &genres);
            yyjson_doc_free(doc);
        }
        buf_drop(&endpoint);
        buf_drop(&body);
    }
    buf_drop(&url);
    buf_drop(&file);
    buf_drop(&artist_id);
    buf_drop(&artist_name);
    return result;
}

// --- The library ---------------------------------------------------------------------------------------

// The part of the library just loaded, copied to disk for the next start. It is shown all the same when that fails.
static void client_store(struct spt_client *c, enum spt_file_cache key, const char *what) {
    struct error why;
    if (spt_user_data_store(&c->state->data.user_data, key, client_cache_folder(c), &why) != status_ok) {
        spt_log(spt_log_warn, "The user's %s weren't stored into the cache folder: %s", what, why.text);
    }
}

// Swaps two lists of the same items (every list is a decl_list_layout).
static void client_swap_lists(void *x, void *y) {
    struct decl_list_layout t;
    memcpy(&t, x, sizeof t);
    memcpy(x, y, sizeof t);
    memcpy(y, &t, sizeof t);
}

// Replaces a list in the state with a new one, taking what the new one owns.
#define CLIENT_REPLACE_LIST(type, target, list)                                                                        \
    do {                                                                                                               \
        client_swap_lists(&(target), &(list).items);                                                                   \
        decl_drop(&type##_decl, &(list));                                                                              \
    } while (0)

// The id of the playlist that the playlist list is on, appended to out. Under the lock.
static void client_picked_playlist(struct spt_state *s, struct buf *out) {
    if (!s->ui.screen.popup.some || !s->ui.screen.popup.value.user_playlist_list.some) return;
    const struct spt_playlist_popup *p = &s->ui.screen.popup.value.user_playlist_list.value.t;
    struct tui_arena scratch;
    tui_arena_init(&scratch, s->a);
    const struct spt_playlist_folder_item **items = nullptr;
    size_t n = spt_playlist_popup_items(&s->data.user_data, &p->action, &items, &scratch.base);
    size_t at = p->list.selected.some ? p->list.selected.value : 0;
    if (at < n && items[at]->playlist.some) buf_put(out, buf_str(&items[at]->playlist.value.id.id));
    tui_arena_drop(&scratch);
}

// The playlist list on the playlist of that id again, wherever it is now, and closed where that is gone: Enter never puts a
// song into another one than was picked. Under the lock.
static void client_pick_playlist(struct spt_state *s, str id) {
    if (id.len == 0) return;
    struct spt_playlist_popup *p = &s->ui.screen.popup.value.user_playlist_list.value.t;
    struct tui_arena scratch;
    tui_arena_init(&scratch, s->a);
    const struct spt_playlist_folder_item **items = nullptr;
    size_t n = spt_playlist_popup_items(&s->data.user_data, &p->action, &items, &scratch.base);
    size_t at = 0;
    while (at < n && !(items[at]->playlist.some && str_eq(buf_str(&items[at]->playlist.value.id.id), id))) at++;
    p->list.selected.some = true;
    p->list.selected.value = at;
    tui_arena_drop(&scratch);
    if (at == n) spt_ui_close_popup(&s->ui);
}

STATUS static enum status client_playlists(struct spt_client *c, struct error *err) {
    struct spt_playlist_list playlists;
    if (spt_web_playlists(&c->web, &playlists, err) != status_ok) return status_failed;
    struct spt_state *s = c->state;
    struct buf picked;
    buf_init(&picked, c->a);
    spt_state_lock(s);
    client_picked_playlist(s, &picked);
    struct spt_user_data *data = &s->data.user_data;
    for (size_t i = 0; i < data->playlists.len; i++) {
        decl_drop(&spt_playlist_folder_item_decl, &data->playlists.items[i]);
    }
    data->playlists.len = 0;
    const struct spt_playlist_folder_node *node =
        data->playlist_folder_node.some ? &data->playlist_folder_node.value : nullptr;
    if (node != nullptr && node->children.len > 0) {
        spt_structurize(playlists.items.items, playlists.items.len, node->children.items, node->children.len, data);
    } else {
        for (size_t i = 0; i < playlists.items.len; i++) {
            struct spt_playlist_folder_item *item = DECL_PUSH(data->playlists, s->a);
            *item = (struct spt_playlist_folder_item){.playlist = {.some = true, .value = playlists.items.items[i]}};
            playlists.items.items[i] = (struct spt_playlist){0};
        }
    }
    client_store(c, spt_file_cache_playlists, "playlists");
    spt_library_sort(data, s->data.order, c->a);
    client_pick_playlist(s, buf_str(&picked));
    spt_state_unlock(s);
    buf_drop(&picked);
    decl_drop(&spt_playlist_list_decl, &playlists);
    return status_ok;
}

STATUS static enum status client_followed_artists(struct spt_client *c, struct error *err) {
    struct spt_artist_list artists;
    if (spt_web_followed_artists(&c->web, &artists, err) != status_ok) return status_failed;
    spt_state_lock(c->state);
    CLIENT_REPLACE_LIST(spt_artist_list, c->state->data.user_data.followed_artists, artists);
    client_store(c, spt_file_cache_followed_artists, "followed artists");
    spt_library_sort(&c->state->data.user_data, c->state->data.order, c->a);
    spt_state_unlock(c->state);
    return status_ok;
}

STATUS static enum status client_saved_albums(struct spt_client *c, struct error *err) {
    struct spt_album_list albums;
    if (spt_web_saved_albums(&c->web, &albums, err) != status_ok) return status_failed;
    spt_state_lock(c->state);
    CLIENT_REPLACE_LIST(spt_album_list, c->state->data.user_data.saved_albums, albums);
    client_store(c, spt_file_cache_saved_albums, "saved albums");
    spt_library_sort(&c->state->data.user_data, c->state->data.order, c->a);
    spt_state_unlock(c->state);
    return status_ok;
}

STATUS static enum status client_saved_shows(struct spt_client *c, struct error *err) {
    struct spt_show_list shows;
    if (spt_web_saved_shows(&c->web, &shows, err) != status_ok) return status_failed;
    spt_state_lock(c->state);
    CLIENT_REPLACE_LIST(spt_show_list, c->state->data.user_data.saved_shows, shows);
    client_store(c, spt_file_cache_saved_shows, "saved shows");
    spt_state_unlock(c->state);
    return status_ok;
}

// --- Contexts and radios ---------------------------------------------------------------------------

static void client_tracks_context(struct spt_context *out, struct spt_track_list *tracks, str desc,
                                  struct allocator *a) {
    *out = (struct spt_context){.kind = spt_context_tracks};
    client_swap_lists(&out->tracks, &tracks->items);
    buf_init(&out->desc, a);
    buf_put(&out->desc, desc);
}

// How long after the liked tracks were last read to the end the count is taken to say that they are the known ones. It
// says nothing of one that can't be played any more, or can again.
#define CLIENT_LIKED_KNOWN_MS ((uint64_t)30 * 24 * 60 * 60 * 1000)

// The liked tracks as they are known, put on their page; ttl_ms 0: it is still to be loaded. Under the lock.
static void client_show_known(struct spt_client *c, uint64_t ttl_ms) {
    struct spt_state *s = c->state;
    struct spt_track_list tracks;
    spt_user_data_liked(&s->data.user_data, &tracks, c->a);
    struct spt_context context;
    const bool some = ttl_ms == 0 && s->data.user_data.saved_tracks.read_at == 0;
    client_tracks_context(&context, &tracks,
                          some ? STR("User's liked tracks, the others are loading") : STR("User's liked tracks"), c->a);
    spt_cache_insert(&s->data.caches.context, STR(SPT_USER_LIKED_TRACKS_URI), &context, ttl_ms, client_now());
    decl_drop(&spt_context_decl, &context);
}

// The liked tracks read so far, shown on their page: at first, and as often as they are twice as many as it shows.
// Under the lock.
static void client_show_liked(struct spt_client *c, const struct spt_track_list *tracks, size_t total) {
    struct spt_state *s = c->state;
    const struct spt_context *shown = spt_cache_shown(&s->data.caches.context, STR(SPT_USER_LIKED_TRACKS_URI));
    if (shown != nullptr && tracks->items.len < 2 * shown->tracks.len) return;
    struct spt_context context = {.kind = spt_context_tracks};
    for (size_t i = 0; i < tracks->items.len; i++) {
        spt_track_copy(&tracks->items.items[i], DECL_PUSH(context.tracks, c->a), c->a);
    }
    buf_init(&context.desc, c->a);
    buf_format(&context.desc, "User's liked tracks, the newest of %zu, the others are loading", total);
    spt_cache_insert(&s->data.caches.context, STR(SPT_USER_LIKED_TRACKS_URI), &context, 0, client_now());
    decl_drop(&spt_context_decl, &context);
}

// The liked tracks' page, and with it the user data's and its file. Those known from before are shown at once. Then the
// newest are asked for, and on from there until the count says that the others are the known ones: one request, as a
// rule. The first time they are read to the end, 50 a request and ten requests in half a minute, so what is here is
// shown meanwhile, and nobody waits any longer for request (its id in the state's requests).
STATUS static enum status client_get_liked(struct spt_client *c, uint64_t request, struct error *err) {
    struct spt_state *s = c->state;
    struct spt_user_data *data = &s->data.user_data;
    struct spt_track_list tracks = {0};
    size_t left_out = 0, total = 0;
    bool known = false, whole = false, moved = false;
    const uint64_t now = (uint64_t)platform_unix_ms();
    enum status result = status_ok;
    spt_state_lock(s);
    if (c->liked != nullptr) { // they are being read: their page gets them
        spt_state_unlock(s);
        return status_ok;
    }
    c->liked = &tracks;
    const bool shown = spt_cache_shown(&s->data.caches.context, STR(SPT_USER_LIKED_TRACKS_URI)) != nullptr;
    if (!shown && data->saved_tracks.tracks.len > 0) client_show_known(c, 0);
    while (!known && !whole) {
        const size_t from = tracks.items.len + left_out;
        spt_state_unlock(s);
        struct spt_liked_page page;
        result = spt_web_liked_page(&c->web, from, &page, err);
        spt_state_lock(s);
        if (result != status_ok) break;
        if (tracks.items.len + left_out != from) { // liked or unliked here meanwhile: this may begin wrong
            decl_drop(&spt_track_list_decl, &page.tracks);
            total = 0;
            continue;
        }
        moved = moved || (total != 0 && page.total != total); // elsewhere: one can have slipped past between two pages
        total = page.total;
        for (size_t i = 0; i < page.tracks.items.len; i++) {
            // the first time those read so far have their hearts, and can be unliked
            if (data->saved_tracks.read_at == 0) spt_user_data_save_track(data, &page.tracks.items.items[i]);
            *DECL_PUSH(tracks.items, c->a) = page.tracks.items.items[i];
            page.tracks.items.items[i] = (struct spt_track){0};
        }
        decl_drop(&spt_track_list_decl, &page.tracks);
        left_out += page.left_out;
        whole = page.last;
        known = !whole && !moved && now - data->saved_tracks.read_at < CLIENT_LIKED_KNOWN_MS &&
                spt_user_data_liked_now(data, tracks.items.items, tracks.items.len, total);
        if (!whole && !known) {
            client_show_liked(c, &tracks, total);
            spt_request_shows(&s->requests, request);
        }
    }
    c->liked = nullptr;
    if (whole) spt_user_data_liked_all(data, tracks.items.items, tracks.items.len, total, moved ? 0 : now);
    decl_drop(&spt_track_list_decl, &tracks);
    if (result == status_ok) {
        client_show_known(c, SPT_TTL_MS);
        client_store(c, spt_file_cache_saved_tracks, "saved tracks");
    }
    spt_state_unlock(s);
    return result;
}

STATUS enum status spt_web_radio_tracks(struct spt_web *w, str seed_uri, struct spt_track_list *out,
                                        struct error *err);

STATUS static enum status client_get_context(struct spt_client *c, const struct spt_context_id *id, uint64_t request,
                                             struct error *err) {
    struct spt_state *s = c->state;
    struct buf uri;
    buf_init(&uri, c->a);
    spt_context_id_uri(&uri, id);
    if (str_eq(buf_str(&uri), STR(SPT_USER_LIKED_TRACKS_URI))) { // always, to keep the user data's in step
        buf_drop(&uri);
        return client_get_liked(c, request, err);
    }
    spt_state_lock(s);
    bool cached = spt_cache_get(&s->data.caches.context, buf_str(&uri), client_now()) != nullptr;
    spt_state_unlock(s);
    if (cached) {
        buf_drop(&uri);
        return status_ok;
    }
    struct spt_context context = {0};
    enum status result = status_ok;
    str the_id = spt_context_id_id(id);
    switch (spt_context_id_kind(id)) {
    case spt_context_playlist:
        result = spt_web_playlist_context(&c->web, the_id, &context, err);
        if (result == status_ok) context.playlist.page = atomic_fetch_add(&c->pages, 1) + 1;
        break;
    case spt_context_album: result = spt_web_album_context(&c->web, the_id, &context, err); break;
    case spt_context_artist:
        result = spt_web_artist_context(&c->web, the_id, client_configs(c)->app.sort_artist_albums_by_type, &context,
                                        err);
        break;
    case spt_context_show: result = spt_web_show_context(&c->web, the_id, &context, err); break;
    case spt_context_tracks: {
        struct spt_track_list tracks = {0};
        str tracks_uri = buf_str(&uri);
        if (str_eq(tracks_uri, STR(SPT_USER_TOP_TRACKS_URI))) {
            result = spt_web_top_tracks(&c->web, client_configs(c)->app.top_tracks_limit, &tracks, err);
            if (result == status_ok) client_tracks_context(&context, &tracks, STR("User's top tracks"), c->a);
        } else if (str_eq(tracks_uri, STR(SPT_USER_RECENTLY_PLAYED_TRACKS_URI))) {
            result = spt_web_recently_played(&c->web, &tracks, err);
            if (result == status_ok) {
                client_tracks_context(&context, &tracks, STR("User's recently played tracks"), c->a);
            }
        } else if (tracks_uri.len >= 6 && str_eq(str_slice(tracks_uri, 0, 6), STR("radio:"))) {
            result = spt_web_radio_tracks(&c->web, str_slice(tracks_uri, 6, tracks_uri.len - 6), &tracks, err);
            if (result == status_ok) client_tracks_context(&context, &tracks, buf_str(&id->tracks.value.kind), c->a);
        } else {
            error_set(err, "unsupported Tracks context: %.*s", (int)tracks_uri.len, tracks_uri.ptr);
            result = status_failed;
        }
        break;
    }
    }
    if (result == status_ok) {
        spt_state_lock(s);
        spt_cache_insert(&s->data.caches.context, buf_str(&uri), &context, SPT_TTL_MS, client_now());
        spt_state_unlock(s);
    }
    decl_drop(&spt_context_decl, &context);
    buf_drop(&uri);
    return result;
}

static void client_radio_id(struct spt_tracks_id *out, str seed_uri, str seed_name, struct allocator *a) {
    buf_init(&out->uri, a);
    buf_format(&out->uri, "radio:%.*s", (int)seed_uri.len, seed_uri.ptr);
    buf_init(&out->kind, a);
    buf_format(&out->kind, "%.*s Radio", (int)seed_name.len, seed_name.ptr);
}

// Opens a context page browsing the tracks id (open_radio_page), under the lock.
static void client_open_tracks_page(struct spt_state *s, const struct spt_tracks_id *tracks) {
    struct spt_context_id id = {.tracks = {.some = true}};
    buf_init(&id.tracks.value.uri, s->a);
    buf_put(&id.tracks.value.uri, buf_str(&tracks->uri));
    buf_init(&id.tracks.value.kind, s->a);
    buf_put(&id.tracks.value.kind, buf_str(&tracks->kind));
    struct spt_page page;
    spt_page_new_context(&page, true, &id, s->a);
    spt_ui_new_page(&s->ui, &page);
    decl_drop(&spt_context_id_decl, &id);
}

static void client_open_radio_page(struct spt_state *s, str seed_uri, str seed_name) {
    struct spt_tracks_id radio = {0};
    client_radio_id(&radio, seed_uri, seed_name, s->a);
    client_open_tracks_page(s, &radio);
    decl_drop(&spt_tracks_id_decl, &radio);
}

// spt_show_radio_page, its page opened only when open says so.
static void client_take_radio(struct spt_state *s, str seed_uri, str seed_name, struct spt_track *tracks, size_t count,
                              bool has_source, str source_playlist, bool open) {
    struct spt_tracks_id radio = {0};
    client_radio_id(&radio, seed_uri, seed_name, s->a);
    // the session keeps a copy; the cache takes the tracks
    struct spt_context context = {.kind = spt_context_tracks};
    buf_init(&context.desc, s->a);
    buf_put(&context.desc, buf_str(&radio.kind));
    struct buf json;
    buf_init(&json, s->a);
    for (size_t i = 0; i < count; i++) {
        buf_clear(&json);
        decl_json_write(&spt_track_decl, &tracks[i], decl_json_compact, &json);
        struct spt_track *copy = DECL_PUSH(context.tracks, s->a);
        struct error err;
        if (decl_json_read(&spt_track_decl, buf_str(&json), copy, s->a, &err) != status_ok) fault("a track didn't copy");
    }
    buf_drop(&json);
    spt_session_record_radio(&s->session, buf_str(&radio.uri), buf_str(&radio.kind), tracks, count, has_source,
                             source_playlist);
    spt_cache_insert(&s->data.caches.context, buf_str(&radio.uri), &context, SPT_TTL_MS, client_now());
    decl_drop(&spt_context_decl, &context);
    if (open) client_open_tracks_page(s, &radio);
    decl_drop(&spt_tracks_id_decl, &radio);
}

void spt_show_radio_page(struct spt_state *s, str seed_uri, str seed_name, struct spt_track *tracks, size_t count,
                         bool has_source, str source_playlist) {
    client_take_radio(s, seed_uri, seed_name, tracks, count, has_source, source_playlist, true);
}

void spt_show_saved_radio_page(struct spt_state *s) {
    struct spt_saved_session saved = {0};
    if (!spt_session_load(buf_str(&s->session.path), &saved, s->a)) return;
    spt_state_lock(s);
    // A radio started here meanwhile is the newer one.
    if (saved.radio.some && !s->session.session.radio.some) {
        struct spt_saved_radio *radio = &saved.radio.value;
        str uri = buf_str(&radio->uri), kind = buf_str(&radio->kind);
        if (uri.len >= 6 && str_eq(str_slice(uri, 0, 6), STR("radio:"))) {
            str seed_name = kind;
            if (kind.len >= 6 && str_eq(str_slice(kind, kind.len - 6, 6), STR(" Radio"))) {
                seed_name = str_slice(kind, 0, kind.len - 6);
            }
            client_take_radio(s, str_slice(uri, 6, uri.len - 6), seed_name, radio->tracks.items, radio->tracks.len,
                              radio->source_playlist.some, buf_str(&radio->source_playlist.value),
                              !s->screen_came && s->ui.screen.history.len == 1 && !s->ui.screen.popup.some);
        }
    }
    spt_state_unlock(s);
    decl_drop(&spt_saved_session_decl, &saved);
}

// Whether two radio pages are the same tracks under the same name.
static bool client_same_radio(const struct spt_saved_radio *x, const struct spt_saved_radio *y) {
    if (!str_eq(buf_str(&x->uri), buf_str(&y->uri)) || x->tracks.len != y->tracks.len) return false;
    for (size_t i = 0; i < x->tracks.len; i++) {
        if (!str_eq(buf_str(&x->tracks.items[i].id.id), buf_str(&y->tracks.items[i].id.id))) return false;
    }
    return true;
}

// The window's page is the one of the radio before: it shows the new one's in its place. Under the lock.
static void client_page_follows(struct spt_state *s, str before, const struct spt_saved_radio *radio) {
    struct spt_page *page = spt_ui_current_page(&s->ui);
    if (!page->context.some || !page->context.value.context_page_type.browsing) return;
    const struct spt_context_id *shown = &page->context.value.context_page_type.id;
    if (!shown->tracks.some || !str_eq(buf_str(&shown->tracks.value.uri), before)) return;
    struct spt_context_id id = {.tracks = {.some = true}};
    buf_init(&id.tracks.value.uri, s->a);
    buf_put(&id.tracks.value.uri, buf_str(&radio->uri));
    buf_init(&id.tracks.value.kind, s->a);
    buf_put(&id.tracks.value.kind, buf_str(&radio->kind));
    decl_drop(&spt_page_decl, page);
    spt_page_new_context(page, true, &id, s->a);
    decl_drop(&spt_context_id_decl, &id);
}

STATUS enum status spt_client_take_session(struct spt_client *c, bool opening, struct error *err) {
    if (c->keep.read == nullptr) return status_ok;
    struct spt_state *s = c->state;
    struct spt_saved_session now;
    bool found = false;
    if (c->keep.read(c->keep.ctx, &now, &found, s->a, err) != status_ok) return status_failed;
    if (!found) return status_ok;
    spt_state_lock(s);
    struct spt_saved_session *mine = &s->session.session;
    if (!now.radio.some && mine->radio.some &&
        spt_saved_radio_is(&mine->radio.value, now.uris.items, now.uris.len)) {
        // a radio started here plays already; its page is on its way to the record
        now.radio = mine->radio;
        mine->radio = (typeof(mine->radio)){0};
    } else if (now.radio.some && (!mine->radio.some || !client_same_radio(&mine->radio.value, &now.radio.value))) {
        // its tracks, put in the page's place from s->session as the page is shown (client_restore_radio_tracks)
        spt_cache_remove(&s->data.caches.context, buf_str(&now.radio.value.uri));
        if (mine->radio.some) client_page_follows(s, buf_str(&mine->radio.value.uri), &now.radio.value);
    }
    decl_drop(&spt_saved_session_decl, mine);
    *mine = now;
    if (opening && mine->radio.some && !s->screen_came && s->ui.screen.history.len == 1 && !s->ui.screen.popup.some) {
        client_open_tracks_page(s, &(struct spt_tracks_id){.uri = mine->radio.value.uri, .kind = mine->radio.value.kind});
    }
    spt_state_unlock(s);
    return status_ok;
}

// Starts a radio seeded by a track (start_track_radio): its page opens at once, then fills and plays.
STATUS static enum status client_track_radio(struct spt_client *c, struct spt_track *seed, bool has_source,
                                             str source_playlist, struct error *err) {
    struct spt_state *s = c->state;
    struct buf seed_uri, seed_name;
    buf_init(&seed_uri, c->a);
    buf_init(&seed_name, c->a);
    spt_id_uri(&seed_uri, spt_id_track, buf_str(&seed->id.id));
    buf_put(&seed_name, buf_str(&seed->name));
    // its page waits for the tracks asked for here, and says so if they don't come
    struct buf key, why;
    buf_init(&key, c->a);
    buf_init(&why, c->a);
    buf_format(&key, "radio:%.*s", (int)seed_uri.len, seed_uri.ptr);
    spt_loads_asked(&s->loads, buf_str(&key));
    spt_state_lock(s);
    client_open_radio_page(s, buf_str(&seed_uri), buf_str(&seed_name));
    spt_state_unlock(s);
    struct spt_track_list tracks;
    enum status result = spt_web_radio_tracks(&c->web, buf_str(&seed_uri), &tracks, err);
    if (result != status_ok) client_reason(err, &why);
    if (result == status_ok) {
        struct spt_player_request start = {.kind = spt_player_start_playback, .start = {.some = true}};
        start.start.value.is_uris = true;
        for (size_t i = 0; i < tracks.items.len; i++) {
            struct buf *uri = DECL_PUSH(start.start.value.uris, c->a);
            buf_init(uri, c->a);
            spt_id_uri(uri, spt_id_track, buf_str(&tracks.items.items[i].id.id));
        }
        spt_state_lock(s);
        spt_show_radio_page(s, buf_str(&seed_uri), buf_str(&seed_name), tracks.items.items, tracks.items.len,
                            has_source, source_playlist);
        bool has = s->player.has_buffered;
        struct spt_playback_metadata playback = {0};
        if (has) client_metadata_copy(&s->player.buffered, &playback, c->a);
        struct spt_saved_radio radio = {0};
        const bool kept = c->keep.radio != nullptr && client_radio_of(s, &start, &radio, c->a);
        spt_state_unlock(s);
        spt_loads_answered(&s->loads, buf_str(&key), STR(""), client_now());
        result = spt_client_handle_player(c, &start, &has, &playback, err);
        if (kept && result == status_ok) client_radio_started(c, &radio);
        decl_drop(&spt_saved_radio_decl, &radio);
        if (result == status_ok) {
            spt_state_lock(s);
            if (s->player.has_buffered) spt_playback_metadata_drop(&s->player.buffered);
            s->player.has_buffered = has;
            s->player.buffered = has ? playback : (struct spt_playback_metadata){0};
            spt_session_record_start(&s->session, &start.start.value);
            spt_state_unlock(s);
        } else if (has) {
            spt_playback_metadata_drop(&playback);
        }
        decl_drop(&spt_player_request_decl, &start);
        decl_drop(&spt_track_list_decl, &tracks);
    } else {
        spt_loads_answered(&s->loads, buf_str(&key), buf_str(&why), client_now());
    }
    buf_drop(&why);
    buf_drop(&key);
    buf_drop(&seed_uri);
    buf_drop(&seed_name);
    return result;
}

STATUS static enum status client_random_track_radio(struct spt_client *c, str playlist_id, struct error *err) {
    struct spt_state *s = c->state;
    struct buf source;
    buf_init(&source, c->a);
    spt_id_uri(&source, spt_id_playlist, playlist_id);
    // a page right away, saying the radio is being built, while a song is picked
    struct spt_tracks_id pending = {0};
    buf_init(&pending.uri, c->a);
    buf_format(&pending.uri, "radio:pending:%.*s", (int)source.len, source.ptr);
    buf_init(&pending.kind, c->a);
    buf_put(&pending.kind, STR("radio"));
    spt_state_lock(s);
    client_open_tracks_page(s, &pending);
    spt_state_unlock(s);
    struct spt_track seed;
    enum status picked = spt_web_random_playlist_track(&c->web, playlist_id, &seed, err);
    spt_state_lock(s);
    struct spt_page *top = spt_ui_current_page(&s->ui);
    if (top->context.some && top->context.value.context_page_type.browsing) {
        const struct spt_context_id *shown = &top->context.value.context_page_type.id;
        if (shown->tracks.some && str_eq(buf_str(&shown->tracks.value.uri), buf_str(&pending.uri)) &&
            str_eq(buf_str(&shown->tracks.value.kind), buf_str(&pending.kind)) && s->ui.screen.history.len > 1) {
            s->ui.screen.history.len--;
            decl_drop(&spt_page_decl, &s->ui.screen.history.items[s->ui.screen.history.len]);
        }
    }
    spt_state_unlock(s);
    decl_drop(&spt_tracks_id_decl, &pending);
    enum status result = picked;
    if (picked == status_ok) {
        result = client_track_radio(c, &seed, true, buf_str(&source), err);
        decl_drop(&spt_track_decl, &seed);
    }
    buf_drop(&source);
    return result;
}

// --- Playlists and the library ---------------------------------------------------------------------

// The playlist is fetched again the next time it's shown.
static void client_forget_playlist(struct spt_client *c, str playlist_id) {
    struct buf key;
    buf_init(&key, c->a);
    spt_id_uri(&key, spt_id_playlist, playlist_id);
    spt_state_lock(c->state);
    spt_cache_remove(&c->state->data.caches.context, buf_str(&key));
    spt_state_unlock(c->state);
    buf_drop(&key);
}

STATUS static enum status client_add_to_playlist(struct spt_client *c, str playlist_id, str uri, struct error *err) {
    bool there = false;
    if (spt_web_playlist_add(&c->web, playlist_id, uri, &there, err) != status_ok) return status_failed;
    if (there) {
        spt_problem_show_for(spt_problem_command, STR("It is in that playlist already"), CLIENT_COMMAND_FAILURE_SHOWN_MS);
        return status_ok;
    }
    client_forget_playlist(c, playlist_id);
    return status_ok;
}

STATUS static enum status client_delete_from_playlist(struct spt_client *c, str playlist_id, str track_id,
                                                      struct error *err) {
    struct buf uri;
    buf_init(&uri, c->a);
    spt_id_uri(&uri, spt_id_track, track_id);
    enum status result = spt_web_playlist_remove(&c->web, playlist_id, buf_str(&uri), err);
    buf_drop(&uri);
    if (result != status_ok) client_forget_playlist(c, playlist_id); // the page has left it out already
    return result;
}

STATUS static enum status client_reorder(struct spt_client *c, const struct spt_client_request *r, struct error *err) {
    str playlist_id = buf_str(&r->id);
    // The page it went by is let go, as after a refused change before it: its places would be another song's.
    struct buf uri;
    buf_init(&uri, c->a);
    spt_id_uri(&uri, spt_id_playlist, playlist_id);
    spt_state_lock(c->state);
    const struct spt_context *page = spt_cache_get(&c->state->data.caches.context, buf_str(&uri), client_now());
    const bool stands = page != nullptr && page->kind == spt_context_playlist && page->playlist.page == r->page;
    spt_state_unlock(c->state);
    buf_drop(&uri);
    if (!stands) {
        error_set(err, "the playlist is being read anew");
        return status_failed;
    }
    str snapshot = r->snapshot_id.some ? buf_str(&r->snapshot_id.value) : (str){0};
    const enum status result =
        spt_web_playlist_reorder(&c->web, playlist_id, r->insert_index, r->range_start,
                                 r->range_length.some ? &r->range_length.value : nullptr,
                                 r->snapshot_id.some ? &snapshot : nullptr, err);
    if (result != status_ok) client_forget_playlist(c, playlist_id); // the page has moved it already
    return result;
}

// Puts a copy of value first in a list of its type.
#define CLIENT_PUT_FIRST(list, type, value, a)                                                                         \
    do {                                                                                                               \
        (void)DECL_PUSH((list), (a));                                                                                  \
        memmove(&(list).items[1], &(list).items[0], ((list).len - 1) * sizeof(list).items[0]);                         \
        client_copy(&type##_decl, (value), &(list).items[0], (a));                                                     \
    } while (0)

// A song he likes is known as liked from now on; news: it wasn't before (it can have been without being known here, as
// while the liked tracks were never read). Under the lock.
static void client_note_liked(struct spt_client *c, const struct spt_track *track, bool news) {
    struct spt_user_data *data = &c->state->data.user_data;
    if (!news && spt_user_data_is_liked(data, track)) return;
    struct spt_track liked = *track; // its texts stay the track's
    liked.added_at = (uint64_t)platform_unix_ms() / 1000;
    spt_user_data_save_track(data, &liked);
    client_store(c, spt_file_cache_saved_tracks, "saved tracks");
    if (!news || c->liked == nullptr) return;
    CLIENT_PUT_FIRST(c->liked->items, spt_track, &liked, c->a);
    c->liked->items.items[0].added_at = liked.added_at;
}

STATUS static enum status client_add_to_library(struct spt_client *c, const struct spt_context *item,
                                                struct error *err) {
    struct spt_state *s = c->state;
    struct buf uri;
    buf_init(&uri, c->a);
    switch (item->kind) {
    case spt_context_tracks:
        if (item->tracks.len == 0) {
            error_set(err, "no track to save");
            buf_drop(&uri);
            return status_failed;
        }
        spt_id_uri(&uri, spt_id_track, buf_str(&item->tracks.items[0].id.id));
        break;
    case spt_context_album: spt_id_uri(&uri, spt_id_album, buf_str(&item->album.id.id)); break;
    case spt_context_artist: spt_id_uri(&uri, spt_id_artist, buf_str(&item->artist.id.id)); break;
    case spt_context_playlist: spt_id_uri(&uri, spt_id_playlist, buf_str(&item->playlist.id.id)); break;
    case spt_context_show: spt_id_uri(&uri, spt_id_show, buf_str(&item->show.id.id)); break;
    }
    // a playlist is followed only with a user to follow it
    if (item->kind == spt_context_playlist) {
        spt_state_lock(s);
        bool signed_in = s->data.user_data.user.some;
        spt_state_unlock(s);
        if (!signed_in) {
            buf_drop(&uri);
            return status_ok;
        }
    }
    bool contains = false;
    enum status result = spt_web_library_contains(&c->web, buf_str(&uri), &contains, err);
    if (result == status_ok && !contains) result = spt_web_library_add(&c->web, buf_str(&uri), err);
    if (result == status_ok && (!contains || item->kind == spt_context_tracks)) {
        spt_state_lock(s);
        struct spt_user_data *data = &s->data.user_data;
        switch (item->kind) {
        case spt_context_tracks: client_note_liked(c, &item->tracks.items[0], !contains); break;
        case spt_context_album: CLIENT_PUT_FIRST(data->saved_albums, spt_album, &item->album, s->a); break;
        case spt_context_artist: CLIENT_PUT_FIRST(data->followed_artists, spt_artist, &item->artist, s->a); break;
        case spt_context_show: CLIENT_PUT_FIRST(data->saved_shows, spt_show, &item->show, s->a); break;
        case spt_context_playlist: {
            (void)DECL_PUSH(data->playlists, s->a);
            memmove(&data->playlists.items[1], &data->playlists.items[0],
                    (data->playlists.len - 1) * sizeof data->playlists.items[0]);
            data->playlists.items[0] = (struct spt_playlist_folder_item){.playlist.some = true};
            client_copy(&spt_playlist_decl, &item->playlist, &data->playlists.items[0].playlist.value, s->a);
            break;
        }
        }
        spt_state_unlock(s);
    }
    buf_drop(&uri);
    return result;
}

// Removes the items of a list whose id is id.
#define CLIENT_REMOVE_ID(list, type, wanted)                                                                           \
    do {                                                                                                               \
        size_t kept_ = 0;                                                                                              \
        for (size_t i_ = 0; i_ < (list).len; i_++) {                                                                   \
            if (str_eq(buf_str(&(list).items[i_].id.id), (wanted))) {                                                  \
                decl_drop(&type##_decl, &(list).items[i_]);                                                            \
            } else {                                                                                                   \
                (list).items[kept_++] = (list).items[i_];                                                              \
            }                                                                                                          \
        }                                                                                                              \
        (list).len = kept_;                                                                                            \
    } while (0)

STATUS static enum status client_delete_from_library(struct spt_client *c, const struct spt_item_id *id,
                                                     struct error *err) {
    struct spt_state *s = c->state;
    struct spt_user_data *data = &s->data.user_data;
    struct buf uri;
    buf_init(&uri, c->a);
    enum status result = status_ok;
    if (id->track.some) {
        spt_id_uri(&uri, spt_id_track, buf_str(&id->track.value.id));
        result = spt_web_library_remove(&c->web, buf_str(&uri), err);
        if (result == status_ok) {
            spt_state_lock(s);
            spt_user_data_unsave_track(data, buf_str(&uri));
            if (c->liked != nullptr) CLIENT_REMOVE_ID(c->liked->items, spt_track, buf_str(&id->track.value.id));
            client_store(c, spt_file_cache_saved_tracks, "saved tracks");
            spt_state_unlock(s);
        }
        buf_drop(&uri);
        return result;
    }
    // each leaves the list here once Spotify has let it go, so a failure loses nothing from sight
    if (id->album.some) spt_id_uri(&uri, spt_id_album, buf_str(&id->album.value.id));
    else if (id->artist.some) spt_id_uri(&uri, spt_id_artist, buf_str(&id->artist.value.id));
    else if (id->playlist.some) spt_id_uri(&uri, spt_id_playlist, buf_str(&id->playlist.value.id));
    else if (id->show.some) spt_id_uri(&uri, spt_id_show, buf_str(&id->show.value.id));
    if (uri.len == 0) {
        error_set(err, "no item to remove");
        result = status_failed;
    } else {
        result = spt_web_library_remove(&c->web, buf_str(&uri), err);
    }
    buf_drop(&uri);
    if (result != status_ok) return result;
    spt_state_lock(s);
    if (id->album.some) {
        CLIENT_REMOVE_ID(data->saved_albums, spt_album, buf_str(&id->album.value.id));
    } else if (id->artist.some) {
        CLIENT_REMOVE_ID(data->followed_artists, spt_artist, buf_str(&id->artist.value.id));
    } else if (id->playlist.some) {
        str playlist_id = buf_str(&id->playlist.value.id);
        size_t kept = 0;
        for (size_t i = 0; i < data->playlists.len; i++) {
            struct spt_playlist_folder_item *item = &data->playlists.items[i];
            if (item->playlist.some && str_eq(buf_str(&item->playlist.value.id.id), playlist_id)) {
                decl_drop(&spt_playlist_folder_item_decl, item);
            } else {
                data->playlists.items[kept++] = *item;
            }
        }
        data->playlists.len = kept;
    } else if (id->show.some) {
        CLIENT_REMOVE_ID(data->saved_shows, spt_show, buf_str(&id->show.value.id));
    }
    spt_state_unlock(s);
    return status_ok;
}

STATUS static enum status client_create_playlist(struct spt_client *c, const struct spt_client_request *r,
                                                 struct error *err) {
    struct spt_playlist playlist;
    if (spt_web_create_playlist(&c->web, buf_str(&r->text), r->flag, r->collab, buf_str(&r->desc), &playlist, err) !=
        status_ok) {
        return status_failed;
    }
    spt_log(spt_log_info, "new playlist (name=%.*s,id=%.*s) was successfully created", (int)playlist.name.len,
            playlist.name.ptr, (int)playlist.id.id.len, playlist.id.id.ptr);
    struct spt_state *s = c->state;
    spt_state_lock(s);
    struct spt_user_data *data = &s->data.user_data;
    (void)DECL_PUSH(data->playlists, s->a);
    memmove(&data->playlists.items[1], &data->playlists.items[0],
            (data->playlists.len - 1) * sizeof data->playlists.items[0]);
    data->playlists.items[0] = (struct spt_playlist_folder_item){.playlist = {.some = true, .value = playlist}};
    spt_state_unlock(s);
    return status_ok;
}

// --- Handling a request ----------------------------------------------------------------------------

STATUS static enum status client_lyrics(struct spt_client *c, str track_id, struct error *err) {
    struct spt_state *s = c->state;
    struct buf uri;
    buf_init(&uri, c->a);
    spt_id_uri(&uri, spt_id_track, track_id);
    spt_state_lock(s);
    bool cached = spt_cache_get(&s->data.caches.lyrics, buf_str(&uri), client_now()) != nullptr;
    spt_state_unlock(s);
    enum status result = status_ok;
    if (!cached) {
        struct spt_lyrics lyrics;
        result = spt_relay_lyrics(&c->relay, track_id, &lyrics, err);
        if (result == status_ok) {
            spt_state_lock(s);
            spt_cache_insert(&s->data.caches.lyrics, buf_str(&uri), &lyrics, SPT_TTL_MS, client_now());
            spt_state_unlock(s);
            decl_drop(&spt_lyrics_decl, &lyrics);
        }
    }
    buf_drop(&uri);
    return result;
}

STATUS static enum status client_search(struct spt_client *c, str query, struct error *err) {
    struct spt_search_results results;
    enum status result = spt_web_search(&c->web, query, &results, err);
    spt_state_lock(c->state);
    if (result == status_ok) {
        spt_search_complete(&c->state->data.caches, query, &results, client_now());
    } else {
        spt_search_fail(&c->state->data.caches, query, client_now());
    }
    spt_state_unlock(c->state);
    if (result == status_ok) decl_drop(&spt_search_results_decl, &results);
    return result;
}

STATUS static enum status client_album_to_queue(struct spt_client *c, str album_id, struct error *err) {
    struct spt_context album;
    if (spt_web_album_context(&c->web, album_id, &album, err) != status_ok) return status_failed;
    enum status result = status_ok;
    struct buf uri;
    buf_init(&uri, c->a);
    for (size_t i = 0; i < album.tracks.len && result == status_ok; i++) {
        buf_clear(&uri);
        spt_id_uri(&uri, spt_id_track, buf_str(&album.tracks.items[i].id.id));
        result = spt_web_add_to_queue(&c->web, buf_str(&uri), nullptr, err);
    }
    buf_drop(&uri);
    decl_drop(&spt_context_decl, &album);
    return result;
}

// Spotify's page opened in this PC's browser, and what it gives handed to the session; then the library, which was away.
STATUS static enum status client_approve(struct spt_client *c, struct error *err) {
    struct spt_approval approval;
    if (spt_approval_ask(&approval, c->relay.stop, err) != status_ok) return status_failed;
    enum status result = status_ok;
    if (approval.code.len > 0) { // else the page was opened anew, by a later ask
        result = spt_relay_approve(&c->relay, &approval, err);
        struct spt_client_request library = {.kind = spt_request_refresh_library};
        if (result == status_ok) spt_client_send(c, &library);
    }
    decl_drop(&spt_approval_decl, &approval);
    return result;
}

STATUS enum status spt_client_handle(struct spt_client *c, const struct spt_client_request *r, struct error *err) {
    struct spt_state *s = c->state;
    uint64_t started = client_now();
    enum status result = status_ok;
    switch (r->kind) {
    case spt_request_get_browse_categories: {
        struct spt_categories categories;
        result = spt_web_browse_categories(&c->web, &categories, err);
        if (result == status_ok) {
            spt_state_lock(s);
            struct spt_browse_data *browse = &s->data.browse;
            client_swap_lists(&browse->categories.value, &categories.items);
            browse->categories.some = true;
            decl_drop(&spt_categories_decl, &categories);
            spt_state_unlock(s);
        }
        break;
    }
    case spt_request_get_browse_category_playlists: {
        if (!r->category.some) {
            error_set(err, "no category");
            return status_failed;
        }
        str category_id = buf_str(&r->category.value.id);
        struct spt_playlist_list playlists;
        result = spt_web_browse_category_playlists(&c->web, category_id, &playlists, err);
        if (result == status_ok) {
            spt_state_lock(s);
            typeof(s->data.browse.category_playlists) *map = &s->data.browse.category_playlists;
            size_t at = 0;
            while (at < map->len && str_compare(buf_str(&map->items[at].key), category_id) < 0) at++;
            if (at < map->len && str_eq(buf_str(&map->items[at].key), category_id)) {
                decl_drop(&spt_playlist_list_decl, &map->items[at].value);
            } else {
                (void)DECL_PUSH(*map, s->a);
                memmove(&map->items[at + 1], &map->items[at], (map->len - 1 - at) * sizeof map->items[0]);
                buf_init(&map->items[at].key, s->a);
                buf_put(&map->items[at].key, category_id);
            }
            map->items[at].value = playlists;
            spt_state_unlock(s);
        }
        break;
    }
    case spt_request_get_lyrics: result = client_lyrics(c, buf_str(&r->id), err); break;
    case spt_request_get_current_user: {
        struct spt_user user;
        result = spt_web_current_user(&c->web, &user, err);
        if (result == status_ok) {
            spt_state_lock(s);
            if (s->data.user_data.user.some) decl_drop(&spt_user_decl, &s->data.user_data.user.value);
            s->data.user_data.user.some = true;
            s->data.user_data.user.value = user;
            spt_state_unlock(s);
        }
        break;
    }
    case spt_request_player:
        if (!r->player.some) {
            error_set(err, "no player request");
            return status_failed;
        }
        result = client_player(c, &r->player.value, err);
        break;
    // a PC's playback and queue come from the session
    case spt_request_get_current_playback:
    case spt_request_get_current_user_queue: break;
    case spt_request_follow_session_playback:
        if (r->playback.some) result = client_follow(c, &r->playback.value, r->progress_ahead_ms, err);
        break;
    case spt_request_steer: result = client_steer(c, spt_client_request_action(r), buf_str(&r->text), err); break;
    case spt_request_mute_pc: result = spt_relay_mute(&c->relay, buf_str(&r->uri), r->flag, err); break;
    case spt_request_refresh_library: {
        result = spt_relay_refresh(&c->relay, err);
        if (result != status_ok) break;
        spt_state_lock(s);
        spt_memory_caches_drop(&s->data.caches);
        spt_memory_caches_init(&s->data.caches, s->a);
        spt_state_unlock(s);
        result = client_playlists(c, err);
        if (result == status_ok) result = client_followed_artists(c, err);
        if (result == status_ok) result = client_saved_albums(c, err);
        if (result == status_ok) result = client_saved_shows(c, err);
        if (result == status_ok) {
            spt_loads_answered(&s->loads, STR(SPT_LOAD_PLAYLISTS), STR(""), client_now());
            spt_loads_answered(&s->loads, STR(SPT_LOAD_ARTISTS), STR(""), client_now());
            spt_loads_answered(&s->loads, STR(SPT_LOAD_ALBUMS), STR(""), client_now());
        }
        break;
    }
    case spt_request_approve: result = client_approve(c, err); break;
    case spt_request_get_user_playlists: result = client_playlists(c, err); break;
    case spt_request_get_user_followed_artists: result = client_followed_artists(c, err); break;
    case spt_request_get_user_saved_albums: result = client_saved_albums(c, err); break;
    case spt_request_get_user_saved_shows: result = client_saved_shows(c, err); break;
    case spt_request_start_random_track_radio: result = client_random_track_radio(c, buf_str(&r->id), err); break;
    case spt_request_get_context:
        if (!r->context.some) {
            error_set(err, "no context");
            return status_failed;
        }
        result = client_get_context(c, &r->context.value, r->number, err);
        break;
    case spt_request_search: result = client_search(c, buf_str(&r->text), err); break;
    case spt_request_add_playable_to_queue: result = spt_web_add_to_queue(&c->web, buf_str(&r->uri), nullptr, err); break;
    case spt_request_add_playable_to_playlist:
        result = client_add_to_playlist(c, buf_str(&r->id), buf_str(&r->uri), err);
        break;
    case spt_request_add_album_to_queue: result = client_album_to_queue(c, buf_str(&r->id), err); break;
    case spt_request_delete_track_from_playlist:
        result = client_delete_from_playlist(c, buf_str(&r->id), buf_str(&r->uri), err);
        break;
    case spt_request_add_to_library:
        if (!r->item.some) {
            error_set(err, "no item");
            return status_failed;
        }
        result = client_add_to_library(c, &r->item.value, err);
        break;
    case spt_request_delete_from_library:
        if (!r->item_id.some) {
            error_set(err, "no item");
            return status_failed;
        }
        result = client_delete_from_library(c, &r->item_id.value, err);
        break;
    case spt_request_reorder_playlist_items: result = client_reorder(c, r, err); break;
    case spt_request_create_playlist: result = client_create_playlist(c, r, err); break;
    case spt_request_show_saved_radio: {
        if (!c->relay.own) {
            spt_show_saved_radio_page(s);
            break;
        }
        struct error why;
        if (spt_client_keep_watch(c, &why) != status_ok) {
            spt_log(spt_log_warn, "The session's changes on the other PCs aren't followed: %s", why.text);
        }
        result = spt_client_take_session(c, true, err);
        break;
    }
    case spt_request_take_session: result = spt_client_take_session(c, false, err); break;
    case spt_request_keep_continue_mode: {
        spt_state_lock(s);
        const enum spt_continue_mode mode = s->session.session.continue_mode;
        spt_state_unlock(s);
        if (c->keep.mode != nullptr) result = c->keep.mode(c->keep.ctx, mode, err);
        break;
    }
    }
    if (result == status_ok) {
        spt_log(spt_log_info, "Successfully handled the client request, took: %llums",
                (unsigned long long)(client_now() - started));
    }
    return result;
}

// --- The request loop ----------------------------------------------------------------------------------

static void client_work_on(struct spt_client *c, struct platform_queue *queue) {
    struct spt_client_request *r = nullptr;
    while (platform_queue_recv(queue, (void *)&r)) {
        struct spt_state *s = c->state;
        str action = spt_client_request_action(r);
        struct buf debug;
        buf_init(&debug, c->a);
        decl_json_write(&spt_client_request_decl, r, decl_json_compact, &debug);
        spt_state_lock(s);
        const uint64_t id = r->number = spt_request_start(&s->requests, buf_str(&debug), action);
        spt_state_unlock(s);
        buf_drop(&debug);
        struct error err;
        bool failed = spt_client_handle(c, r, &err) != status_ok;
        struct buf key, reason;
        buf_init(&key, c->a);
        buf_init(&reason, c->a);
        if (failed) client_reason(&err, &reason);
        if (failed && client_changes(r->kind) && str_starts_with(client_cause(&err), STR(SPT_RELAY_UNANSWERED))) {
            buf_put(&reason, STR("; it may have gone through all the same"));
        }
        if (client_load_key(r, &key)) spt_loads_answered(&s->loads, buf_str(&key), buf_str(&reason), client_now());
        if (failed) {
            spt_log(spt_log_error, "Failed to handle client request: %s", err.text);
            if (action.len > 0) {
                struct buf text;
                buf_init(&text, c->a);
                buf_format(&text, "Couldn't %.*s: %.*s", (int)action.len, action.ptr, (int)reason.len, reason.ptr);
                spt_problem_show_for(spt_problem_command, buf_str(&text), CLIENT_COMMAND_FAILURE_SHOWN_MS);
                buf_drop(&text);
            }
        }
        buf_drop(&reason);
        buf_drop(&key);
        if (client_changes(r->kind)) {
            if (!failed || !atomic_load(&c->stopping)) spt_changes_over(&s->changes, action); // else no window is left to say it
            atomic_fetch_sub(&c->changing, 1);
            retry_ready_tell(c->changed);
        }
        spt_state_lock(s);
        spt_request_finish(&s->requests, id, failed, failed ? str_from(err.text) : (str){0});
        spt_state_unlock(s);
        decl_drop(&spt_client_request_decl, r);
        alloc_c_free(c->a, r, ALLOC_SITE);
    }
}

static void client_work(void *arg) {
    struct spt_client *c = arg;
    client_work_on(c, c->queue);
}

static void client_lane_work(void *arg) {
    const struct spt_client_lane *l = arg;
    client_work_on(l->client, l->queue);
}

STATUS enum status spt_client_start(struct spt_client *c, size_t workers, struct error *err) {
    c->queue = platform_queue_new(c->a, sizeof(struct spt_client_request *));
    c->workers = (struct platform_thread **)alloc_c_malloc(c->a, workers * sizeof c->workers[0], ALLOC_SITE);
    for (size_t i = 0; i < spt_lane_count; i++) {
        c->lanes[i] = (struct spt_client_lane){.client = c,
                                               .queue = platform_queue_new(c->a, sizeof(struct spt_client_request *))};
    }
    for (size_t i = 0; i < spt_lane_count; i++) {
        struct spt_client_lane *l = &c->lanes[i];
        if (platform_thread_start(client_lane_work, l, 0, "spt client lane", &l->worker, err) != status_ok) {
            l->worker = nullptr;
            spt_client_stop(c);
            return status_failed;
        }
    }
    for (size_t i = 0; i < workers; i++) {
        if (platform_thread_start(client_work, c, 0, "spt client", &c->workers[i], err) != status_ok) {
            spt_client_stop(c);
            return status_failed;
        }
        c->worker_count++;
    }
    return status_ok;
}

// The lane of what goes through in the order it was asked for, or the queue all other workers take from.
static struct platform_queue *client_queue_of(const struct spt_client *c, enum spt_client_request_kind kind) {
    // a pause, never behind the pages all the workers wait for
    if (kind == spt_request_player || kind == spt_request_steer || kind == spt_request_mute_pc) {
        return c->lanes[spt_lane_player].queue;
    }
    if (kind == spt_request_add_playable_to_queue || kind == spt_request_add_album_to_queue) {
        return c->lanes[spt_lane_queue].queue;
    }
    if (kind == spt_request_delete_track_from_playlist || kind == spt_request_reorder_playlist_items) {
        return c->lanes[spt_lane_playlists].queue;
    }
    return c->queue;
}

void spt_client_send(struct spt_client *c, struct spt_client_request *r) {
    struct spt_client_request *owned = alloc_c_malloc(c->a, sizeof *owned, ALLOC_SITE);
    *owned = *r;
    *r = (struct spt_client_request){0};
    // counted before it goes, since a worker may be done with it at once
    const bool changes = client_changes(owned->kind);
    struct buf key;
    buf_init(&key, c->a);
    const bool loads = client_load_key(owned, &key);
    const str action = spt_client_request_action(owned);
    if (changes) {
        atomic_fetch_add(&c->changing, 1);
        spt_changes_asked(&c->state->changes, action);
    }
    if (loads) spt_loads_asked(&c->state->loads, buf_str(&key));
    struct platform_queue *to = client_queue_of(c, owned->kind);
    if (to == nullptr || !platform_queue_send(to, (void *)&owned)) {
        if (changes) {
            atomic_fetch_sub(&c->changing, 1);
            spt_changes_over(&c->state->changes, action);
        }
        if (loads) spt_loads_answered(&c->state->loads, buf_str(&key), STR(""), client_now());
        decl_drop(&spt_client_request_decl, owned);
        alloc_c_free(c->a, owned, ALLOC_SITE);
    }
    buf_drop(&key);
}

// Whether everything he asked for last is done.
static bool client_changes_done(void *context) {
    struct spt_client *c = context;
    return atomic_load(&c->changing) == 0;
}

void spt_client_stop(struct spt_client *c) {
    if (c->queue == nullptr) return;
    atomic_store(&c->stopping, true);
    platform_queue_close(c->queue);
    for (size_t i = 0; i < spt_lane_count; i++) platform_queue_close(c->lanes[i].queue);
    struct error late;
    if (retry_ready_wait(c->changed, STR("what was asked for last"), CLIENT_LAST_CHANGES_MS, nullptr,
                         client_changes_done, c, &late) != status_ok) {
        spt_log(spt_log_warn, "spt ends with the session still to answer: %s", late.text);
    }
    spt_relay_stop(&c->relay);
    for (size_t i = 0; i < c->worker_count; i++) platform_thread_join(c->workers[i]);
    for (size_t i = 0; i < spt_lane_count; i++) {
        if (c->lanes[i].worker != nullptr) platform_thread_join(c->lanes[i].worker);
        platform_queue_unref(c->lanes[i].queue);
        c->lanes[i] = (struct spt_client_lane){};
    }
    // the queue outlasts the follow, which sends to it (closed, it takes nothing)
    if (c->keep_follow != nullptr) spt_last_session_follow_end(c->keep_follow);
    c->keep_follow = nullptr;
    if (c->workers != nullptr) alloc_c_free(c->a, (void *)c->workers, ALLOC_SITE);
    platform_queue_unref(c->queue);
    c->queue = nullptr;
    c->workers = nullptr;
    c->worker_count = 0;
}

// --- The page-change watcher -----------------------------------------------------------------------

static void client_send_kind(struct spt_client *c, enum spt_client_request_kind kind) {
    struct spt_client_request r = {.kind = kind};
    spt_client_send(c, &r);
}

// A radio page's tracks are the radio playing, which the session keeps: put back when the cache
// has let them go, since a radio page is never fetched again. Under the lock.
static void client_restore_radio_tracks(struct spt_state *s, str uri, uint64_t now_ms) {
    if (spt_cache_get(&s->data.caches.context, uri, now_ms) != nullptr) return;
    const struct spt_saved_session *saved = &s->session.session;
    if (!saved->radio.some || !str_eq(buf_str(&saved->radio.value.uri), uri)) return;
    struct spt_context context = {.kind = spt_context_tracks};
    for (size_t i = 0; i < saved->radio.value.tracks.len; i++) {
        client_copy(&spt_track_decl, &saved->radio.value.tracks.items[i], DECL_PUSH(context.tracks, s->a), s->a);
    }
    buf_init(&context.desc, s->a);
    buf_put(&context.desc, buf_str(&saved->radio.value.kind));
    spt_cache_insert(&s->data.caches.context, uri, &context, SPT_TTL_MS, now_ms);
    decl_drop(&spt_context_decl, &context);
}

// The library's part asked for, the first time or once its failure is old enough.
static void client_library_part(struct spt_client *c, enum spt_client_request_kind kind, str key, bool first,
                                uint64_t now_ms) {
    struct spt_loads *l = &c->state->loads;
    if (first || (spt_loads_failed(l, key, nullptr) && spt_loads_due(l, key, now_ms))) client_send_kind(c, kind);
}

// The search page's results, when they aren't here: another PC's page or an earlier run's, their hour over, or a
// search that failed. Under the lock.
static bool client_search_page(struct spt_state *s, const struct spt_search_variant *v, struct spt_client_request *out,
                               uint64_t now_ms) {
    str query = buf_str(&v->current_query);
    if (query.len == 0) return false;
    struct buf key;
    buf_init(&key, s->a);
    buf_put(&key, STR(SPT_LOAD_SEARCH));
    buf_put(&key, query);
    bool send = spt_loads_due(&s->loads, buf_str(&key), now_ms) && spt_search_begin(&s->data.caches, query, now_ms);
    buf_drop(&key);
    if (!send) return false;
    out->kind = spt_request_search;
    buf_init(&out->text, s->a);
    buf_put(&out->text, query);
    return true;
}

// The browse page's categories, or a category's playlists, when they aren't here. Under the lock.
static bool client_browse_page(struct spt_state *s, const struct spt_browse_page *v, struct spt_client_request *out,
                               uint64_t now_ms) {
    if (v->category_list.some) {
        out->kind = spt_request_get_browse_categories;
        return !s->data.browse.categories.some && spt_loads_due(&s->loads, STR(SPT_LOAD_CATEGORIES), now_ms);
    }
    if (!v->category_playlist_list.some) return false;
    const struct spt_category *category = &v->category_playlist_list.value.category;
    for (size_t i = 0; i < s->data.browse.category_playlists.len; i++) {
        if (str_eq(buf_str(&s->data.browse.category_playlists.items[i].key), buf_str(&category->id))) return false;
    }
    struct buf key;
    buf_init(&key, s->a);
    buf_put(&key, STR(SPT_LOAD_CATEGORY));
    buf_put(&key, buf_str(&category->id));
    bool send = spt_loads_due(&s->loads, buf_str(&key), now_ms);
    buf_drop(&key);
    if (!send) return false;
    out->kind = spt_request_get_browse_category_playlists;
    out->category.some = true;
    client_copy(&spt_category_decl, category, &out->category.value, s->a);
    return true;
}

// The lyrics of the page's song asked for, when they aren't here. Under the lock.
static bool client_lyrics_page(struct spt_state *s, const struct spt_lyrics_variant *v, str track_id,
                               struct spt_client_request *out, uint64_t now_ms) {
    str uri = buf_str(&v->track_uri);
    if (spt_cache_get(&s->data.caches.lyrics, uri, now_ms) != nullptr || !spt_loads_due(&s->loads, uri, now_ms)) {
        return false;
    }
    out->kind = spt_request_get_lyrics;
    buf_init(&out->id, s->a);
    buf_put(&out->id, track_id);
    return true;
}

uint64_t spt_client_page_events(struct spt_client *c, bool settled, bool visualization_shown, uint64_t now_ms) {
    struct spt_state *s = c->state;
    uint64_t next = spt_loads_next(&s->loads, now_ms);
    spt_state_lock(s);
    // whose library it is, which the playlists that can be changed hang on: Spotify was away when it was asked
    const bool known = s->data.user_data.user.some;
    spt_state_unlock(s);
    if (!known && spt_loads_due(&s->loads, STR(SPT_LOAD_USER), now_ms)) client_send_kind(c, spt_request_get_current_user);
    spt_state_lock(s);
    struct spt_page *page = spt_ui_current_page(&s->ui);
    struct spt_client_request request = {0};
    bool send = false;
    if (page->context.some) {
        struct spt_context_variant *v = &page->context.value;
        struct spt_context_id expected = {0};
        bool has_expected = false;
        if (v->context_page_type.browsing) {
            spt_context_id_copy(&expected, &v->context_page_type.id, s->a);
            has_expected = true;
        } else {
            has_expected = spt_player_playing_context(&s->player, &expected, s->a);
        }
        bool same = v->id.some == has_expected && (!has_expected || spt_context_id_eq(&v->id.value, &expected));
        bool new_id = !same;
        if (new_id) {
            if (v->id.some) decl_drop(&spt_context_id_decl, &v->id.value);
            if (v->state.some) decl_drop(&spt_context_page_state_decl, &v->state.value);
            v->id.some = has_expected;
            v->id.value = expected;
            expected = (struct spt_context_id){0};
            v->state.some = has_expected;
            v->state.value = (struct spt_context_page_state){0};
            if (has_expected) spt_context_page_state_new(&v->state.value, spt_context_id_kind(&v->id.value));
        } else if (has_expected) {
            decl_drop(&spt_context_id_decl, &expected);
        }
        if (v->id.some) {
            bool tracks = spt_context_id_kind(&v->id.value) == spt_context_tracks;
            if (tracks) client_restore_radio_tracks(s, buf_str(&v->id.value.tracks.value.uri), now_ms);
            struct buf uri;
            buf_init(&uri, s->a);
            spt_context_id_uri(&uri, &v->id.value);
            // What the page shows is asked for again as its hour is over, before a key finds it gone.
            const uint64_t ends = spt_cache_ends(&s->data.caches.context, buf_str(&uri), now_ms);
            next = ends != 0 && ends < next ? ends : next;
            // a radio's page while a song is picked for it isn't asked for; one of an earlier run waits for the
            // saved radio, which may be it, before its tracks are made anew
            bool radio = str_starts_with(buf_str(&uri), STR("radio:"));
            bool ask = ends == 0 && spt_loads_due(&s->loads, buf_str(&uri), now_ms) &&
                       !str_starts_with(buf_str(&uri), STR("radio:pending:")) &&
                       !(radio && spt_loads_awaited(&s->loads, STR(SPT_LOAD_SAVED_RADIO)));
            buf_drop(&uri);
            const uint64_t open_ms = c->last_get_context_ms + CLIENT_CONTEXT_REFRESH_THROTTLE_MS + 1;
            if (ask && !new_id && now_ms < open_ms) {
                next = open_ms < next ? open_ms : next;
            } else if (ask) {
                request.kind = spt_request_get_context;
                request.context.some = true;
                spt_context_id_copy(&request.context.value, &v->id.value, s->a);
                send = true;
                c->last_get_context_ms = now_ms;
            }
        }
    } else if (page->library.some) {
        // a PC starts from the library's copy on disk and refreshes it the first time the page is
        // seen (the visualization covers it until switched off); a part that failed is asked for again
        if (settled && !visualization_shown) {
            const bool first = !c->library_loaded;
            c->library_loaded = true;
            spt_state_unlock(s);
            client_library_part(c, spt_request_get_user_playlists, STR(SPT_LOAD_PLAYLISTS), first, now_ms);
            client_library_part(c, spt_request_get_user_saved_albums, STR(SPT_LOAD_ALBUMS), first, now_ms);
            client_library_part(c, spt_request_get_user_followed_artists, STR(SPT_LOAD_ARTISTS), first, now_ms);
            return next;
        }
    } else if (page->search.some) {
        send = client_search_page(s, &page->search.value, &request, now_ms);
        const uint64_t ends = spt_cache_ends(&s->data.caches.search, buf_str(&page->search.value.current_query), now_ms);
        next = ends != 0 && ends < next ? ends : next;
    } else if (page->browse.some) {
        send = client_browse_page(s, &page->browse.value.state, &request, now_ms);
    } else if (page->lyrics.some) {
        struct spt_lyrics_variant *v = &page->lyrics.value;
        const struct spt_playable *item = spt_player_currently_playing(&s->player);
        bool song = item != nullptr && item->kind == spt_playable_track && item->track.id.id.len > 0;
        struct buf playing;
        buf_init(&playing, s->a);
        if (song) spt_id_uri(&playing, spt_id_track, buf_str(&item->track.id.id));
        // by its id: two songs of one name have each their own lyrics
        if (song && !str_eq(buf_str(&playing), buf_str(&v->track_uri))) {
            const struct spt_track *t = &item->track;
            spt_log(spt_log_info,
                    "Currently playing track \"%.*s\" is different from the track \"%.*s\" shown up in the lyrics "
                    "page. Fetching new track's lyrics...",
                    (int)t->name.len, t->name.ptr, (int)v->track.len, v->track.ptr);
            buf_clear(&v->track);
            buf_put(&v->track, buf_str(&t->name));
            buf_clear(&v->artists);
            for (size_t i = 0; i < t->artists.len; i++) {
                if (i > 0) buf_put(&v->artists, STR(", "));
                buf_put(&v->artists, buf_str(&t->artists.items[i].name));
            }
            buf_clear(&v->track_uri);
            buf_put(&v->track_uri, buf_str(&playing));
        }
        buf_drop(&playing);
        if (song) send = client_lyrics_page(s, v, buf_str(&item->track.id.id), &request, now_ms);
    }
    spt_state_unlock(s);
    if (send) spt_client_send(c, &request);
    return next;
}

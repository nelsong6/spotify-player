// A PC's side of the shared screen (screen/pc.rs).
#include "screen_pc.h"

#include "platform/core.h"
#include "platform/system.h"
#include "platform/text.h"
#include "utils.h"
#include "yyjson.h"

#include <string.h>

DECL_DESCRIBE(spt_pc_list, SPT_PC_LIST_FIELDS);

// How long the follower waits before trying the session again.
#define SCREEN_RECONNECT_MS ((uint64_t)2000)
// How often the PC in control checks for changes nothing announced, such as a page opened once its
// data arrived.
#define SCREEN_POLL_MS ((uint64_t)100)
// Bounds on the connection's waits: a connect, a write, and a read between checks for stopping.
#define SCREEN_DIAL_MS ((uint64_t)20000)
#define SCREEN_WRITE_MS ((uint64_t)5000)
#define SCREEN_READ_MS ((uint64_t)250)

// --- The link ------------------------------------------------------------------------------------------

void spt_screen_init_at(struct spt_screen_link *l, struct spt_state *state, struct spt_client *client, str host,
                        uint16_t port, str pc, struct allocator *a) {
    *l = (struct spt_screen_link){.a = a, .state = state, .client = client, .port = port};
    buf_init(&l->server, a);
    buf_put(&l->server, host);
    buf_init(&l->pc, a);
    buf_put(&l->pc, pc);
    platform_mutex_init(&l->lock);
}

void spt_screen_init(struct spt_screen_link *l, struct spt_state *state, struct spt_client *client,
                     struct allocator *a) {
    // cast_server's port is Snapcast's
    str server = buf_str(&state->configs->app.cast_server);
    size_t colon = server.len;
    while (colon > 0 && server.ptr[colon - 1] != ':') colon--;
    str host = colon > 0 ? str_slice(server, 0, colon - 1) : server;
    struct buf pc;
    buf_init(&pc, a);
    platform_hostname(&pc);
    spt_screen_init_at(l, state, client, host, SPT_SCREEN_PORT, buf_str(&pc), a);
    buf_drop(&pc);
}

// Swaps two lists of the same items (every list is a decl_list_layout).
static void screen_swap_lists(void *x, void *y) {
    struct decl_list_layout t;
    memcpy(&t, x, sizeof t);
    memcpy(x, y, sizeof t);
    memcpy(y, &t, sizeof t);
}

// A copy of a declared value, through its JSON.
static void screen_copy(const struct decl_type *type, const void *from, void *to, struct allocator *a) {
    struct buf json;
    buf_init(&json, a);
    decl_json_write(type, from, decl_json_compact, &json);
    struct error err;
    if (decl_json_read(type, buf_str(&json), to, a, &err) != status_ok) fault("a value didn't copy: %s", err.text);
    buf_drop(&json);
}

// Sends a message to the session, when connected (send). Under the link's lock.
STATUS static enum status screen_send_locked(struct spt_screen_link *l, str line, struct error *err) {
    if (!l->has_stream) return status_ok;
    size_t sent = 0;
    enum platform_stream_failure why;
    return platform_stream_write_within(l->stream, line, SCREEN_WRITE_MS, &sent, &why, err);
}

STATUS static enum status screen_send(struct spt_screen_link *l, str line, struct error *err) {
    platform_mutex_lock(&l->lock);
    enum status result = screen_send_locked(l, line, err);
    platform_mutex_unlock(&l->lock);
    return result;
}

bool spt_screen_is_settled(struct spt_screen_link *l) {
    platform_mutex_lock(&l->lock);
    bool settled = l->settled;
    platform_mutex_unlock(&l->lock);
    return settled;
}

bool spt_screen_is_locked(struct spt_screen_link *l) {
    platform_mutex_lock(&l->lock);
    bool locked = l->connected && !l->in_control;
    platform_mutex_unlock(&l->lock);
    return locked;
}

void spt_screen_session_problems(struct spt_screen_link *l, struct spt_problems *out, struct allocator *a) {
    platform_mutex_lock(&l->lock);
    screen_copy(&spt_problems_decl, &l->problems, out, a);
    platform_mutex_unlock(&l->lock);
}

void spt_screen_pcs(struct spt_screen_link *l, struct spt_pc_list *out, struct allocator *a) {
    platform_mutex_lock(&l->lock);
    screen_copy(&spt_pc_list_decl, &l->pcs, out, a);
    platform_mutex_unlock(&l->lock);
}

void spt_screen_follow_spotify(struct spt_screen_link *l) {
    struct buf line;
    buf_init(&line, l->a);
    spt_to_session_follow(&line);
    struct error err;
    if (screen_send(l, buf_str(&line), &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to ask the session to follow Spotify: %s", err.text);
    }
    buf_drop(&line);
}

void spt_screen_changed(struct spt_screen_link *l) {
    if (l->wake == nullptr) return;
    // a wake already waiting is enough (a channel of one)
    if (platform_queue_len(l->wake) == 0) (void)platform_queue_send(l->wake, &(bool){true});
}

void spt_screen_take_control(struct spt_screen_link *l) {
    struct buf line;
    buf_init(&line, l->a);
    spt_to_session_take(&line, buf_str(&l->pc));
    platform_mutex_lock(&l->lock);
    l->in_control = true;
    struct error err;
    if (screen_send_locked(l, buf_str(&line), &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to take control of the shared screen: %s", err.text);
    }
    platform_mutex_unlock(&l->lock);
    buf_drop(&line);
    spt_screen_changed(l);
}

void spt_screen_set_muted(struct spt_screen_link *l, const struct spt_pc *pc, bool muted) {
    if (str_eq(buf_str(&pc->id), buf_str(&l->pc))) {
        if (l->hooks.mute_here != nullptr) l->hooks.mute_here(l->hooks.ctx, muted);
        return;
    }
    struct spt_client_request r = {.kind = spt_request_mute_pc, .flag = muted};
    buf_init(&r.uri, l->a);
    buf_put(&r.uri, buf_str(&pc->id));
    spt_client_send(l->client, &r);
}

str spt_screen_group_label(enum spt_screen_group g) {
    switch (g) {
    case spt_group_everywhere: return STR("play here on every PC");
    case spt_group_nowhere: return STR("play here on no PC");
    case spt_group_only_here: return STR("play here only on this PC");
    case spt_group_all_but_here: return STR("play here on every PC but this one");
    }
    return STR("");
}

static bool screen_group_plays(enum spt_screen_group g, bool here) {
    switch (g) {
    case spt_group_everywhere: return true;
    case spt_group_nowhere: return false;
    case spt_group_only_here: return here;
    case spt_group_all_but_here: return !here;
    }
    return false;
}

void spt_screen_set_group(struct spt_screen_link *l, enum spt_screen_group g) {
    struct spt_pc_list pcs = {0};
    spt_screen_pcs(l, &pcs, l->a);
    for (size_t i = 0; i < pcs.items.len; i++) {
        const struct spt_pc *pc = &pcs.items.items[i];
        bool play = screen_group_plays(g, str_eq(buf_str(&pc->id), buf_str(&l->pc)));
        if (pc->muted == play) spt_screen_set_muted(l, pc, !play);
    }
    decl_drop(&spt_pc_list_decl, &pcs);
}

// --- The session's messages ----------------------------------------------------------------------------

bool spt_screen_follow_request(str playback_json, int64_t now_unix_ms, struct spt_client_request *out,
                               struct allocator *a) {
    *out = (struct spt_client_request){.kind = spt_request_follow_session_playback, .playback.some = true};
    struct error err;
    if (decl_json_read(&spt_session_playback_decl, playback_json, &out->playback.value, a, &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to parse the session's playback: %s", err.text);
        *out = (struct spt_client_request){0};
        return false;
    }
    const struct spt_session_playback *p = &out->playback.value;
    if (p->playback.some) {
        yyjson_doc *doc = yyjson_read(p->playback.value.ptr, p->playback.value.len, 0);
        yyjson_val *playing = yyjson_obj_get(yyjson_doc_get_root(doc), "is_playing");
        if (yyjson_is_true(playing)) {
            int64_t elapsed = now_unix_ms - p->at_ms;
            out->progress_ahead_ms = elapsed > 0 ? elapsed : 0;
        }
        yyjson_doc_free(doc);
    }
    return true;
}

// The screen before any PC has taken control: the visualization.
static void screen_default(struct spt_screen *out, const struct spt_configs *configs, struct allocator *a) {
    *out = (struct spt_screen){.visualization = true, .ascii_cover = configs->app.ascii_cover};
    spt_page_new_library(DECL_PUSH(out->history, a));
}

// What this PC hasn't loaded of a page another PC opened (data_requests); context pages and lyrics
// load on their own once shown. Under the state's lock; the request is set when there is one.
static bool screen_data_request(struct spt_state *s, struct spt_client_request *out) {
    struct spt_page *page = spt_ui_current_page(&s->ui);
    struct spt_app_data *data = &s->data;
    uint64_t now = platform_timer_ms();
    *out = (struct spt_client_request){0};
    if (page->search.some) {
        str query = buf_str(&page->search.value.current_query);
        if (query.len > 0 && spt_search_begin(&data->caches, query, now)) {
            out->kind = spt_request_search;
            buf_init(&out->text, s->a);
            buf_put(&out->text, query);
            return true;
        }
    } else if (page->browse.some) {
        struct spt_browse_page *browse = &page->browse.value.state;
        if (browse->category_list.some && !data->browse.categories.some) {
            out->kind = spt_request_get_browse_categories;
            return true;
        }
        if (browse->category_playlist_list.some) {
            const struct spt_category *category = &browse->category_playlist_list.value.category;
            bool loaded = false;
            for (size_t i = 0; i < data->browse.category_playlists.len; i++) {
                if (str_eq(buf_str(&data->browse.category_playlists.items[i].key), buf_str(&category->id))) {
                    loaded = true;
                }
            }
            if (!loaded) {
                out->kind = spt_request_get_browse_category_playlists;
                out->category.some = true;
                screen_copy(&spt_category_decl, category, &out->category.value, s->a);
                return true;
            }
        }
    } else if (page->context.some && page->context.value.id.some && page->context.value.id.value.tracks.some) {
        // a radio page's tracks come from the shared session, not from Spotify
        const struct spt_tracks_id *id = &page->context.value.id.value.tracks.value;
        str uri = buf_str(&id->uri);
        if (!str_starts_with(uri, STR("radio:")) && spt_cache_get(&data->caches.context, uri, now) == nullptr) {
            out->kind = spt_request_get_context;
            out->context.some = true;
            spt_context_id_copy(&out->context.value, &page->context.value.id.value, s->a);
            return true;
        }
    }
    return false;
}

// Shows another PC's screen here, taking what *screen owns, and fetches what its page shows.
static void screen_show(struct spt_screen_link *l, struct spt_screen *screen) {
    if (screen->history.len == 0) {
        decl_drop(&spt_screen_decl, screen);
        return;
    }
    struct spt_state *s = l->state;
    spt_state_lock(s);
    // the screen's popup takes the place of this PC's own as well
    s->ui.local_popup = spt_popup_shared;
    decl_drop(&spt_screen_decl, &s->ui.screen);
    s->ui.screen = *screen;
    s->screen_came = true;
    *screen = (struct spt_screen){0};
    struct spt_client_request request;
    bool send = screen_data_request(s, &request);
    spt_state_unlock(s);
    if (send) spt_client_send(l->client, &request);
}

// Whether two optional raw values are the same.
static bool screen_same_raw(bool a_some, const struct buf *a, bool b_some, const struct buf *b) {
    if (a_some != b_some) return false;
    return !a_some || str_eq(buf_str(a), buf_str(b));
}

static void screen_set_raw(bool *some, struct buf *to, bool from_some, const struct buf *from) {
    *some = from_some;
    buf_clear(to);
    if (from_some) buf_put(to, buf_str(from));
}

// What the follower last took in: the playback, and the controller and screen shown.
struct screen_last {
    bool seen_playback;
    bool playback_some;
    struct buf playback;
    bool seen_shown;
    bool controller_some;
    struct buf controller;
    bool screen_some;
    struct buf screen;
};

// One message from the session (a line of follow's loop).
STATUS static enum status screen_message(struct spt_screen_link *l, str line, struct screen_last *last,
                                         struct error *err) {
    struct spt_from_session message;
    struct error why;
    if (decl_json_read(&spt_from_session_decl, line, &message, l->a, &why) != status_ok) {
        error_set(err, "parse the session's message: %s", why.text);
        return status_failed;
    }
    platform_mutex_lock(&l->lock);
    screen_swap_lists(&l->pcs.items, &message.pcs);
    screen_swap_lists(&l->problems.items, &message.problems);
    platform_mutex_unlock(&l->lock);

    if (!last->seen_playback ||
        !screen_same_raw(message.playback.some, &message.playback.value, last->playback_some, &last->playback)) {
        last->seen_playback = true;
        screen_set_raw(&last->playback_some, &last->playback, message.playback.some, &message.playback.value);
        struct spt_client_request request;
        if (message.playback.some &&
            spt_screen_follow_request(buf_str(&message.playback.value), platform_unix_ms(), &request, l->a)) {
            spt_client_send(l->client, &request);
        }
    }
    // a change to the PCs alone leaves the screen as it is
    if (last->seen_shown &&
        screen_same_raw(message.controller.some, &message.controller.value, last->controller_some,
                        &last->controller) &&
        screen_same_raw(message.screen.some, &message.screen.value, last->screen_some, &last->screen)) {
        decl_drop(&spt_from_session_decl, &message);
        return status_ok;
    }
    last->seen_shown = true;
    screen_set_raw(&last->controller_some, &last->controller, message.controller.some, &message.controller.value);
    screen_set_raw(&last->screen_some, &last->screen, message.screen.some, &message.screen.value);
    bool in_control = message.controller.some && str_eq(buf_str(&message.controller.value), buf_str(&l->pc));
    platform_mutex_lock(&l->lock);
    bool settled = l->settled;
    platform_mutex_unlock(&l->lock);
    // a window just started in control, as after an update, picks up where the screen was before
    // sending its own
    if (!in_control || !settled) {
        struct spt_screen screen = {0};
        bool parsed = false;
        if (message.screen.some && !str_eq(buf_str(&message.screen.value), STR("null"))) {
            // a screen saved by an older release may not parse; the next one sent replaces it
            parsed = decl_json_read(&spt_screen_decl, buf_str(&message.screen.value), &screen, l->a, &why) ==
                     status_ok;
            if (!parsed) spt_log(spt_log_warn, "Failed to parse the shared screen: %s", why.text);
        }
        if (!parsed) screen_default(&screen, l->state->configs, l->a);
        screen_show(l, &screen);
    }
    // only once it shows, or the sender would send what this window had before
    platform_mutex_lock(&l->lock);
    l->in_control = in_control;
    l->settled = true;
    platform_mutex_unlock(&l->lock);
    if (in_control) spt_screen_changed(l);
    decl_drop(&spt_from_session_decl, &message);
    return status_ok;
}

static bool screen_stopping(struct spt_screen_link *l) {
    platform_mutex_lock(&l->lock);
    bool stopping = l->stopping;
    platform_mutex_unlock(&l->lock);
    return stopping;
}

// Connects to the session at one of the host's addresses.
STATUS static enum status screen_connect(struct spt_screen_link *l, struct platform_stream *out, struct error *err) {
    struct platform_buf_list addresses;
    platform_buf_list_init(&addresses, l->a);
    enum platform_lookup_failure lookup;
    struct error why;
    enum status result = platform_net_lookup(buf_str(&l->server), &addresses, &lookup, &why);
    if (result == status_ok) {
        result = status_failed;
        for (size_t i = 0; i < addresses.len && result != status_ok; i++) {
            enum platform_stream_failure failure;
            result = platform_tcp_dial(buf_str(&addresses.items[i]), l->port, SCREEN_DIAL_MS, 0, out, &failure, &why);
        }
        if (addresses.len == 0) error_set(&why, "no address");
    }
    platform_buf_list_drop(&addresses);
    if (result != status_ok) {
        error_set(err, "connect to %.*s:%u: %s", (int)l->server.len, l->server.ptr, (unsigned)l->port, why.text);
    }
    return result;
}

// One connection to the session, followed until it ends (follow).
STATUS static enum status screen_follow(struct spt_screen_link *l, struct error *err) {
    struct platform_stream stream;
    if (screen_connect(l, &stream, err) != status_ok) return status_failed;
    struct buf take;
    buf_init(&take, l->a);
    spt_to_session_take(&take, buf_str(&l->pc));
    platform_mutex_lock(&l->lock);
    l->stream = stream;
    l->has_stream = true;
    // a PC in control when the connection dropped keeps control
    enum status result = l->in_control ? screen_send_locked(l, buf_str(&take), err) : status_ok;
    if (result == status_ok) l->connected = true;
    platform_mutex_unlock(&l->lock);
    buf_drop(&take);
    if (result != status_ok) return status_failed;
    spt_problem_clear(spt_problem_screen);
    spt_log(spt_log_info, "Shared screen: connected to %.*s:%u", (int)l->server.len, l->server.ptr,
            (unsigned)l->port);

    struct screen_last last = {0};
    buf_init(&last.playback, l->a);
    buf_init(&last.controller, l->a);
    buf_init(&last.screen, l->a);
    struct buf in;
    buf_init(&in, l->a);
    char chunk[8192];
    for (;;) {
        size_t end = str_find(buf_str(&in), STR("\n"));
        if (end < in.len) {
            str line = str_slice(buf_str(&in), 0, end);
            if (line.len > 0 && line.ptr[line.len - 1] == '\r') line = str_slice(line, 0, line.len - 1);
            result = screen_message(l, line, &last, err);
            if (result != status_ok) break;
            memmove(in.ptr, &in.ptr[end + 1], in.len - end - 1);
            in.len -= end + 1;
            continue;
        }
        if (screen_stopping(l)) {
            error_set(err, "the link is stopping");
            result = status_failed;
            break;
        }
        size_t got = 0;
        enum platform_stream_failure why;
        if (platform_stream_read_within(stream, chunk, sizeof chunk, SCREEN_READ_MS, &got, &why, err) != status_ok) {
            if (why == platform_stream_timed_out) continue;
            result = status_failed;
            break;
        }
        if (got == 0) {
            error_set(err, "the session closed the connection");
            result = status_failed;
            break;
        }
        buf_put(&in, (str){chunk, got});
    }
    buf_drop(&in);
    buf_drop(&last.playback);
    buf_drop(&last.controller);
    buf_drop(&last.screen);
    return result;
}

static void screen_follower(void *arg) {
    struct spt_screen_link *l = arg;
    while (!screen_stopping(l)) {
        struct error err;
        if (screen_follow(l, &err) != status_ok && !screen_stopping(l)) {
            spt_log(spt_log_warn, "The shared screen's connection to %.*s ended: %s", (int)l->server.len,
                    l->server.ptr, err.text);
            // problem::reason: the innermost cause, without the connect's context
            str reason = str_from(err.text);
            size_t colon = str_find(reason, STR(": "));
            if (str_starts_with(reason, STR("connect to ")) && colon < reason.len) {
                reason = str_slice(reason, colon + 2, reason.len - colon - 2);
            } else if (str_starts_with(reason, STR("parse the session's message: "))) {
                reason = str_slice(reason, 29, reason.len - 29);
            }
            struct buf text;
            buf_init(&text, l->a);
            buf_format(&text, "Can't reach the session on %.*s: %.*s", (int)l->server.len, l->server.ptr,
                       (int)reason.len, reason.ptr);
            spt_problem_set(spt_problem_screen, buf_str(&text));
            buf_drop(&text);
        }
        platform_mutex_lock(&l->lock);
        l->settled = true;
        l->connected = false;
        if (l->has_stream) platform_stream_close(&l->stream);
        l->has_stream = false;
        // what the session said is no longer known
        decl_drop(&spt_problems_decl, &l->problems);
        l->problems = (struct spt_problems){0};
        platform_mutex_unlock(&l->lock);
        for (uint64_t waited = 0; waited < SCREEN_RECONNECT_MS && !screen_stopping(l); waited += SCREEN_POLL_MS) {
            platform_retry_pause_ms(SCREEN_POLL_MS);
        }
    }
}

// While in control, sends the screen whenever it changes (send_changes).
static void screen_sender(void *arg) {
    struct spt_screen_link *l = arg;
    struct buf last, screen, line;
    buf_init(&last, l->a);
    buf_init(&screen, l->a);
    buf_init(&line, l->a);
    for (;;) {
        bool woken = false;
        if (platform_queue_recv_ms(l->wake, &woken, SCREEN_POLL_MS) == platform_recv_closed) break;
        platform_mutex_lock(&l->lock);
        bool sending = l->connected && l->in_control;
        platform_mutex_unlock(&l->lock);
        if (!sending) {
            // sent again in full once this PC is in control
            buf_clear(&last);
            continue;
        }
        buf_clear(&screen);
        spt_state_lock(l->state);
        decl_json_write(&spt_screen_decl, &l->state->ui.screen, decl_json_compact, &screen);
        spt_state_unlock(l->state);
        if (str_eq(buf_str(&screen), buf_str(&last))) continue;
        buf_clear(&line);
        spt_to_session_screen(&line, buf_str(&l->pc), buf_str(&screen));
        struct error err;
        if (screen_send(l, buf_str(&line), &err) != status_ok) {
            spt_log(spt_log_warn, "Failed to send the shared screen: %s", err.text);
            continue;
        }
        buf_clear(&last);
        buf_put(&last, buf_str(&screen));
    }
    buf_drop(&last);
    buf_drop(&screen);
    buf_drop(&line);
}

STATUS enum status spt_screen_start(struct spt_screen_link *l, struct error *err) {
    l->wake = platform_queue_new(l->a, sizeof(bool));
    if (platform_thread_start(screen_follower, l, 0, "screen-connection", &l->follower, err) != status_ok) {
        return status_failed;
    }
    if (platform_thread_start(screen_sender, l, 0, "screen-sender", &l->sender, err) != status_ok) {
        return status_failed;
    }
    return status_ok;
}

void spt_screen_drop(struct spt_screen_link *l) {
    platform_mutex_lock(&l->lock);
    l->stopping = true;
    // a read in progress ends at once
    if (l->has_stream) platform_stream_shutdown(l->stream);
    platform_mutex_unlock(&l->lock);
    if (l->wake != nullptr) platform_queue_close(l->wake);
    if (l->follower != nullptr) platform_thread_join(l->follower);
    if (l->sender != nullptr) platform_thread_join(l->sender);
    if (l->wake != nullptr) platform_queue_unref(l->wake);
    if (l->has_stream) platform_stream_close(&l->stream);
    decl_drop(&spt_pc_list_decl, &l->pcs);
    decl_drop(&spt_problems_decl, &l->problems);
    platform_mutex_finish(&l->lock);
    buf_drop(&l->server);
    buf_drop(&l->pc);
    *l = (struct spt_screen_link){0};
}

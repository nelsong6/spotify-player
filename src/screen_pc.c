// A PC's side of the shared screen (screen/pc.rs): a call to the PC the session is on, which answers with
// the screen for as long as it lasts (screen_serve.c).
#include "screen_pc.h"
#include "cast_serve.h"
#include "session_app.h"

#include "platform/core.h"
#include "platform/system.h"
#include "platform/text.h"
#include "utils.h"
#include "yyjson.h"

#include <house_pcs.h>
#include <string.h>

DECL_DESCRIBE(spt_pc_list, SPT_PC_LIST_FIELDS);

// How long the follower waits before asking for the session again.
#define SCREEN_RECONNECT_MS ((uint64_t)2000)
// How often the PC in control checks for changes nothing announced, such as a page opened once its
// data arrived.
#define SCREEN_POLL_MS ((uint64_t)100)
// How long saying something to the session may take.
#define SCREEN_SAY_MS ((uint64_t)5000)

// --- The link ------------------------------------------------------------------------------------------

void spt_screen_init_at(struct spt_screen_link *l, struct spt_state *state, struct spt_client *client,
                        struct spt_cast_session session, str pc, struct allocator *a) {
    *l = (struct spt_screen_link){.a = a, .state = state, .client = client, .session = session};
    buf_init(&l->holder, a);
    buf_init(&l->pc, a);
    buf_put(&l->pc, pc);
    platform_mutex_init(&l->lock);
    l->stopped = retry_ready_new();
    l->asks = retry_stop_new();
}

void spt_screen_init(struct spt_screen_link *l, struct spt_state *state, struct spt_client *client,
                     struct allocator *a) {
    struct buf computer;
    buf_init(&computer, a);
    platform_hostname(&computer);
    // the name the link proves this PC by, which the session knows it by: the house's
    const struct house_pc *self = house_pc_of_computer(buf_str(&computer));
    const str pc = self != nullptr ? str_from(self->name) : buf_str(&computer);
    spt_screen_init_at(l, state, client, spt_cast_session_ix(), pc, a);
    buf_drop(&computer);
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

// Says line to the session on holder (screen_serve.h's SPT_SCREEN_SAY_KIND).
STATUS static enum status screen_say(struct spt_screen_link *l, str holder, str line, struct error *err) {
    struct authclient_link_call call = {
        .pc = holder, .kind = STR(SPT_SCREEN_SAY_KIND), .body = line, .timeout_ms = SCREEN_SAY_MS};
    return authclient_link_ask(l->session.link, &call, err);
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

// The PC whose screen this one follows, appended: nothing while it follows none.
static void screen_holder(struct spt_screen_link *l, struct buf *out) {
    platform_mutex_lock(&l->lock);
    if (l->connected) buf_put(out, buf_str(&l->holder));
    platform_mutex_unlock(&l->lock);
}

void spt_screen_follow_spotify(struct spt_screen_link *l) {
    struct buf holder;
    buf_init(&holder, l->a);
    screen_holder(l, &holder);
    struct error err = {0};
    if (spt_session_follow_ask(l->session.link, buf_str(&holder), &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to ask the session to follow Spotify: %s", err.text);
    }
    buf_drop(&holder);
}

void spt_screen_changed(struct spt_screen_link *l) {
    if (l->wake == nullptr) return;
    // a wake already waiting is enough (a channel of one)
    if (platform_queue_len(l->wake) == 0) (void)platform_queue_send(l->wake, &(bool){true});
}

void spt_screen_take_control(struct spt_screen_link *l) {
    platform_mutex_lock(&l->lock);
    l->in_control = true;
    l->take_due = true; // the sender tells the session, so a key press never waits on it
    platform_mutex_unlock(&l->lock);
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
    // taken here since the session said this: it will say so once it is told
    if (l->take_due) in_control = true;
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
    l->in_control = in_control || l->take_due;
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

static bool screen_stopped(void *context) {
    return screen_stopping(context);
}

// The session told this PC takes control, when that is due; false when it couldn't be.
STATUS static enum status screen_take(struct spt_screen_link *l, str holder, struct error *err) {
    struct buf line;
    buf_init(&line, l->a);
    spt_to_session_take(&line, buf_str(&l->pc));
    enum status result = screen_say(l, holder, buf_str(&line), err);
    buf_drop(&line);
    if (result != status_ok) return status_failed;
    platform_mutex_lock(&l->lock);
    l->take_due = false;
    platform_mutex_unlock(&l->lock);
    return status_ok;
}

// The session's answer as it comes: lines, each a message.
struct screen_taking {
    struct spt_screen_link *l;
    struct buf in;
    struct screen_last last;
    enum status result;
    struct error *err;
};

static bool screen_part(void *ctx, str bytes) {
    struct screen_taking *t = ctx;
    struct spt_screen_link *l = t->l;
    platform_mutex_lock(&l->lock);
    const bool first = !l->connected;
    l->connected = true;
    const bool stopping = l->stopping;
    platform_mutex_unlock(&l->lock);
    if (stopping) return false;
    if (first) {
        spt_problem_clear(spt_problem_screen);
        spt_log(spt_log_info, "Shared screen: the session is on %.*s", (int)l->holder.len, l->holder.ptr);
    }
    buf_put(&t->in, bytes);
    for (;;) {
        size_t end = str_find(buf_str(&t->in), STR("\n"));
        if (end >= t->in.len) return true;
        t->result = screen_message(l, str_slice(buf_str(&t->in), 0, end), &t->last, t->err);
        if (t->result != status_ok) return false;
        memmove(t->in.ptr, &t->in.ptr[end + 1], t->in.len - end - 1);
        t->in.len -= end + 1;
    }
}

// The session's screen, asked of the PC holding it and followed until it ends (follow). holder is the follower's own.
STATUS static enum status screen_follow(struct spt_screen_link *l, struct error *err) {
    if (l->session.link == nullptr) {
        error_set(err, "this ix has no link to the PCs");
        return status_failed;
    }
    const str where = l->session.where(l->session.ctx, l->asks);
    platform_mutex_lock(&l->lock);
    buf_clear(&l->holder);
    buf_put(&l->holder, where);
    platform_mutex_unlock(&l->lock);
    if (l->holder.len == 0) {
        error_set(err, "no PC holds it");
        return status_failed;
    }
    // a PC in control when the last one ended keeps control: said first, so the screen comes with it in control
    platform_mutex_lock(&l->lock);
    const bool take = l->in_control;
    platform_mutex_unlock(&l->lock);
    if (take && screen_take(l, buf_str(&l->holder), err) != status_ok) return status_failed;

    struct screen_taking t = {.l = l, .result = status_ok, .err = err};
    buf_init(&t.in, l->a);
    buf_init(&t.last.playback, l->a);
    buf_init(&t.last.controller, l->a);
    buf_init(&t.last.screen, l->a);
    platform_mutex_lock(&l->lock);
    const bool stopping = l->stopping;
    if (!stopping) {
        l->call = (struct authclient_link_call){
            .pc = buf_str(&l->holder), .kind = STR(SPT_SCREEN_KIND), .part = screen_part, .ctx = &t};
        l->calling = true;
    }
    platform_mutex_unlock(&l->lock);
    enum status result = status_failed;
    if (stopping) {
        error_set(err, "the link is stopping");
    } else {
        struct error why;
        const enum status asked = authclient_link_ask(l->session.link, &l->call, &why);
        platform_mutex_lock(&l->lock);
        l->calling = false;
        platform_mutex_unlock(&l->lock);
        if (t.result != status_ok) {
            // a message that doesn't read: err says why
        } else if (asked != status_ok) {
            *err = why;
        } else {
            error_set(err, "it stopped running on %.*s", (int)l->holder.len, l->holder.ptr);
        }
    }
    buf_drop(&t.in);
    buf_drop(&t.last.playback);
    buf_drop(&t.last.controller);
    buf_drop(&t.last.screen);
    return result;
}

static void screen_follower(void *arg) {
    struct spt_screen_link *l = arg;
    struct buf said; // the last reason logged: the same one every 2 s is said once
    buf_init(&said, l->a);
    while (!screen_stopping(l)) {
        struct error err = {0};
        if (screen_follow(l, &err) != status_ok && !screen_stopping(l)) {
            platform_mutex_lock(&l->lock);
            if (l->connected) buf_clear(&said);
            platform_mutex_unlock(&l->lock);
            if (!str_eq(buf_str(&said), error_text(&err))) {
                spt_log(spt_log_warn, "The shared screen has no session: %s", err.text);
                buf_clear(&said);
                buf_put(&said, error_text(&err));
            }
            struct buf text;
            buf_init(&text, l->a);
            buf_format(&text, "Can't reach the session: %s", err.text);
            spt_problem_set(spt_problem_screen, buf_str(&text));
            buf_drop(&text);
        }
        platform_mutex_lock(&l->lock);
        l->settled = true;
        l->connected = false;
        // what the session said is no longer known
        decl_drop(&spt_problems_decl, &l->problems);
        l->problems = (struct spt_problems){0};
        platform_mutex_unlock(&l->lock);
        // the next ask's pace, cut short by stopping (the time running out is the pause done)
        struct error paused;
        (void)retry_ready_wait(l->stopped, STR("the link's end"), SCREEN_RECONNECT_MS, nullptr, screen_stopped, l,
                               &paused);
    }
    buf_drop(&said);
}

// While in control, tells the session so, and sends the screen whenever it changes (send_changes).
static void screen_sender(void *arg) {
    struct spt_screen_link *l = arg;
    struct buf last, screen, line, holder;
    buf_init(&last, l->a);
    buf_init(&screen, l->a);
    buf_init(&line, l->a);
    buf_init(&holder, l->a);
    for (;;) {
        bool woken = false;
        if (platform_queue_recv_ms(l->wake, &woken, SCREEN_POLL_MS) == platform_recv_closed) break;
        platform_mutex_lock(&l->lock);
        const bool sending = l->connected && l->in_control;
        const bool take = sending && l->take_due;
        platform_mutex_unlock(&l->lock);
        if (!sending) {
            // sent again in full once this PC is in control
            buf_clear(&last);
            continue;
        }
        buf_clear(&holder);
        screen_holder(l, &holder);
        struct error err;
        if (holder.len == 0) continue; // the session is moving: the follower asks for its next PC
        if (take && screen_take(l, buf_str(&holder), &err) != status_ok) {
            spt_log(spt_log_warn, "Failed to take control of the shared screen: %s", err.text);
            continue;
        }
        buf_clear(&screen);
        spt_state_lock(l->state);
        decl_json_write(&spt_screen_decl, &l->state->ui.screen, decl_json_compact, &screen);
        spt_state_unlock(l->state);
        if (str_eq(buf_str(&screen), buf_str(&last))) continue;
        buf_clear(&line);
        spt_to_session_screen(&line, buf_str(&l->pc), buf_str(&screen));
        if (screen_say(l, buf_str(&holder), buf_str(&line), &err) != status_ok) {
            spt_log(spt_log_warn, "Failed to send the shared screen: %s", err.text);
            continue;
        }
        buf_clear(&last);
        buf_put(&last, buf_str(&screen));
    }
    buf_drop(&last);
    buf_drop(&screen);
    buf_drop(&line);
    buf_drop(&holder);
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
    // the call it follows ends at once
    if (l->calling) authclient_link_leave(l->session.link, &l->call);
    platform_mutex_unlock(&l->lock);
    if (l->asks != nullptr) retry_stop_now(l->asks);
    if (l->stopped != nullptr) retry_ready_tell(l->stopped);
    if (l->wake != nullptr) platform_queue_close(l->wake);
    if (l->follower != nullptr) platform_thread_join(l->follower);
    if (l->sender != nullptr) platform_thread_join(l->sender);
    if (l->wake != nullptr) platform_queue_unref(l->wake);
    retry_ready_free(l->stopped);
    if (l->asks != nullptr) retry_stop_free(l->asks);
    decl_drop(&spt_pc_list_decl, &l->pcs);
    decl_drop(&spt_problems_decl, &l->problems);
    platform_mutex_finish(&l->lock);
    buf_drop(&l->holder);
    buf_drop(&l->pc);
    *l = (struct spt_screen_link){0};
}

// The play history's popup (DeletePlay): every play there is, the newest first, one picked to delete for good, and asked
// once more. This PC's own popup, never the shared screen's: a play deleted is in nobody's screen. The database is asked
// on a thread of its own, so the app goes on while no PC answers; closing the popup ends the wait.
#include "asks.h"
#include "events_internal.h"
#include "utils.h"

#include "base/dates.h"
#include "platform.h"

#include <buildinfo.h>

#define PLAYS_THIS "play"
#define PLAYS_SONG "song"

enum plays_at : uint8_t {
    plays_reading,
    plays_list,   // one is to be picked
    plays_asking, // whether it goes
    plays_deleting,
    plays_said, // what came of it, or why not: any key closes it
};

struct spt_plays_session {
    struct spt_events *e;
    enum plays_at at; // under the state's lock, as all below but the thread's own
    struct alloc_arena arena;
    struct spt_plays plays;
    size_t picked;
    bool song; // every play of its song goes
    bool open; // host is
    struct fzt_host host;
    struct fzt_host_frame frame;
    struct retry_stop *stop;
    struct platform_thread *thread; // reading or deleting, or done; nullptr: joined
};

static struct spt_ui_state *plays_ui(const struct spt_plays_session *p) {
    return &p->e->state->ui;
}

static void plays_say(struct spt_plays_session *p, enum plays_at at, str text) {
    struct spt_ui_state *ui = plays_ui(p);
    p->at = at;
    buf_clear(&ui->local_said);
    buf_put(&ui->local_said, text);
}

static void plays_show(struct spt_plays_session *p) {
    struct spt_ui_state *ui = plays_ui(p);
    buf_clear(&ui->local_said);
    buf_clear(&ui->local_frame);
    fzt_host_frame_json(&p->frame, &ui->local_frame);
}

static void plays_host_drop(struct spt_plays_session *p) {
    if (p->open) {
        fzt_host_frame_drop(&p->frame);
        fzt_host_drop(&p->host);
        p->open = false;
    }
}

// items (taken) are what is picked from now.
static void plays_host(struct spt_plays_session *p, enum plays_at at, struct fzt_items *items) {
    plays_host_drop(p);
    struct fzt_host_options opts = {.width = 100, .height = 40, .hide_palette = true};
    fzt_set(&opts.title, STR("spt"));
    fzt_host_open_items(&p->host, items, &opts, nullptr, buildinfo_version());
    fzt_host_options_drop(&opts);
    p->open = true;
    p->at = at;
    fzt_host_frame(&p->host, &p->frame);
    plays_show(p);
}

static void plays_row(struct fzt_items *items, str name, str about, str action) {
    struct fzt_item *it = fzt_items_push(items);
    it->parent_idx = -1;
    it->property_of = -1;
    fzt_strings_push(&it->fields, name);
    fzt_strings_push(&it->fields, about);
    fzt_item_set_action(it, STR("command"), action);
}

// "Wild, Ola"; the song's address when its name wasn't known.
static void plays_name(const struct spt_rec_play_row *row, struct buf *out) {
    buf_put(out, row->name.len > 0 ? row->name : row->track_uri);
    for (size_t i = 0; i < row->artists.len; i++) {
        buf_format(out, ", %.*s", (int)row->artists.items[i].len, row->artists.items[i].ptr);
    }
}

static void plays_when(const struct spt_rec_play_row *row, struct buf *out) {
    struct date_moment m = date_of_ms(row->started_at_ms);
    m.offset = platform_utc_offset(m.unix);
    date_format(out, m, "Jan 2, 2006, 3:04 PM");
}

static void plays_list_open(struct spt_plays_session *p) {
    struct fzt_items items = {0};
    struct buf name, when, at;
    struct allocator *a = &p->arena.allocator;
    buf_init(&name, a);
    buf_init(&when, a);
    buf_init(&at, a);
    for (size_t i = 0; i < p->plays.len; i++) {
        buf_clear(&name);
        buf_clear(&when);
        buf_clear(&at);
        plays_name(&p->plays.items[i], &name);
        plays_when(&p->plays.items[i], &when);
        buf_format(&at, "%zu", i);
        plays_row(&items, buf_str(&name), buf_str(&when), buf_str(&at));
    }
    plays_host(p, plays_list, &items);
}

// What goes and what stays, and the answers, no first.
static void plays_ask_open(struct spt_plays_session *p) {
    const struct spt_rec_play_row *row = &p->plays.items[p->picked];
    size_t same = 0;
    for (size_t i = 0; i < p->plays.len; i++) same += str_eq(p->plays.items[i].track_uri, row->track_uri) ? 1 : 0;
    struct fzt_items items = {0};
    struct buf name, when, all;
    struct allocator *a = &p->arena.allocator;
    buf_init(&name, a);
    buf_init(&when, a);
    buf_init(&all, a);
    plays_name(row, &name);
    plays_when(row, &when);
    plays_row(&items, STR("No, keep it"), buf_str(&name), STR(""));
    plays_row(&items, STR("Yes, delete this play for good"), buf_str(&when), STR(PLAYS_THIS));
    if (same > 1) {
        buf_format(&all, "Yes, delete all %zu plays of this song for good", same);
        plays_row(&items, buf_str(&all), STR(""), STR(PLAYS_SONG));
    }
    static const char *const says[][2] = {
        {"Goes now", "from ix's play history, on both PCs"},
        {"Goes within hours", "from its backups; Azure keeps a sealed copy 14 more days"},
        {"Stays", "in Spotify's own listening history, which only Spotify deletes"},
        {"Stays", "in the radio as it is now"},
        {"Stays", "in the old history outside ix: a new birth of ix would bring that again"},
    };
    for (size_t i = 0; i < sizeof says / sizeof says[0]; i++) {
        plays_row(&items, str_from(says[i][0]), str_from(says[i][1]), STR(""));
    }
    plays_host(p, plays_asking, &items);
}

// --- The database's thread

static void plays_read_run(void *ctx) {
    struct spt_plays_session *p = ctx;
    struct error err = {};
    // Nothing else reads them until it is said to be there.
    const enum status s = spt_plays_read(&p->arena.allocator, &p->plays, p->stop, &err);
    spt_state_lock(p->e->state);
    if (s != status_ok) {
        spt_log(spt_log_warn, "The play history wasn't read: %s", error_text(&err).ptr);
        plays_say(p, plays_said, STR("The play history can't be read now. The log says why."));
    } else if (p->plays.len == 0) {
        plays_say(p, plays_said, STR("The play history is empty."));
    } else {
        plays_list_open(p);
    }
    spt_state_unlock(p->e->state);
}

static void plays_forget_run(void *ctx) {
    struct spt_plays_session *p = ctx;
    struct error err = {};
    size_t gone = 0;
    const enum status s = spt_play_forget(p->plays.items[p->picked].key, p->song, &gone, p->stop, &err);
    struct buf said;
    buf_init(&said, alloc_heap());
    if (s != status_ok) {
        spt_log(spt_log_warn, "A play wasn't deleted: %s", error_text(&err).ptr);
        buf_put(&said, STR("It wasn't deleted. The log says why."));
    } else {
        buf_format(&said, "Deleted for good: %zu play%s.", gone, gone == 1 ? "" : "s");
    }
    spt_state_lock(p->e->state);
    plays_say(p, plays_said, buf_str(&said));
    spt_state_unlock(p->e->state);
    buf_drop(&said);
}

static void plays_start(struct spt_plays_session *p, void (*run)(void *ctx), const char *name) {
    struct error err;
    if (platform_thread_start(run, p, 0, name, &p->thread, &err) != status_ok) {
        p->thread = nullptr;
        spt_log(spt_log_error, "%s: no thread: %s", name, error_text(&err).ptr);
        spt_state_lock(p->e->state);
        plays_say(p, plays_said, STR("It couldn't be done now. The log says why."));
        spt_state_unlock(p->e->state);
    }
}

void spt_events_plays_settle(struct spt_events *e) {
    if (e->plays != nullptr && e->plays->thread != nullptr) {
        platform_thread_join(e->plays->thread);
        e->plays->thread = nullptr;
    }
}

void spt_event_plays_drop(struct spt_events *e) {
    struct spt_plays_session *p = e->plays;
    if (p == nullptr) return;
    retry_stop_now(p->stop);
    spt_events_plays_settle(e);
    retry_stop_free(p->stop);
    plays_host_drop(p);
    alloc_arena_finish(&p->arena);
    e->plays = nullptr;
    ALLOC_DROP(e->state->a, p, 1);
}

void spt_event_plays_open(struct spt_events *e) {
    spt_event_plays_drop(e); // one left as another popup opened
    struct spt_plays_session *p = ALLOC(e->state->a, struct spt_plays_session, 1);
    *p = (struct spt_plays_session){.e = e, .stop = retry_stop_new()};
    alloc_arena_init(&p->arena, alloc_heap());
    e->plays = p;
    spt_state_lock(e->state);
    spt_ui_close_popup(&e->state->ui);
    e->state->ui.local_popup = spt_popup_plays;
    plays_say(p, plays_reading, STR("Reading the play history\xE2\x80\xA6"));
    spt_state_unlock(e->state);
    plays_start(p, plays_read_run, "spt-plays-read");
}

void spt_event_plays_forget(struct spt_events *e) {
    spt_events_plays_settle(e); // the reading, long done
    plays_start(e->plays, plays_forget_run, "spt-play-forget");
}

// --- Its keys

static void plays_close(struct spt_event *c) {
    spt_ui_close_popup(c->ui);
    c->after = spt_after_plays_close;
}

enum status spt_event_plays_keys(struct spt_event *c, const struct spt_key_sequence *seq, struct error *err) {
    struct spt_plays_session *p = c->e->plays;
    if (p == nullptr || p->at == plays_reading || p->at == plays_said) {
        plays_close(c);
        return status_ok;
    }
    if (p->at == plays_deleting) {
        spt_ui_close_popup(c->ui); // it goes on, and the log says it if it fails
        return status_ok;
    }
    struct fzt_key_event ev = {0};
    if (!spt_event_fzt_key(seq->keys[seq->len - 1], &ev)) return status_ok;
    const enum status s = fzt_host_key(&p->host, &ev, &p->frame, err);
    fzt_text_drop(&ev.key);
    fzt_text_drop(&ev.ch);
    if (s != status_ok) return status_failed;
    if (!p->frame.has_result) {
        plays_show(p);
        return status_ok;
    }
    const str action = fzt_str(&p->frame.result.action);
    if (!str_eq(fzt_str(&p->frame.result.kind), STR("select")) || action.len == 0) {
        plays_close(c);
        return status_ok;
    }
    if (p->at == plays_list) {
        size_t at = 0;
        for (size_t i = 0; i < action.len; i++) at = at * 10 + (size_t)(action.ptr[i] - '0');
        p->picked = at;
        plays_ask_open(p);
        return status_ok;
    }
    p->song = str_eq(action, STR(PLAYS_SONG));
    plays_say(p, plays_deleting, STR("Deleting it\xE2\x80\xA6"));
    c->after = spt_after_plays_forget;
    return status_ok;
}

// The last playback, saved so a restart picks up where it left off (state/session.rs).
#include "session.h"

#include "platform.h"
#include "problem.h"
#include "save/save.h"
#include "utils.h"

DECL_DESCRIBE_CHOICE(spt_continue_mode, SPT_CONTINUE_MODES);
DECL_DESCRIBE(spt_saved_radio, SPT_SAVED_RADIO_FIELDS);
DECL_DESCRIBE(spt_saved_session, SPT_SAVED_SESSION_FIELDS);

enum spt_continue_mode spt_continue_next(enum spt_continue_mode mode) {
    switch (mode) {
    case spt_continue_playlist_radio:
        return spt_continue_song_radio;
    case spt_continue_song_radio:
        return spt_continue_stop;
    case spt_continue_stop:
        return spt_continue_playlist_radio;
    }
    return spt_continue_playlist_radio;
}

str spt_continue_label(enum spt_continue_mode mode) {
    switch (mode) {
    case spt_continue_playlist_radio:
        return STR("playlist radio");
    case spt_continue_song_radio:
        return STR("song radio");
    case spt_continue_stop:
        return STR("stop");
    }
    return STR("playlist radio");
}

bool spt_saved_session_is_empty(const struct spt_saved_session *s) {
    return !s->context_uri.some && s->uris.len == 0;
}

bool spt_saved_session_holds(const struct spt_saved_session *s, bool has_context, str context_uri, str track_uri) {
    if (s->context_uri.some) return has_context && str_eq(context_uri, buf_str(&s->context_uri.value));
    for (size_t i = 0; i < s->uris.len; i++) {
        if (str_eq(buf_str(&s->uris.items[i]), track_uri)) return true;
    }
    return false;
}

void spt_session_path(struct buf *out, str session_file, str cache_folder) {
#ifdef TEST_BUILD
    // A test keeps its session in its own cache folder, never where the built-in settings do: that is Nelson's file on
    // the NAS, and a test run on Windows wrote over the radio saved there (2026-12-22). A path it names itself stands.
    if (str_eq(session_file, spt_settings_of(nullptr).session_file)) session_file = STR("");
#endif
    if (session_file.len > 0) {
        buf_put(out, session_file);
    } else {
        platform_path_join(out, cache_folder, STR("last_session.json"));
    }
}

void spt_session_state_init(struct spt_session_state *s, str path, struct allocator *a) {
    *s = (struct spt_session_state){.a = a};
    buf_init(&s->path, a);
    buf_put(&s->path, path);
}

void spt_session_state_drop(struct spt_session_state *s) {
    buf_drop(&s->path);
    decl_drop(&spt_saved_session_decl, &s->session);
}

bool spt_session_load(str path, struct spt_saved_session *out, struct allocator *a) {
    *out = (struct spt_saved_session){0};
    struct buf text;
    buf_init(&text, alloc_heap());
    struct error err;
    if (platform_file_read(path, &text, &err) != status_ok) {
        buf_drop(&text);
        return false;
    }
    bool loaded = false;
    if (decl_json_read(&spt_saved_session_decl, buf_str(&text), out, a, &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to parse the saved session: %s", err.text);
        struct buf message;
        buf_init(&message, alloc_heap());
        buf_format(&message, "The radio's saved place couldn't be read, so play has nothing to resume: %s", err.text);
        spt_problem_set(spt_problem_saved_session, buf_str(&message));
        buf_drop(&message);
        *out = (struct spt_saved_session){0};
    } else if (spt_saved_session_is_empty(out)) {
        decl_drop(&spt_saved_session_decl, out);
        *out = (struct spt_saved_session){0};
    } else {
        loaded = true;
    }
    buf_drop(&text);
    return loaded;
}

// The file's modified time, when it has one.
static bool modified(const struct spt_session_state *s, int64_t *secs, uint32_t *ns) {
    struct platform_file_facts facts;
    struct error err;
    if (platform_file_facts(buf_str(&s->path), true, &facts, &err) != status_ok) return false;
    *secs = facts.modified;
    *ns = facts.modified_ns;
    return true;
}

static void see(struct spt_session_state *s) {
    s->seen = modified(s, &s->seen_secs, &s->seen_ns);
}

static void save(struct spt_session_state *s) {
    if (s->path.len == 0) return;
    s->saved = true;
    s->last_saved_ms = platform_timer_ms();
    struct buf data;
    buf_init(&data, alloc_heap());
    decl_json_write(&spt_saved_session_decl, &s->session, decl_json_compact, &data);
    struct error err;
    if (platform_file_write(buf_str(&s->path), buf_str(&data), &err) == status_ok) {
        spt_problem_clear(spt_problem_saved_session);
    } else {
        spt_log(spt_log_warn, "Failed to save the session: %s", err.text);
        struct buf message;
        buf_init(&message, alloc_heap());
        buf_format(&message, "The radio's place isn't being saved: %s", err.text);
        spt_problem_set(spt_problem_saved_session, buf_str(&message));
        buf_drop(&message);
    }
    buf_drop(&data);
    see(s);
}

void spt_session_sync(struct spt_session_state *s) {
    if (s->path.len == 0) return;
    int64_t secs = 0;
    uint32_t ns = 0;
    if (!modified(s, &secs, &ns)) return;
    if (s->seen && s->seen_secs == secs && s->seen_ns == ns) return;
    struct spt_saved_session loaded;
    if (spt_session_load(buf_str(&s->path), &loaded, s->a)) {
        decl_drop(&spt_saved_session_decl, &s->session);
        s->session = loaded;
    }
    s->seen = true;
    s->seen_secs = secs;
    s->seen_ns = ns;
}

void spt_radio_id(struct buf *uri, struct buf *kind, str seed_uri, str seed_name, struct allocator *a) {
    buf_init(uri, a);
    buf_format(uri, "radio:%.*s", (int)seed_uri.len, seed_uri.ptr);
    buf_init(kind, a);
    buf_format(kind, "%.*s Radio", (int)seed_name.len, seed_name.ptr);
}

// Whether the radio's tracks are the URIs, in order.
bool spt_saved_radio_is(const struct spt_saved_radio *radio, const struct buf *uris, size_t count) {
    if (radio->tracks.len != count) return false;
    struct buf uri;
    buf_init(&uri, alloc_heap());
    bool same = true;
    for (size_t i = 0; i < radio->tracks.len && same; i++) {
        buf_clear(&uri);
        spt_id_uri(&uri, spt_id_track, buf_str(&radio->tracks.items[i].id.id));
        same = str_eq(buf_str(&uri), buf_str(&uris[i]));
    }
    buf_drop(&uri);
    return same;
}

void spt_session_record_start(struct spt_session_state *s, const struct spt_playback_start *playback) {
    // picks up another instance's continue mode
    struct spt_saved_session old = s->session;
    s->session = (struct spt_saved_session){.continue_mode = old.continue_mode};
    bool had_radio = old.radio.some;
    struct spt_saved_radio radio = old.radio.value;
    old.radio = (typeof(old.radio)){0};
    decl_drop(&spt_saved_session_decl, &old);
    spt_session_sync(s);
    enum spt_continue_mode mode = s->session.continue_mode;
    decl_drop(&spt_saved_session_decl, &s->session);
    s->session = (struct spt_saved_session){.continue_mode = mode};
    if (playback->is_uris) {
        for (size_t i = 0; i < playback->uris.len; i++) {
            struct buf *u = DECL_PUSH(s->session.uris, s->a);
            buf_init(u, s->a);
            buf_put(u, buf_str(&playback->uris.items[i]));
        }
    } else {
        s->session.context_uri.some = true;
        buf_init(&s->session.context_uri.value, s->a);
        spt_context_id_uri(&s->session.context_uri.value, &playback->context);
    }
    if (had_radio) {
        if (spt_saved_radio_is(&radio, s->session.uris.items, s->session.uris.len)) {
            s->session.radio.some = true;
            s->session.radio.value = radio;
        } else {
            decl_drop(&spt_saved_radio_decl, &radio);
        }
    }
    save(s);
}

void spt_session_record_radio(struct spt_session_state *s, str uri, str kind, struct spt_track *tracks, size_t count,
                              bool has_source, str source_playlist) {
    if (s->session.radio.some) decl_drop(&spt_saved_radio_decl, &s->session.radio.value);
    struct spt_saved_radio *r = &s->session.radio.value;
    *r = (struct spt_saved_radio){0};
    s->session.radio.some = true;
    buf_init(&r->uri, s->a);
    buf_put(&r->uri, uri);
    buf_init(&r->kind, s->a);
    buf_put(&r->kind, kind);
    for (size_t i = 0; i < count; i++) {
        *DECL_PUSH(r->tracks, s->a) = tracks[i];
        tracks[i] = (struct spt_track){0};
    }
    r->source_playlist.some = has_source;
    buf_init(&r->source_playlist.value, s->a);
    if (has_source) buf_put(&r->source_playlist.value, source_playlist);
}

void spt_session_cycle_continue_mode(struct spt_session_state *s) {
    spt_session_sync(s);
    s->session.continue_mode = spt_continue_next(s->session.continue_mode);
    save(s);
}

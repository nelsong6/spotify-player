// The playback window (ui/playback.rs): what plays, its metadata as playback_format lays it out, and
// its progress bar; or, with nothing playing, what space would resume. No cover image: the image
// feature isn't one of the Rust's default ones.
#include "ui.h"

#include "cast.h"
#include "problem.h"
#include "screen_pc.h"
#include "utils.h"

// "spotify:track:<id>" is the track's URI.
static bool playback_track_is(const struct spt_track *t, str uri) {
    str prefix = STR("spotify:track:");
    return uri.len > prefix.len && str_eq(str_slice(uri, 0, prefix.len), prefix) &&
           str_eq(str_slice(uri, prefix.len, uri.len - prefix.len), buf_str(&t->id.id));
}

static const struct spt_track *playback_find(const struct spt_track *tracks, size_t len, str uri) {
    for (size_t i = 0; i < len; i++) {
        if (playback_track_is(&tracks[i], uri)) return &tracks[i];
    }
    return nullptr;
}

str spt_ui_unknown(const struct spt_view *v) {
    if (spt_problem_get(spt_problem_screen, nullptr)) {
        return STR("What plays isn't known here just now: the line above says why.");
    }
    return v->state->player.playback_fetched ? STR("") : STR("Loading...");
}

void spt_ui_idle_text(const struct spt_view *v, struct buf *out) {
    // space can't resume a radio the session can't play
    if (v->screen != nullptr) {
        struct spt_problems problems = {0};
        spt_screen_session_problems(v->screen, &problems, alloc_heap());
        bool found = false;
        for (size_t i = 0; i < problems.items.len && !found; i++) {
            const struct spt_problem *p = &problems.items.items[i];
            if (p->kind.kind != spt_problem_no_player) continue;
            buf_put(out, buf_str(&p->text));
            buf_put(out, STR(". Play won't work until it's back."));
            found = true;
        }
        decl_drop(&spt_problems_decl, &problems);
        if (found) return;
    }
    const struct spt_saved_session *session = &v->state->session.session;
    if (spt_saved_session_is_empty(session)) {
        buf_put(out, STR("Nothing playing. Pick a song and press Enter to play it."));
        return;
    }
    const struct spt_track *track = nullptr;
    if (session->current_uri.some) {
        str uri = buf_str(&session->current_uri.value);
        if (session->radio.some) {
            track = playback_find(session->radio.value.tracks.items, session->radio.value.tracks.len, uri);
        }
        if (track == nullptr && session->context_uri.some) {
            const struct spt_context *c =
                spt_cache_shown(&v->state->data.caches.context, buf_str(&session->context_uri.value));
            if (c != nullptr && (c->kind == spt_context_playlist || c->kind == spt_context_album ||
                                 c->kind == spt_context_tracks)) {
                track = playback_find(c->tracks.items, c->tracks.len, uri);
            }
        }
    }
    if (track != nullptr) {
        buf_put(out, v->state->configs->app.pause_icon);
        buf_put_byte(out, ' ');
        buf_put(out, buf_str(&track->name));
        buf_put(out, STR(" \xE2\x80\xA2 "));
        spt_track_artists_info(out, track);
        buf_put(out, STR("\nPaused. Press space to keep listening."));
        return;
    }
    buf_put(out, STR("Paused. Press space to keep listening."));
}

// What a {...} of playback_format stands for, and its style; false when it shows nothing.
static bool playback_field(struct tui_frame *f, const struct spt_view *v, const struct spt_playable *item,
                           const struct spt_playback_metadata *m, str field, str *text, enum spt_component *style) {
    const struct spt_settings *app = &v->state->configs->app;
    struct spt_app_data *data = &v->state->data;
    bool track = item->kind == spt_playable_track, episode = item->kind == spt_playable_episode;
    struct buf b;
    buf_init(&b, alloc_heap());
    bool shown = true;
    if (str_eq(field, STR("{status}"))) {
        buf_put(&b, m->is_playing ? app->play_icon : app->pause_icon);
        *style = spt_component_playback_status;
    } else if (str_eq(field, STR("{liked}"))) {
        shown = track && spt_user_data_is_liked_uri(&data->user_data, buf_str(&item->uri));
        buf_put(&b, app->liked_icon);
        *style = spt_component_like;
    } else if (str_eq(field, STR("{track}"))) {
        struct buf name;
        buf_init(&name, alloc_heap());
        if (track) spt_track_display_name(&name, &item->track, app->explicit_icon);
        if (episode) buf_put(&name, buf_str(&item->episode.name));
        spt_bidi(&b, buf_str(&name));
        buf_drop(&name);
        if (episode && item->episode_explicit) buf_put(&b, STR(" (E)"));
        shown = track || episode;
        *style = spt_component_playback_track;
    } else if (str_eq(field, STR("{track_number}"))) {
        buf_format(&b, "%u", (unsigned)item->track_number);
        shown = track;
        *style = spt_component_playback_track;
    } else if (str_eq(field, STR("{artists}"))) {
        if (track) {
            struct buf artists;
            buf_init(&artists, alloc_heap());
            spt_track_artists_info(&artists, &item->track);
            spt_bidi(&b, buf_str(&artists));
            buf_drop(&artists);
        }
        if (episode) buf_put(&b, buf_str(&item->publisher));
        shown = track || episode;
        *style = spt_component_playback_artists;
    } else if (str_eq(field, STR("{album}"))) {
        if (track && item->track.album.some) spt_bidi(&b, buf_str(&item->track.album.value.name));
        if (episode && item->episode.show.some) spt_bidi(&b, buf_str(&item->episode.show.value.name));
        shown = track || episode;
        *style = spt_component_playback_album;
    } else if (str_eq(field, STR("{genres}"))) {
        const struct spt_genres *genres = nullptr;
        if (track && item->track.artists.len > 0) {
            genres = spt_cache_get(&data->caches.genres, buf_str(&item->track.artists.items[0].name), v->mono_ms);
        }
        if (genres != nullptr) {
            struct buf named;
            buf_init(&named, alloc_heap());
            spt_ui_format_genres(&named, genres, app->genre_num);
            spt_bidi(&b, buf_str(&named));
            buf_drop(&named);
        } else {
            buf_put(&b, STR("no genre"));
        }
        shown = track || episode;
        *style = spt_component_playback_genres;
    } else if (str_eq(field, STR("{metadata}"))) {
        const char *sep = "";
        for (size_t i = 0; i < spt_playback_metadata_field_count; i++) {
            str name = spt_playback_metadata_fields[i];
            const char *before = sep;
            sep = " | ";
            if (str_eq(name, STR("repeat"))) {
                str word = spt_repeat_state_decl.words[m->repeat_state];
                buf_format(&b, "%srepeat: %.*s", before, (int)word.len, word.ptr);
            } else if (str_eq(name, STR("shuffle"))) {
                buf_format(&b, "%sshuffle: %s", before, m->shuffle_state ? "true" : "false");
            } else if (str_eq(name, STR("volume"))) {
                if (m->has_mute) {
                    buf_format(&b, "%svolume: %u%% (muted)", before, (unsigned)m->mute_state);
                } else {
                    buf_format(&b, "%svolume: %u%%", before, (unsigned)(m->has_volume ? m->volume : 0));
                }
            } else if (str_eq(name, STR("device"))) {
                buf_format(&b, "%sdevice: %.*s", before, (int)m->device_name.len, m->device_name.ptr);
            } else {
                sep = before;
            }
        }
        str after = spt_continue_label(v->state->session.session.continue_mode);
        buf_format(&b, "%safter: %.*s", sep, (int)after.len, after.ptr);
        if (!v->state->ui.mouse_capture) buf_put(&b, STR(" | mouse: off (select text)"));
        if (v->cast != nullptr && !spt_cast_is_listening(v->cast)) buf_put(&b, STR(" | play here: off"));
        *style = spt_component_playback_metadata;
    } else {
        shown = false;
    }
    *text = shown ? tui_arena_copy(f->arena, buf_str(&b)) : (str){0};
    buf_drop(&b);
    return shown;
}

// construct_playback_text: playback_format with each {...} it names filled in, a line per \n.
static void playback_text(struct tui_frame *f, const struct spt_view *v, const struct spt_playable *item,
                          const struct spt_playback_metadata *m, struct tui_text *out) {
    struct allocator *a = &f->arena->base;
    const struct spt_theme *theme = spt_ui_theme(v);
    str format = v->state->configs->app.playback_format;
    tui_text_init(out, a);
    struct tui_line line;
    tui_line_init(&line, a);
    size_t ptr = 0;
    for (size_t i = 0; i < format.len;) {
        // the regex \{.*?\}|\n: a newline, or a brace to the next closing one on its line
        size_t end = i;
        if (format.ptr[i] == '{') {
            for (end = i + 1; end < format.len && format.ptr[end] != '}' && format.ptr[end] != '\n'; end++) {
            }
            if (end >= format.len || format.ptr[end] != '}') end = i;
        }
        if (format.ptr[i] != '\n' && end == i) {
            i++;
            continue;
        }
        if (ptr < i) tui_line_push(&line, tui_span(str_slice(format, ptr, i - ptr)));
        if (format.ptr[i] == '\n') {
            tui_text_push_line(out, line);
            tui_line_init(&line, a);
            ptr = i + 1;
            i++;
            continue;
        }
        ptr = end + 1;
        str text = {0};
        enum spt_component style = spt_component_playback_metadata;
        if (playback_field(f, v, item, m, str_slice(format, i, end + 1 - i), &text, &style)) {
            tui_line_push(&line, tui_span_styled(text, spt_theme_component(theme, style)));
        }
        i = end + 1;
    }
    if (ptr < format.len) tui_line_push(&line, tui_span(str_slice(format, ptr, format.len - ptr)));
    if (line.len > 0) tui_text_push_line(out, line);
}

static void playback_progress_bar(struct tui_frame *f, const struct spt_view *v, int64_t progress_ms,
                                  int64_t duration_ms, struct tui_rect rect) {
    const struct spt_theme *theme = spt_ui_theme(v);
    // whole seconds, as chrono's num_seconds; a negative progress stays out of the ratio
    int64_t progress_s = progress_ms / 1000, duration_s = duration_ms / 1000;
    double ratio = duration_s != 0 ? (double)progress_s / (double)duration_s : 0.0;
    ratio = ratio < 0.0 ? 0.0 : ratio > 1.0 ? 1.0 : ratio;
    struct buf label;
    buf_init(&label, alloc_heap());
    spt_format_duration(&label, progress_ms);
    buf_put_byte(&label, '/');
    spt_format_duration(&label, duration_ms);
    struct tui_span span =
        tui_span_styled(tui_arena_copy(f->arena, buf_str(&label)), tui_style_add(tui_style(), TUI_BOLD));
    buf_drop(&label);
    if (v->state->configs->app.progress_bar_type == spt_progress_bar_line) {
        struct tui_line line = tui_line_of(&span, 1);
        struct tui_line_gauge gauge = tui_line_gauge();
        gauge.filled_style = spt_theme_component(theme, spt_component_playback_progress_bar);
        gauge.unfilled_style = spt_theme_component(theme, spt_component_playback_progress_bar_unfilled);
        gauge.ratio = ratio;
        gauge.label = &line;
        tui_line_gauge_render(&gauge, rect, f->buffer);
    } else {
        struct tui_gauge gauge = tui_gauge();
        gauge.gauge_style = spt_theme_component(theme, spt_component_playback_progress_bar);
        gauge.ratio = ratio;
        gauge.label = &span;
        tui_gauge_render(&gauge, rect, f->buffer);
    }
    // where it is, for a click on it
    v->state->ui.progress_bar = rect;
}

// A paragraph of s, wrapped with leading space trimmed.
static void playback_wrapped(struct tui_frame *f, str s, struct tui_rect rect) {
    struct tui_text text;
    tui_text_raw(&text, &f->arena->base, tui_arena_copy(f->arena, s));
    struct tui_paragraph p = tui_paragraph(&text);
    p.has_wrap = true;
    p.trim = true;
    tui_paragraph_render(&p, rect, f->buffer);
}

struct tui_rect spt_ui_playback(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    const struct spt_settings *app = &v->state->configs->app;
    // the window's rows and its borders: the top and bottom, or only one with the bar at the right
    size_t borders = app->progress_bar_position == spt_progress_bar_at_bottom ? 2 : 1;
    size_t rows = app->playback_window_height + borders;
    uint16_t height = rows > UINT16_MAX ? UINT16_MAX : (uint16_t)rows;
    struct tui_rect parts[2], window, other;
    if (app->playback_window_position == spt_position_top) {
        TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(height), TUI_FILL(0));
        window = parts[0];
        other = parts[1];
    } else {
        TUI_SPLIT(a, rect, tui_vertical, parts, TUI_FILL(0), TUI_LENGTH(height));
        window = parts[1];
        other = parts[0];
    }
    struct tui_rect inner = spt_ui_block(f, v, STR("Playback"), TUI_BORDER_ALL, window);

    struct spt_player_state *player = &v->state->player;
    if (player->has_playback && player->playback.has_item) {
        const struct spt_playable *item = &player->playback.item;
        struct tui_rect split[2];
        TUI_SPLIT(a, inner, tui_vertical, split, TUI_FILL(0), TUI_LENGTH(1));
        struct spt_playback_metadata shown; // also with none loaded here: what the session sent
        if (spt_player_metadata(player, &shown, a)) {
            struct tui_text text;
            playback_text(f, v, item, &shown, &text);
            struct tui_paragraph p = tui_paragraph(&text);
            tui_paragraph_render(&p, split[0], f->buffer);
        }
        int64_t duration_ms = 0;
        if (item->kind == spt_playable_track) duration_ms = spt_duration_ms(item->track.duration);
        else if (item->kind == spt_playable_episode) duration_ms = spt_duration_ms(item->episode.duration);
        else return other;
        int64_t progress_ms = 0;
        (void)spt_player_progress_ms(player, v->mono_ms, &progress_ms);
        if (progress_ms > duration_ms) progress_ms = duration_ms;
        spt_ui_progress_changes(v, progress_ms, duration_ms);
        playback_progress_bar(f, v, progress_ms, duration_ms, split[1]);
        return other;
    }

    if (spt_problem_get(spt_problem_screen, nullptr)) {
        playback_wrapped(f, spt_ui_unknown(v), inner);
    } else if (!player->playback_fetched) {
        // still waiting for the first playback: a spinner
        static const char *const frames[] = {"\xE2\xA0\x8B", "\xE2\xA0\x99", "\xE2\xA0\xB9", "\xE2\xA0\xB8",
                                             "\xE2\xA0\xBC", "\xE2\xA0\xB4", "\xE2\xA0\xA6", "\xE2\xA0\xA7",
                                             "\xE2\xA0\x87", "\xE2\xA0\x8F"};
        size_t frame = v->now_ms > 0 ? (size_t)(v->now_ms / 100) % (sizeof frames / sizeof frames[0]) : 0;
        spt_ui_changes_in(v, 100 - v->now_ms % 100);
        struct tui_rect rows3[3];
        TUI_SPLIT(a, inner, tui_vertical, rows3, TUI_FILL(1), TUI_LENGTH(1), TUI_FILL(1));
        struct tui_text text;
        tui_text_raw(&text, a, tui_arena_format(f->arena, "%s Loading...", frames[frame]));
        struct tui_paragraph p = tui_paragraph(&text);
        p.style = spt_theme_component(spt_ui_theme(v), spt_component_playback_metadata);
        p.alignment = tui_align_center;
        tui_paragraph_render(&p, rows3[1], f->buffer);
    } else if (player->has_playback) {
        // a device is active but Spotify names no song: what it was told to play didn't start
        str device = buf_str(&player->playback.device.name);
        playback_wrapped(f,
                         tui_arena_format(f->arena, "Spotify reports nothing playing on %.*s.", (int)device.len,
                                          device.ptr),
                         inner);
    } else {
        struct buf idle;
        buf_init(&idle, alloc_heap());
        spt_ui_idle_text(v, &idle);
        playback_wrapped(f, buf_str(&idle), inner);
        buf_drop(&idle);
    }
    return other;
}

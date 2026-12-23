// The pages (ui/page.rs): the library, search, context, browse, lyrics, queue, command help and logs
// pages, each drawn into the screen's main area.
#include "ui.h"
#include "base/utf8.h"

#include "base/dates.h"
#include "command.h"
#include "key.h"

// --- The parts the pages share ---------------------------------------------------------------------

// s through to_bidi_string, in the frame's arena.
static str page_bidi(struct tui_frame *f, str s) {
    struct buf out;
    buf_init(&out, &f->arena->base);
    spt_bidi(&out, s);
    return buf_str(&out);
}

// Paragraph::new(s).style(style) in rect.
static void page_say(struct tui_frame *f, str s, struct tui_style style, struct tui_rect rect) {
    struct tui_text text;
    tui_text_raw(&text, &f->arena->base, s);
    struct tui_paragraph p = tui_paragraph(&text);
    p.style = style;
    tui_paragraph_render(&p, rect, f->buffer);
}

// text, wrapped in rect.
static void page_wrapped(struct tui_frame *f, str text, struct tui_rect rect) {
    struct tui_text t;
    tui_text_raw(&t, &f->arena->base, text);
    struct tui_paragraph p = tui_paragraph(&t);
    p.has_wrap = true;
    p.trim = true;
    tui_paragraph_render(&p, rect, f->buffer);
}

// A page about what plays, with nothing to show: text, or that what plays isn't known.
static void page_nothing(struct tui_frame *f, const struct spt_view *v, str text, struct tui_rect rect) {
    str unknown = spt_ui_unknown(v);
    page_wrapped(f, unknown.len > 0 ? unknown : text, rect);
}

// What a page with nothing to show says, wrapped in rect: why its load failed, or that it is under way.
static void page_awaited(struct tui_frame *f, const struct spt_view *v, str key, str loading, struct tui_rect rect) {
    struct buf why;
    buf_init(&why, &f->arena->base);
    const bool failed = spt_loads_failed(&v->state->loads, key, &why);
    page_wrapped(f,
                 failed ? tui_arena_format(f->arena, "Couldn't load this: %.*s. It is tried again every half minute.",
                                           (int)why.len, why.ptr)
                        : loading,
                 rect);
}

// The search popup's query in lower case, as filtered_items_from_query takes it.
static str page_query(struct tui_frame *f, const struct spt_view *v) {
    struct buf lower;
    buf_init(&lower, &f->arena->base);
    spt_lowercase(&lower, spt_ui_search_query(&v->state->ui));
    return buf_str(&lower);
}

// What an empty list says: none, or while a search narrows it, that nothing in it matches.
static str page_none(str query, str none, str unmatched) {
    return query.len > 0 ? unmatched : none;
}

// A table cell of s, aligned right when right.
static struct tui_table_cell page_cell(struct tui_frame *f, str s, bool right) {
    struct tui_text text;
    tui_text_raw(&text, &f->arena->base, s);
    if (right) {
        text.has_alignment = true;
        text.alignment = tui_align_right;
    }
    return tui_table_cell(text);
}

// render_table_window: the selection moved onto one of len rows, then the table, whose rows are those from start on.
static void page_table_render(struct tui_frame *f, const struct tui_table *table, struct tui_rect rect, size_t len,
                              size_t start, struct spt_table_state *s) {
    spt_ui_adjust_table(s, len);
    struct tui_table_state shown = {.offset = s->offset > start ? s->offset - start : 0,
                                    .has_selected = s->selected.some,
                                    .selected = s->selected.value - start,
                                    .has_selected_column = s->selected_column.some,
                                    .selected_column = s->selected_column.value};
    tui_table_render(table, rect, f->buffer, &shown);
    s->offset = start + shown.offset;
    s->selected.some = shown.has_selected;
    s->selected.value = start + shown.selected;
    s->selected_column.some = shown.has_selected_column;
    s->selected_column.value = shown.selected_column;
}

// How many characters s has (chars().count()).
static size_t page_chars(str s) {
    return utf8_count(s);
}

static uint16_t page_u16(size_t n) {
    return n > UINT16_MAX ? UINT16_MAX : (uint16_t)n;
}

// A row's number: from 1, or (relative) its distance from the selected row, which keeps its own.
static str page_number(struct tui_frame *f, size_t id, bool relative, size_t selected) {
    size_t n = !relative || id == selected ? id + 1 : (id > selected ? id - selected : selected - id);
    return tui_arena_format(f->arena, "%zu", n);
}

// duration_cell: "m:ss", aligned right so the colons line up.
static struct tui_table_cell page_duration_cell(struct tui_frame *f, uint64_t secs) {
    return page_cell(f, tui_arena_format(f->arena, "%zu:%02zu", (size_t)(secs / 60), (size_t)(secs % 60)), true);
}

void spt_ui_human_time(struct buf *out, int64_t at_ms, int64_t now_ms) {
    // chrono_humanize 0.2's rough period, of the whole seconds between (toward zero)
    enum : int64_t { minute = 60, hour = 3600, day = 86400, week = 7 * 86400, month = 30 * 86400, year = 365 * 86400 };
    int64_t diff = at_ms - now_ms;
    int64_t secs = diff / 1000;
    int64_t n = secs < 0 ? -secs : secs;
    int64_t count = 0;
    const char *one = nullptr, *many = nullptr;
    if (n > 547 * day) {
        count = n / year > 2 ? n / year : 2, many = "years";
    } else if (n > 345 * day) {
        one = "a year";
    } else if (n > 45 * day) {
        count = n / month > 2 ? n / month : 2, many = "months";
    } else if (n > 29 * day) {
        one = "a month";
    } else if (n > 10 * day + 12 * hour) {
        count = n / week > 2 ? n / week : 2, many = "weeks";
    } else if (n > 6 * day + 12 * hour) {
        one = "a week";
    } else if (n > 36 * hour) {
        count = n / day > 2 ? n / day : 2, many = "days";
    } else if (n > 22 * hour) {
        one = "a day";
    } else if (n > 90 * minute) {
        count = n / hour > 2 ? n / hour : 2, many = "hours";
    } else if (n > 45 * minute) {
        one = "an hour";
    } else if (n > 90) {
        count = n / minute > 2 ? n / minute : 2, many = "minutes";
    } else if (n > 45) {
        one = "a minute";
    } else if (n > 10) {
        count = n, many = "seconds";
    } else {
        one = "now";
    }
    struct buf text;
    buf_init(&text, out->a);
    if (one != nullptr) buf_put(&text, str_from(one));
    else buf_format(&text, "%lld %s", (long long)count, many);
    // within ten seconds either way is the present
    if (n < 11) buf_put(out, buf_str(&text));
    else if (diff > 0) buf_format(out, "in %.*s", (int)text.len, text.ptr);
    else buf_format(out, "%.*s ago", (int)text.len, text.ptr);
    buf_drop(&text);
}

// The Added column: "%b %d, %Y" (UTC) when added over a month ago, else how long ago.
static str page_added(struct tui_frame *f, uint64_t added_at, int64_t now_ms) {
    int64_t at_ms = (int64_t)added_at * 1000;
    struct buf out;
    buf_init(&out, &f->arena->base);
    if (now_ms > at_ms + (int64_t)30 * 86400 * 1000) {
        date_format(&out, (struct date_moment){.unix = (int64_t)added_at}, "Jan 02, 2006");
    } else {
        spt_ui_human_time(&out, at_ms, now_ms);
    }
    return buf_str(&out);
}

// The table's header row in the table_header style.
static struct tui_row *page_header(struct tui_frame *f, const struct spt_view *v, struct tui_table_cell *cells,
                                   size_t count) {
    struct tui_row *row = ALLOC(&f->arena->base, struct tui_row, 1);
    *row = tui_row(cells, count);
    row->style = spt_theme_component(spt_ui_theme(v), spt_component_table_header);
    return row;
}

// The URI of what the playback plays, when it is of the kind, and the play or pause icon for it.
static str page_playing(struct tui_frame *f, const struct spt_view *v, enum spt_playable_kind kind, str *icon) {
    const struct spt_player_state *p = &v->state->player;
    const struct spt_settings *app = &v->state->configs->app;
    *icon = (str){0};
    if (!p->has_playback || !p->playback.has_item || p->playback.item.kind != kind) return (str){0};
    *icon = p->playback.is_playing ? app->play_icon : app->pause_icon;
    if (kind == spt_playable_track) return buf_str(&p->playback.item.uri);
    struct buf uri;
    buf_init(&uri, &f->arena->base);
    spt_id_uri(&uri, spt_id_episode, buf_str(&p->playback.item.episode.id.id));
    return buf_str(&uri);
}

// --- Track and episode tables ------------------------------------------------------------------------

// render_track_table: the tracks, the one playing marked, into the table state s (none draws nothing); none is said
// when there are no tracks.
static void page_track_table(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, bool active,
                             const struct spt_track *const *tracks, size_t n, str none, struct spt_table_state *s) {
    if (n == 0 && none.len > 0) {
        page_wrapped(f, none, rect);
        return;
    }
    if (s == nullptr) return;
    struct allocator *a = &f->arena->base;
    const struct spt_settings *app = &v->state->configs->app;
    const struct spt_theme *theme = spt_ui_theme(v);
    const struct spt_user_data *data = &v->state->data.user_data;
    str icon = {0};
    str playing_uri = page_playing(f, v, spt_playable_track, &icon);
    bool added = false;
    for (size_t i = 0; i < n; i++) added = added || tracks[i]->added_at > 0;
    bool relative = active && app->enable_relative_line_number && s->selected.some;
    size_t selected = s->selected.value;

    spt_ui_adjust_table(s, n);
    const size_t fit = rect.height > 1 ? (size_t)rect.height - 1 : 1; // the header takes a row
    const size_t start = spt_ui_window(n, fit, s->selected.value, s->offset);
    const size_t shown = n - start < fit ? n - start : fit;
    struct tui_row *rows = shown > 0 ? ALLOC(a, struct tui_row, shown) : nullptr;
    for (size_t i = start; i < start + shown; i++) {
        const struct spt_track *t = tracks[i];
        struct buf uri, name, artists, album;
        buf_init(&uri, a);
        buf_init(&name, a);
        buf_init(&artists, a);
        buf_init(&album, a);
        spt_id_uri(&uri, spt_id_track, buf_str(&t->id.id));
        spt_track_display_name(&name, t, app->explicit_icon);
        spt_track_artists_info(&artists, t);
        spt_track_album_info(&album, t);
        bool playing = playing_uri.len > 0 && str_eq(playing_uri, buf_str(&uri));
        struct tui_table_cell *cells = ALLOC(a, struct tui_table_cell, 8);
        cells[0] = page_cell(f, spt_user_data_is_liked(data, t) ? app->liked_icon : STR(""), false);
        if (spt_user_data_is_liked(data, t)) cells[0].style = spt_theme_component(theme, spt_component_like);
        cells[1] = page_cell(f, page_number(f, i, relative, selected), true);
        cells[2] = page_cell(f, playing ? icon : STR(""), false);
        cells[3] = page_cell(f, page_bidi(f, buf_str(&name)), false);
        cells[4] = page_cell(f, page_bidi(f, buf_str(&artists)), false);
        cells[5] = page_cell(f, page_bidi(f, buf_str(&album)), false);
        cells[6] = page_cell(f, added ? page_added(f, t->added_at, v->now_ms) : STR(""), false);
        cells[7] = page_duration_cell(f, t->duration.secs);
        rows[i - start] = tui_row(cells, 8);
        if (playing) rows[i - start].style = spt_theme_component(theme, spt_component_current_playing);
    }

    size_t play = page_chars(app->play_icon), pause = page_chars(app->pause_icon);
    size_t digits = 1;
    for (size_t k = n; k >= 10; k /= 10) digits++;
    struct tui_constraint *widths = ALLOC(a, struct tui_constraint, 8);
    widths[0] = TUI_LENGTH(page_u16(page_chars(app->liked_icon)));
    widths[1] = TUI_LENGTH(page_u16(digits));
    widths[2] = TUI_LENGTH(page_u16(play > pause ? play : pause));
    widths[3] = TUI_FILL(4);
    widths[4] = TUI_FILL(3);
    widths[5] = TUI_FILL(5);
    widths[6] = TUI_FILL(added ? 2 : 0);
    widths[7] = TUI_FILL(1);
    struct tui_table_cell *head = ALLOC(a, struct tui_table_cell, 8);
    head[0] = page_cell(f, STR(""), false);
    head[1] = page_cell(f, STR("#"), true);
    head[2] = page_cell(f, STR(""), false);
    head[3] = page_cell(f, STR("Title"), false);
    head[4] = page_cell(f, STR("Artists"), false);
    head[5] = page_cell(f, STR("Album"), false);
    head[6] = page_cell(f, added ? STR("Added") : STR(""), false);
    head[7] = page_cell(f, STR("Duration"), true);
    struct tui_table table = tui_table(rows, shown, widths, 8);
    table.header = page_header(f, v, head, 8);
    table.column_spacing = 2;
    table.row_highlight_style = spt_theme_selection(theme, active);
    page_table_render(f, &table, rect, n, start, s);
}

// render_episode_table: the show's episodes, the one playing marked.
static void page_episode_table(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, bool active,
                               const struct spt_episode *const *episodes, size_t n, struct spt_table_state *s) {
    if (s == nullptr) return;
    struct allocator *a = &f->arena->base;
    const struct spt_theme *theme = spt_ui_theme(v);
    str icon = {0};
    str playing_uri = page_playing(f, v, spt_playable_episode, &icon);
    bool relative = active && v->state->configs->app.enable_relative_line_number && s->selected.some;
    size_t selected = s->selected.value;
    spt_ui_adjust_table(s, n);
    const size_t fit = rect.height > 1 ? (size_t)rect.height - 1 : 1; // the header takes a row
    const size_t start = spt_ui_window(n, fit, s->selected.value, s->offset);
    const size_t shown = n - start < fit ? n - start : fit;
    struct tui_row *rows = shown > 0 ? ALLOC(a, struct tui_row, shown) : nullptr;
    for (size_t i = start; i < start + shown; i++) {
        const struct spt_episode *e = episodes[i];
        struct buf uri;
        buf_init(&uri, a);
        spt_id_uri(&uri, spt_id_episode, buf_str(&e->id.id));
        bool playing = playing_uri.len > 0 && str_eq(playing_uri, buf_str(&uri));
        struct tui_table_cell *cells = ALLOC(a, struct tui_table_cell, 4);
        cells[0] = page_cell(f, playing ? icon : page_number(f, i, relative, selected), false);
        cells[1] = page_cell(f, page_bidi(f, buf_str(&e->name)), false);
        cells[2] = page_cell(f, buf_str(&e->release_date), false);
        cells[3] = page_duration_cell(f, e->duration.secs);
        rows[i - start] = tui_row(cells, 4);
        if (playing) rows[i - start].style = spt_theme_component(theme, spt_component_current_playing);
    }
    struct tui_constraint *widths = ALLOC(a, struct tui_constraint, 4);
    widths[0] = TUI_LENGTH(4);
    widths[1] = TUI_FILL(6);
    widths[2] = TUI_FILL(2);
    widths[3] = TUI_FILL(1);
    struct tui_table_cell *head = ALLOC(a, struct tui_table_cell, 4);
    head[0] = page_cell(f, STR("#"), false);
    head[1] = page_cell(f, STR("Title"), false);
    head[2] = page_cell(f, STR("Date"), false);
    head[3] = page_cell(f, STR("Duration"), true);
    struct tui_table table = tui_table(rows, shown, widths, 4);
    table.header = page_header(f, v, head, 4);
    table.column_spacing = 2;
    table.row_highlight_style = spt_theme_selection(theme, active);
    page_table_render(f, &table, rect, n, start, s);
}

// The tracks the search popup's query keeps, as pointers.
static size_t page_filter_tracks(struct tui_frame *f, const struct spt_view *v, str query,
                                 const struct spt_track *tracks, size_t n, const struct spt_track ***out) {
    struct allocator *a = &f->arena->base;
    *out = n > 0 ? ALLOC(a, const struct spt_track *, n) : nullptr;
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        if (query.len == 0) { // thousands maybe, on every frame
            (*out)[count++] = &tracks[i];
            continue;
        }
        struct buf text;
        buf_init(&text, a);
        spt_track_display(&text, &tracks[i], v->state->configs->app.explicit_icon);
        if (spt_query_matches(query, buf_str(&text))) (*out)[count++] = &tracks[i];
    }
    return count;
}

// --- The context page --------------------------------------------------------------------------------

// The table state a context's tracks are drawn into: the artist's top or liked tracks', or the one
// track table; none when the page has no state yet (or a show's).
static struct spt_table_state *page_track_state(struct spt_context_variant *cv, bool liked) {
    if (!cv->state.some) return nullptr;
    struct spt_context_page_state *s = &cv->state.value;
    if (s->artist.some) return liked ? &s->artist.value.liked_track_table : &s->artist.value.top_track_table;
    if (s->playlist.some) return &s->playlist.value.track_table;
    if (s->album.some) return &s->album.value.track_table;
    if (s->tracks.some) return &s->tracks.value.track_table;
    return nullptr;
}

// render_artist_context_page_windows: the top tracks, the liked songs by the artist, and the
// albums beside the related artists.
static void page_artist(struct tui_frame *f, const struct spt_view *v, bool active, struct tui_rect rect,
                        struct spt_context_variant *cv, const struct spt_context *c) {
    struct allocator *a = &f->arena->base;
    str query = page_query(f, v);
    const struct spt_track **tracks = nullptr;
    size_t n_tracks = page_filter_tracks(f, v, query, c->tracks.items, c->tracks.len, &tracks);
    const struct spt_track **liked_all = nullptr;
    size_t n_liked_all = spt_user_data_liked_by_artist(&v->state->data.user_data, buf_str(&c->artist.id.id),
                                                       &liked_all, a);
    const struct spt_track **liked = n_liked_all > 0 ? ALLOC(a, const struct spt_track *, n_liked_all) : nullptr;
    size_t n_liked = 0;
    for (size_t i = 0; i < n_liked_all; i++) {
        if (query.len == 0) {
            liked[n_liked++] = liked_all[i];
            continue;
        }
        struct buf text;
        buf_init(&text, a);
        spt_track_display(&text, liked_all[i], v->state->configs->app.explicit_icon);
        if (spt_query_matches(query, buf_str(&text))) liked[n_liked++] = liked_all[i];
    }
    if (!cv->state.some || !cv->state.value.artist.some) return;
    struct spt_artist_page *ap = &cv->state.value.artist.value;
    enum spt_artist_focus focus = ap->focus;

    struct tui_rect rows[3], bottom[2];
    TUI_SPLIT(a, rect, tui_vertical, rows, TUI_FILL(1), TUI_FILL(1), TUI_FILL(2));
    struct tui_rect liked_rect = spt_ui_block(f, v, STR("Liked Songs"), TUI_BORDER_TOP, rows[1]);
    TUI_SPLIT(a, rows[2], tui_horizontal, bottom, TUI_RATIO(1, 2), TUI_RATIO(1, 2));
    struct tui_rect albums_rect = spt_ui_block(f, v, STR("Albums"), TUI_BORDER_TOP | TUI_BORDER_RIGHT, bottom[0]);
    struct tui_rect related_rect = spt_ui_block(f, v, STR("Related Artists"), TUI_BORDER_TOP, bottom[1]);

    // the albums: date, type and name
    struct tui_row *album_rows = c->albums.len > 0 ? ALLOC(a, struct tui_row, c->albums.len) : nullptr;
    size_t n_albums = 0;
    for (size_t i = 0; i < c->albums.len; i++) {
        const struct spt_album *al = &c->albums.items[i];
        struct buf text;
        buf_init(&text, a);
        spt_album_display(&text, al);
        if (!spt_query_matches(query, buf_str(&text))) continue;
        struct tui_table_cell *cells = ALLOC(a, struct tui_table_cell, 3);
        cells[0] = page_cell(f, buf_str(&al->release_date), false);
        cells[1] = page_cell(f, spt_album_type_word(al), false);
        cells[2] = page_cell(f, buf_str(&al->name), false);
        album_rows[n_albums++] = tui_row(cells, 3);
    }
    struct tui_constraint *widths = ALLOC(a, struct tui_constraint, 3);
    widths[0] = TUI_LENGTH(10);
    widths[1] = TUI_LENGTH(6);
    widths[2] = TUI_FILL(1);
    struct tui_table_cell *head = ALLOC(a, struct tui_table_cell, 3);
    head[0] = page_cell(f, STR("Date"), false);
    head[1] = page_cell(f, STR("Type"), false);
    head[2] = page_cell(f, STR("Name"), false);
    struct tui_table albums = tui_table(album_rows, n_albums, widths, 3);
    albums.header = page_header(f, v, head, 3);
    albums.column_spacing = 2;
    albums.row_highlight_style = spt_theme_selection(spt_ui_theme(v), active && focus == spt_artist_focus_albums);

    // the related artists, by name
    struct spt_ui_item *artists =
        c->related_artists.len > 0 ? ALLOC(a, struct spt_ui_item, c->related_artists.len) : nullptr;
    size_t n_artists = 0;
    for (size_t i = 0; i < c->related_artists.len; i++) {
        str name = buf_str(&c->related_artists.items[i].name);
        if (spt_query_matches(query, name)) artists[n_artists++] = (struct spt_ui_item){name, false};
    }

    page_track_table(f, v, rows[0], active && focus == spt_artist_focus_top_tracks, tracks, n_tracks,
                     page_none(query, STR("No songs"), STR("No song here has that in it")), &ap->top_track_table);
    page_track_table(f, v, liked_rect, active && focus == spt_artist_focus_liked_songs, liked, n_liked, STR(""),
                     &ap->liked_track_table); // the liked songs may not be loaded: nothing is claimed
    page_table_render(f, &albums, albums_rect, n_albums, 0, &ap->album_table);
    spt_ui_list(f, v, artists, n_artists, active && focus == spt_artist_focus_related_artists, related_rect,
                &ap->related_artist_list);
}

// What a context page says while its data loads.
static str page_loading_text(struct tui_frame *f, const struct spt_context_id *id) {
    if (id->tracks.some && str_starts_with(buf_str(&id->tracks.value.uri), STR("radio:"))) {
        str kind = buf_str(&id->tracks.value.kind);
        return tui_arena_format(f->arena, "Building the %.*s\xE2\x80\xA6", (int)kind.len, kind.ptr);
    }
    return STR("Loading...");
}

static void page_context(struct tui_frame *f, const struct spt_view *v, bool active, struct tui_rect rect,
                         struct spt_context_variant *cv) {
    struct allocator *a = &f->arena->base;
    struct spt_app_data *data = &v->state->data;
    const struct spt_theme *theme = spt_ui_theme(v);
    struct buf title;
    buf_init(&title, a);
    spt_context_page_title(&cv->context_page_type, &title);
    rect = spt_ui_block(f, v, buf_str(&title), TUI_BORDER_ALL, rect);
    if (!cv->id.some) {
        page_nothing(f, v,
                     spt_player_currently_playing(&v->state->player) == nullptr
                         ? STR("Nothing is playing")
                         : STR("What plays comes from no playlist, album, artist or show"),
                     rect);
        return;
    }
    struct buf uri;
    buf_init(&uri, a);
    spt_context_id_uri(&uri, &cv->id.value);
    const struct spt_context *c = spt_cache_shown(&data->caches.context, buf_str(&uri));
    if (c == nullptr) {
        page_awaited(f, v, buf_str(&uri), page_loading_text(f, &cv->id.value), rect);
        return;
    }

    // the context's description, and whether a playlist is followed
    struct tui_rect parts[2];
    TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(1), TUI_FILL(0));
    struct buf desc;
    buf_init(&desc, a);
    spt_context_description(&desc, c);
    if (c->kind == spt_context_playlist) {
        bool followed = spt_user_data_follows_playlist(&data->user_data, &c->playlist);
        buf_put(&desc, followed ? STR(" | Followed") : STR(" | Not Followed"));
    }
    page_say(f, buf_str(&desc), spt_theme_component(theme, spt_component_page_desc), parts[0]);
    rect = parts[1];

    str query = page_query(f, v);
    switch (c->kind) {
    case spt_context_artist: page_artist(f, v, active, rect, cv, c); return;
    case spt_context_playlist:
        if (c->playlist.desc.len > 0) {
            TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(1), TUI_FILL(0));
            page_say(f, buf_str(&c->playlist.desc), spt_theme_component(theme, spt_component_playlist_desc),
                     parts[0]);
            rect = parts[1];
        }
        [[fallthrough]];
    case spt_context_album:
    case spt_context_tracks: {
        const struct spt_track **tracks = nullptr;
        size_t n = page_filter_tracks(f, v, query, c->tracks.items, c->tracks.len, &tracks);
        page_track_table(f, v, rect, active, tracks, n,
                         page_none(query, STR("No songs here"), STR("No song here has that in it")),
                         page_track_state(cv, false));
        return;
    }
    case spt_context_show: {
        const struct spt_episode **episodes =
            c->episodes.len > 0 ? ALLOC(a, const struct spt_episode *, c->episodes.len) : nullptr;
        size_t n = 0;
        for (size_t i = 0; i < c->episodes.len; i++) {
            if (query.len == 0) {
                episodes[n++] = &c->episodes.items[i];
                continue;
            }
            struct buf text;
            buf_init(&text, a);
            spt_episode_display(&text, &c->episodes.items[i]);
            if (spt_query_matches(query, buf_str(&text))) episodes[n++] = &c->episodes.items[i];
        }
        struct spt_table_state *s =
            cv->state.some && cv->state.value.show.some ? &cv->state.value.show.value.episode_table : nullptr;
        if (n == 0) {
            page_wrapped(f, page_none(query, STR("No episodes"), STR("No episode here has that in it")), rect);
            return;
        }
        page_episode_table(f, v, rect, active, episodes, n, s);
        return;
    }
    }
}

// --- The search page ---------------------------------------------------------------------------------

// One window's items: each result's Display through to_bidi_string.
struct page_items {
    struct spt_ui_item *items;
    size_t count;
};

static void page_items_init(struct tui_frame *f, struct page_items *out, size_t len) {
    out->count = 0;
    out->items = len > 0 ? ALLOC(&f->arena->base, struct spt_ui_item, len) : nullptr;
}

// Takes text (in the frame's arena) as the next item.
static void page_items_push(struct tui_frame *f, struct page_items *out, struct buf *text) {
    out->items[out->count++] = (struct spt_ui_item){page_bidi(f, buf_str(text)), false};
}

// The six windows' items from the results.
static void page_search_items(struct tui_frame *f, const struct spt_view *v, const struct spt_search_results *r,
                              struct page_items items[6]) {
    struct allocator *a = &f->arena->base;
    struct buf text;
    page_items_init(f, &items[0], r->tracks.len);
    for (size_t i = 0; i < r->tracks.len; i++) {
        buf_init(&text, a);
        spt_track_display(&text, &r->tracks.items[i], v->state->configs->app.explicit_icon);
        page_items_push(f, &items[0], &text);
    }
    page_items_init(f, &items[1], r->albums.len);
    for (size_t i = 0; i < r->albums.len; i++) {
        buf_init(&text, a);
        spt_album_display(&text, &r->albums.items[i]);
        page_items_push(f, &items[1], &text);
    }
    page_items_init(f, &items[2], r->artists.len);
    for (size_t i = 0; i < r->artists.len; i++) {
        buf_init(&text, a);
        buf_put(&text, buf_str(&r->artists.items[i].name));
        page_items_push(f, &items[2], &text);
    }
    page_items_init(f, &items[3], r->playlists.len);
    for (size_t i = 0; i < r->playlists.len; i++) {
        buf_init(&text, a);
        spt_playlist_display(&text, &r->playlists.items[i]);
        page_items_push(f, &items[3], &text);
    }
    page_items_init(f, &items[4], r->shows.len);
    for (size_t i = 0; i < r->shows.len; i++) {
        buf_init(&text, a);
        buf_put(&text, buf_str(&r->shows.items[i].name));
        page_items_push(f, &items[4], &text);
    }
    page_items_init(f, &items[5], r->episodes.len);
    for (size_t i = 0; i < r->episodes.len; i++) {
        buf_init(&text, a);
        spt_episode_display(&text, &r->episodes.items[i]);
        page_items_push(f, &items[5], &text);
    }
}

static void page_search(struct tui_frame *f, const struct spt_view *v, bool active, struct tui_rect rect,
                        struct spt_search_variant *sv) {
    struct allocator *a = &f->arena->base;
    struct spt_memory_caches *caches = &v->state->data.caches;
    enum spt_search_focus focus = sv->state.focus;
    str query = buf_str(&sv->current_query);
    const struct spt_search_entry *entry = spt_cache_shown(&caches->search, query);
    const struct spt_search_results *results = spt_search_results(caches, query);

    rect = spt_ui_block(f, v, STR("Search"), TUI_BORDER_ALL, rect);
    str status = {0};
    if (entry != nullptr && entry->state == spt_search_loading) status = STR("Loading...");
    if (entry != nullptr && entry->state == spt_search_failed) {
        struct buf key, why;
        buf_init(&key, a);
        buf_init(&why, a);
        buf_format(&key, SPT_LOAD_SEARCH "%.*s", (int)query.len, query.ptr);
        (void)spt_loads_failed(&v->state->loads, buf_str(&key), &why);
        status = tui_arena_format(f->arena, "Search failed%s%.*s. It is tried again every half minute.",
                                  why.len > 0 ? ": " : "", (int)why.len, why.ptr);
    }

    // the query's line, with a rule under it while a status shows
    struct tui_rect parts[3];
    TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(status.len > 0 ? 2 : 1), TUI_FILL(0));
    struct tui_rect input = status.len > 0 ? spt_ui_block(f, v, STR(""), TUI_BORDER_BOTTOM, parts[0]) : parts[0];
    rect = parts[1];
    spt_ui_line_input(f, &sv->line_input, active && focus == spt_search_focus_input, input);
    if (status.len > 0) {
        TUI_SPLIT(a, rect, tui_vertical, parts, TUI_FILL(1), TUI_LENGTH(3), TUI_FILL(1));
        struct tui_text text;
        tui_text_raw(&text, a, status);
        struct tui_paragraph p = tui_paragraph(&text);
        p.alignment = tui_align_center;
        p.has_wrap = true;
        tui_paragraph_render(&p, parts[1], f->buffer);
        return;
    }

    // the six windows: a column of them, the focused one taller, or three rows of two
    bool horizontal = v->state->ui.orientation == spt_orientation_horizontal;
    struct tui_rect chunks[6];
    if (!horizontal) {
        struct tui_constraint constraints[6];
        for (size_t i = 0; i < 6; i++) {
            constraints[i] = focus == spt_search_focus_input ? TUI_RATIO(1, 6) : TUI_PERCENTAGE(15);
        }
        if (focus != spt_search_focus_input) constraints[(size_t)focus - 1] = TUI_PERCENTAGE(25);
        struct tui_layout layout = tui_layout(tui_vertical, constraints, 6);
        tui_layout_split(a, &layout, rect, chunks);
    } else {
        struct tui_rect thirds[3];
        TUI_SPLIT(a, rect, tui_vertical, thirds, TUI_RATIO(1, 3), TUI_RATIO(1, 3), TUI_RATIO(1, 3));
        for (size_t i = 0; i < 3; i++) {
            TUI_SPLIT(a, thirds[i], tui_horizontal, &chunks[i * 2], TUI_RATIO(1, 2), TUI_RATIO(1, 2));
        }
    }
    tui_borders left = horizontal ? TUI_BORDER_TOP | TUI_BORDER_RIGHT : TUI_BORDER_TOP;
    static const char *const titles[6] = {"Tracks", "Albums", "Artists", "Playlists", "Shows", "Episodes"};
    struct tui_rect windows[6];
    for (size_t i = 0; i < 6; i++) {
        windows[i] = spt_ui_block(f, v, str_from(titles[i]), i % 2 == 0 ? left : TUI_BORDER_TOP, chunks[i]);
    }

    struct page_items items[6] = {0};
    if (results != nullptr) page_search_items(f, v, results, items);
    struct spt_list_state *states[6] = {&sv->state.track_list,    &sv->state.album_list, &sv->state.artist_list,
                                        &sv->state.playlist_list, &sv->state.show_list,  &sv->state.episode_list};
    for (size_t i = 0; i < 6; i++) {
        bool window_active = active && (size_t)focus == i + 1;
        spt_ui_list(f, v, items[i].items, items[i].count, window_active, windows[i], states[i]);
        if (results != nullptr && items[i].count == 0) page_wrapped(f, STR("None found"), windows[i]);
    }
}

// --- The library and browse pages --------------------------------------------------------------------

// An empty part of the library: still loading, why it isn't here, or that there is none of it.
void spt_ui_empty(struct tui_frame *f, const struct spt_view *v, size_t count, str key, str none, struct tui_rect rect) {
    if (count > 0) return;
    page_awaited(f, v, key, spt_loads_awaited(&v->state->loads, key) ? STR("Loading...") : none, rect);
}

static void page_library(struct tui_frame *f, const struct spt_view *v, bool active, struct tui_rect rect,
                         struct spt_library_page *lp) {
    struct allocator *a = &f->arena->base;
    const struct spt_user_data *data = &v->state->data.user_data;
    const struct spt_settings *layout = &v->state->configs->app;
    struct spt_context_id playing = {0};
    struct buf playing_uri;
    buf_init(&playing_uri, a);
    if (spt_player_playing_context(&v->state->player, &playing, a)) spt_context_id_uri(&playing_uri, &playing);
    str context_uri = buf_str(&playing_uri);

    // the playlists, the saved albums and the followed artists, side by side or stacked
    bool horizontal = v->state->ui.orientation == spt_orientation_horizontal;
    struct tui_constraint constraints[3] = {
        TUI_PERCENTAGE((uint16_t)layout->library_playlist_percent),
        TUI_PERCENTAGE((uint16_t)layout->library_album_percent),
        TUI_PERCENTAGE((uint16_t)(100 - (layout->library_album_percent + layout->library_playlist_percent)))};
    struct tui_layout split = tui_layout(horizontal ? tui_horizontal : tui_vertical, constraints, 3);
    struct tui_rect chunks[3];
    tui_layout_split(a, &split, rect, chunks);
    tui_borders open = horizontal ? TUI_BORDER_TOP | TUI_BORDER_LEFT | TUI_BORDER_BOTTOM : TUI_BORDER_ALL;
    struct tui_rect playlist_rect = spt_ui_block(f, v, STR("Playlists"), open, chunks[0]);
    struct tui_rect album_rect = spt_ui_block(f, v, STR("Albums"), open, chunks[1]);
    struct tui_rect artist_rect = spt_ui_block(f, v, STR("Artists"), TUI_BORDER_ALL, chunks[2]);

    str query = page_query(f, v);
    struct spt_ui_item *playlists =
        data->playlists.len > 0 ? ALLOC(a, struct spt_ui_item, data->playlists.len) : nullptr;
    size_t n_playlists = 0;
    for (size_t i = 0; i < data->playlists.len; i++) {
        const struct spt_playlist_folder_item *item = &data->playlists.items[i];
        if (!spt_playlist_item_in_folder(item, lp->playlist_folder_id)) continue;
        struct buf text;
        buf_init(&text, a);
        spt_playlist_folder_item_display(&text, item);
        if (!spt_query_matches(query, buf_str(&text))) continue;
        bool is_playing = false;
        if (item->playlist.some && context_uri.len > 0) {
            struct buf uri;
            buf_init(&uri, a);
            spt_id_uri(&uri, spt_id_playlist, buf_str(&item->playlist.value.id.id));
            is_playing = str_eq(buf_str(&uri), context_uri);
        }
        playlists[n_playlists++] = (struct spt_ui_item){page_bidi(f, buf_str(&text)), is_playing};
    }
    struct spt_ui_item *albums =
        data->saved_albums.len > 0 ? ALLOC(a, struct spt_ui_item, data->saved_albums.len) : nullptr;
    size_t n_albums = 0;
    for (size_t i = 0; i < data->saved_albums.len; i++) {
        const struct spt_album *al = &data->saved_albums.items[i];
        struct buf text, uri;
        buf_init(&text, a);
        buf_init(&uri, a);
        spt_album_display(&text, al);
        if (!spt_query_matches(query, buf_str(&text))) continue;
        spt_id_uri(&uri, spt_id_album, buf_str(&al->id.id));
        bool is_playing = context_uri.len > 0 && str_eq(buf_str(&uri), context_uri);
        albums[n_albums++] = (struct spt_ui_item){page_bidi(f, buf_str(&text)), is_playing};
    }
    struct spt_ui_item *artists =
        data->followed_artists.len > 0 ? ALLOC(a, struct spt_ui_item, data->followed_artists.len) : nullptr;
    size_t n_artists = 0;
    for (size_t i = 0; i < data->followed_artists.len; i++) {
        const struct spt_artist *ar = &data->followed_artists.items[i];
        if (!spt_query_matches(query, buf_str(&ar->name))) continue;
        struct buf uri;
        buf_init(&uri, a);
        spt_id_uri(&uri, spt_id_artist, buf_str(&ar->id.id));
        bool is_playing = context_uri.len > 0 && str_eq(buf_str(&uri), context_uri);
        artists[n_artists++] = (struct spt_ui_item){page_bidi(f, buf_str(&ar->name)), is_playing};
    }

    enum spt_library_focus focus = lp->focus;
    bool playlist_active =
        active && focus != spt_library_focus_saved_albums && focus != spt_library_focus_followed_artists;
    spt_ui_list(f, v, playlists, n_playlists, playlist_active, playlist_rect, &lp->playlist_list);
    spt_ui_list(f, v, albums, n_albums, active && focus == spt_library_focus_saved_albums, album_rect,
                &lp->saved_album_list);
    spt_ui_list(f, v, artists, n_artists, active && focus == spt_library_focus_followed_artists, artist_rect,
                &lp->followed_artist_list);
    spt_ui_empty(f, v, data->playlists.len, STR(SPT_LOAD_PLAYLISTS), STR("No playlists"), playlist_rect);
    spt_ui_empty(f, v, data->saved_albums.len, STR(SPT_LOAD_ALBUMS), STR("No saved albums"), album_rect);
    spt_ui_empty(f, v, data->followed_artists.len, STR(SPT_LOAD_ARTISTS), STR("No followed artists"),
                       artist_rect);
}

static void page_browse(struct tui_frame *f, const struct spt_view *v, bool active, struct tui_rect rect,
                        struct spt_browse_page *bp) {
    struct allocator *a = &f->arena->base;
    const struct spt_browse_data *browse = &v->state->data.browse;
    str query = page_query(f, v);
    if (bp->category_list.some) {
        rect = spt_ui_block(f, v, STR("Categories"), TUI_BORDER_ALL, rect);
        if (!browse->categories.some) {
            page_awaited(f, v, STR(SPT_LOAD_CATEGORIES), STR("Loading..."), rect);
            return;
        }
        size_t len = browse->categories.value.len;
        struct spt_ui_item *items = len > 0 ? ALLOC(a, struct spt_ui_item, len) : nullptr;
        size_t n = 0;
        for (size_t i = 0; i < len; i++) {
            str name = buf_str(&browse->categories.value.items[i].name);
            if (spt_query_matches(query, name)) items[n++] = (struct spt_ui_item){name, false};
        }
        spt_ui_list(f, v, items, n, active, rect, &bp->category_list.value.state);
        return;
    }
    if (!bp->category_playlist_list.some) return;
    struct spt_category_playlists_page *cp = &bp->category_playlist_list.value;
    str name = buf_str(&cp->category.name);
    rect = spt_ui_block(f, v, tui_arena_format(f->arena, "%.*s Playlists", (int)name.len, name.ptr), TUI_BORDER_ALL,
                        rect);
    const struct spt_playlist_list *playlists = nullptr;
    for (size_t i = 0; i < browse->category_playlists.len; i++) {
        if (str_eq(buf_str(&browse->category_playlists.items[i].key), buf_str(&cp->category.id))) {
            playlists = &browse->category_playlists.items[i].value;
        }
    }
    if (playlists == nullptr) {
        str id = buf_str(&cp->category.id);
        page_awaited(f, v, tui_arena_format(f->arena, SPT_LOAD_CATEGORY "%.*s", (int)id.len, id.ptr),
                     STR("Loading..."), rect);
        return;
    }
    size_t len = playlists->items.len;
    struct spt_ui_item *items = len > 0 ? ALLOC(a, struct spt_ui_item, len) : nullptr;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        const struct spt_playlist *p = &playlists->items.items[i];
        struct buf text;
        buf_init(&text, a);
        spt_playlist_display(&text, p);
        if (spt_query_matches(query, buf_str(&text))) items[n++] = (struct spt_ui_item){buf_str(&p->name), false};
    }
    spt_ui_list(f, v, items, n, active, rect, &cp->state);
    if (n == 0) page_wrapped(f, page_none(query, STR("No playlists"), STR("No playlist here has that in its name")), rect);
}

// --- The lyrics, queue, command help and logs pages --------------------------------------------------

static void page_lyrics(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect,
                        const struct spt_lyrics_variant *lv) {
    struct allocator *a = &f->arena->base;
    const struct spt_theme *theme = spt_ui_theme(v);
    rect = spt_ui_block(f, v, STR("Lyrics"), TUI_BORDER_ALL, rect);
    struct tui_rect parts[2];
    TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(2), TUI_FILL(0));
    int64_t progress = 0;
    if (!spt_player_progress_ms(&v->state->player, v->mono_ms, &progress)) {
        page_nothing(f, v, STR("Nothing is playing"), rect);
        return;
    }
    const struct spt_lyrics *lyrics = spt_cache_get(&v->state->data.caches.lyrics, buf_str(&lv->track_uri), v->mono_ms);
    if (lyrics == nullptr) {
        page_awaited(f, v, buf_str(&lv->track_uri), STR("Loading..."), rect);
        return;
    }
    if (lyrics->none) {
        page_say(f, STR("This song has no lyrics on Spotify"), tui_style(), rect);
        return;
    }
    str track = page_bidi(f, buf_str(&lv->track)), artists = page_bidi(f, buf_str(&lv->artists));
    page_say(f, tui_arena_format(f->arena, "%.*s by %.*s", (int)track.len, track.ptr, (int)artists.len, artists.ptr),
             spt_theme_component(theme, spt_component_page_desc), parts[0]);

    // the line playing (1-based; 0 before the first), those before it played
    size_t last = 0, n = lyrics->lines.len;
    for (size_t i = 0; i < n; i++) {
        if (lyrics->lines.items[i].start_ms <= progress) last = i + 1;
    }
    struct tui_line *lines = n > 0 ? ALLOC(a, struct tui_line, n) : nullptr;
    struct tui_span *spans = n > 0 ? ALLOC(a, struct tui_span, n) : nullptr;
    for (size_t i = 0; i < n; i++) {
        spans[i] = tui_span(buf_str(&lyrics->lines.items[i].words));
        lines[i] = tui_line_of(&spans[i], 1);
        if (i + 1 < last) lines[i].style = spt_theme_component(theme, spt_component_lyrics_played);
        if (i + 1 == last) lines[i].style = spt_theme_component(theme, spt_component_lyrics_playing);
    }
    struct tui_text text = tui_text_of(lines, n);
    struct tui_paragraph p = tui_paragraph(&text);
    // the line playing stays in the middle once it passes the lower half
    size_t half = parts[1].height / 2;
    if (last >= half) p.scroll_y = page_u16(last - half);
    tui_paragraph_render(&p, parts[1], f->buffer);
}

// The scroll offset kept within len lines (the last, at most).
static size_t page_scroll(size_t *offset, size_t len) {
    if (len > 0 && *offset >= len) *offset = len - 1;
    return *offset;
}

struct page_command_keys {
    struct spt_command command;
    struct buf keys;
};

static void page_command_help(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, size_t *scroll) {
    struct allocator *a = &f->arena->base;
    const struct spt_theme *theme = spt_ui_theme(v);
    const struct spt_keymap_config *config = &v->state->configs->keymap;
    str query = page_query(f, v);
    // each command's keys, in the commands' order (a BTreeMap)
    size_t cap = config->keymaps.len, len = 0;
    struct page_command_keys *map = cap > 0 ? ALLOC(a, struct page_command_keys, cap) : nullptr;
    for (size_t i = 0; i < config->keymaps.len; i++) {
        const struct spt_keymap *km = &config->keymaps.items[i];
        struct buf text, keys;
        buf_init(&text, a);
        spt_keymap_write(&text, km);
        if (!spt_query_matches(query, buf_str(&text)) || km->command.kind == spt_command_none) continue;
        buf_init(&keys, a);
        spt_key_sequence_write(&keys, &km->key_sequence);
        size_t at = 0;
        while (at < len && spt_command_compare(map[at].command, km->command) < 0) at++;
        if (at < len && spt_command_compare(map[at].command, km->command) == 0) {
            buf_format(&map[at].keys, ", \"%.*s\"", (int)keys.len, keys.ptr);
            continue;
        }
        for (size_t j = len; j > at; j--) map[j] = map[j - 1];
        map[at].command = km->command;
        buf_init(&map[at].keys, a);
        buf_format(&map[at].keys, "\"%.*s\"", (int)keys.len, keys.ptr);
        len++;
    }
    size_t offset = page_scroll(scroll, len);
    rect = spt_ui_block(f, v, STR("Commands"), TUI_BORDER_ALL, rect);

    size_t n = len > offset ? len - offset : 0;
    struct tui_row *rows = n > 0 ? ALLOC(a, struct tui_row, n) : nullptr;
    for (size_t i = 0; i < n; i++) {
        const struct page_command_keys *e = &map[offset + i];
        struct buf debug, desc;
        buf_init(&debug, a);
        buf_init(&desc, a);
        spt_command_debug(&debug, e->command);
        spt_command_desc(&desc, e->command);
        struct tui_table_cell *cells = ALLOC(a, struct tui_table_cell, 3);
        // its name alone: what is in its braces, the description says in words
        cells[0] = page_cell(f, str_slice(buf_str(&debug), 0, str_find(buf_str(&debug), STR(" {"))), false);
        cells[1] = page_cell(f, tui_arena_format(f->arena, "[%.*s]", (int)e->keys.len, e->keys.ptr), false);
        cells[2] = page_cell(f, buf_str(&desc), false);
        rows[i] = tui_row(cells, 3);
        // the rows' colours take turns
        rows[i].style = (i + offset) % 2 == 0 ? spt_theme_component(theme, spt_component_secondary_row)
                                              : spt_theme_app(theme);
    }
    struct tui_constraint widths[3] = {TUI_PERCENTAGE(25), TUI_PERCENTAGE(25), TUI_PERCENTAGE(50)};
    struct tui_table_cell *head = ALLOC(a, struct tui_table_cell, 3);
    head[0] = page_cell(f, STR("Command"), false);
    head[1] = page_cell(f, STR("Shortcuts"), false);
    head[2] = page_cell(f, STR("Description"), false);
    struct tui_table table = tui_table(rows, n, widths, 3);
    table.header = page_header(f, v, head, 3);
    struct tui_table_state state = {0};
    tui_table_render(&table, rect, f->buffer, &state);
}

static void page_queue(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, size_t *scroll) {
    struct allocator *a = &f->arena->base;
    const struct spt_player_state *player = &v->state->player;
    rect = spt_ui_block(f, v, STR("Queue"), TUI_BORDER_ALL, rect);
    const struct spt_queue *q = &player->queue;
    if (!player->has_queue || q->len == 0) {
        page_nothing(f, v, STR("Nothing is queued"), rect);
        return;
    }
    size_t offset = page_scroll(scroll, q->len);
    size_t n = q->len > offset ? q->len - offset : 0;
    struct tui_row *rows = n > 0 ? ALLOC(a, struct tui_row, n) : nullptr;
    for (size_t i = 0; i < n; i++) {
        const struct spt_playable *item = &q->items[offset + i];
        str name = {0}, duration = {0};
        struct buf artists;
        buf_init(&artists, a);
        if (item->kind == spt_playable_track || item->kind == spt_playable_episode) {
            name = buf_str(&item->name);
            struct buf d;
            buf_init(&d, a);
            const struct spt_duration *dur =
                item->kind == spt_playable_track ? &item->track.duration : &item->episode.duration;
            spt_format_duration(&d, spt_duration_ms(*dur));
            duration = buf_str(&d);
        }
        if (item->kind == spt_playable_track) spt_track_artists_info(&artists, &item->track);
        if (item->kind == spt_playable_episode) buf_put(&artists, buf_str(&item->publisher));
        struct tui_table_cell *cells = ALLOC(a, struct tui_table_cell, 4);
        cells[0] = page_cell(f, tui_arena_format(f->arena, "%zu", offset + i + 1), false);
        cells[1] = page_cell(f, name, false);
        cells[2] = page_cell(f, buf_str(&artists), false);
        cells[3] = page_cell(f, duration, true);
        rows[i] = tui_row(cells, 4);
    }
    struct tui_constraint widths[4] = {TUI_PERCENTAGE(5), TUI_PERCENTAGE(40), TUI_PERCENTAGE(35), TUI_PERCENTAGE(20)};
    struct tui_table_cell *head = ALLOC(a, struct tui_table_cell, 4);
    head[0] = page_cell(f, STR("#"), false);
    head[1] = page_cell(f, STR("Title"), false);
    head[2] = page_cell(f, STR("Artists"), false);
    head[3] = page_cell(f, STR("Duration"), true);
    struct tui_table table = tui_table(rows, n, widths, 4);
    table.header = page_header(f, v, head, 4);
    struct tui_table_state state = {0};
    tui_table_render(&table, rect, f->buffer, &state);
}

static void page_logs(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, size_t *scroll) {
    struct allocator *a = &f->arena->base;
    rect = spt_ui_block(f, v, STR("Logs"), TUI_BORDER_ALL, rect);
    struct platform_buf_list logs;
    platform_buf_list_init(&logs, a);
    if (v->logs != nullptr) spt_log_lines_copy(v->logs, &logs);
    size_t offset = page_scroll(scroll, logs.len);
    size_t n = logs.len > offset ? logs.len - offset : 0;
    struct tui_line *lines = n > 0 ? ALLOC(a, struct tui_line, n) : nullptr;
    struct tui_span *spans = n > 0 ? ALLOC(a, struct tui_span, n) : nullptr;
    for (size_t i = 0; i < n; i++) {
        str line = buf_str(&logs.items[offset + i]);
        spans[i] = tui_span(line);
        lines[i] = tui_line_of(&spans[i], 1);
        if (str_find(line, STR("ERROR")) < line.len) {
            lines[i].style = tui_style_fg(tui_style(), TUI_COLOR(red));
        } else if (str_find(line, STR("WARN")) < line.len) {
            lines[i].style = tui_style_fg(tui_style(), TUI_COLOR(yellow));
        }
    }
    struct tui_text text = tui_text_of(lines, n);
    struct tui_paragraph p = tui_paragraph(&text);
    tui_paragraph_render(&p, rect, f->buffer);
}

void spt_ui_page(struct tui_frame *f, const struct spt_view *v, bool active, struct tui_rect rect) {
    struct spt_page *page = spt_ui_current_page(&v->state->ui);
    if (page->library.some) page_library(f, v, active, rect, &page->library.value.state);
    else if (page->search.some) page_search(f, v, active, rect, &page->search.value);
    else if (page->context.some) page_context(f, v, active, rect, &page->context.value);
    else if (page->browse.some) page_browse(f, v, active, rect, &page->browse.value.state);
    else if (page->lyrics.some) page_lyrics(f, v, rect, &page->lyrics.value);
    else if (page->queue.some) page_queue(f, v, rect, &page->queue.value.scroll_offset);
    else if (page->command_help.some) page_command_help(f, v, rect, &page->command_help.value.scroll_offset);
    else if (page->logs.some) page_logs(f, v, rect, &page->logs.value.scroll_offset);
}

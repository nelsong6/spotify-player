// The visualization in place of the page and the playback window (ui/streaming.rs's
// render_visualization_page): the ASCII cover at the left with its caption, the bars filling the
// rest, and a transport line beneath them.
#include "ui.h"

#include <math.h>

#include "cast.h"
#include "viz.h"
#include "yyjson.h"

// A bar's body from the base up, thinning toward the top like the cover's ramp.
static const char uiviz_body[] = "@%#*+=-:..";
#define UIVIZ_HUE_SWEEP 40.0f
#define UIVIZ_PI 3.14159265358979323846f

static struct tui_style uiviz_fg(struct tui_color c) { return tui_style_fg(tui_style(), c); }

static void uiviz_put(struct tui_buffer *b, uint16_t x, uint16_t y, char ch, struct tui_color fg) {
    struct tui_cell *cell = tui_buffer_cell(b, x, y);
    if (cell == nullptr) return;
    tui_cell_set_char(cell, (uint32_t)(unsigned char)ch);
    tui_cell_set_style(cell, uiviz_fg(fg));
}

// item_image_url: the first image of a track's album or an episode's show, from the playback's JSON.
static bool uiviz_cover_url(const struct spt_playback *p, struct buf *url) {
    yyjson_doc *doc = yyjson_read(p->json.ptr, p->json.len, 0);
    yyjson_val *item = yyjson_obj_get(yyjson_doc_get_root(doc), "item");
    yyjson_val *owner = yyjson_obj_get(item, p->item.kind == spt_playable_episode ? "show" : "album");
    yyjson_val *image_url = yyjson_obj_get(yyjson_arr_get(yyjson_obj_get(owner, "images"), 0), "url");
    bool found = p->item.kind != spt_playable_unknown && yyjson_is_str(image_url);
    if (found) buf_put(url, (str){yyjson_get_str(image_url), yyjson_get_len(image_url)});
    yyjson_doc_free(doc);
    return found;
}

// cover_caption: the track (or episode), its artists (or publisher) and its album (or show).
static bool uiviz_caption(struct tui_frame *f, const struct spt_playable *item, str out[3]) {
    struct buf parts[3], shown;
    for (size_t i = 0; i < 3; i++) buf_init(&parts[i], alloc_heap());
    bool known = true;
    if (item->kind == spt_playable_track) {
        buf_put(&parts[0], buf_str(&item->track.name));
        spt_track_artists_info(&parts[1], &item->track);
        if (item->track.album.some) buf_put(&parts[2], buf_str(&item->track.album.value.name));
    } else if (item->kind == spt_playable_episode) {
        buf_put(&parts[0], buf_str(&item->episode.name));
        buf_put(&parts[1], buf_str(&item->publisher));
        if (item->episode.show.some) buf_put(&parts[2], buf_str(&item->episode.show.value.name));
    } else {
        known = false;
    }
    for (size_t i = 0; i < 3; i++) {
        if (known) {
            buf_init(&shown, alloc_heap());
            spt_bidi(&shown, buf_str(&parts[i]));
            out[i] = tui_arena_copy(f->arena, buf_str(&shown));
            buf_drop(&shown);
        }
        buf_drop(&parts[i]);
    }
    return known;
}

// render_ascii_cover: the cover at the left of rect, as large as fits in half its width with its
// caption beneath; the area left for the bars, and the bars' colours, drawn from the cover's
// unless the theme sets them.
static struct tui_rect uiviz_cover(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect,
                                   struct spt_bar_colors *colors) {
    struct allocator *a = &f->arena->base;
    const struct spt_theme *theme = spt_ui_theme(v);
    spt_bar_colors_of(theme, nullptr, colors);
    enum spt_ascii_cover_mode mode = v->state->ui.screen.ascii_cover;
    const struct spt_player_state *player = &v->state->player;
    if (v->viz == nullptr || mode == spt_ascii_cover_off || !player->has_playback || !player->playback.has_item) {
        return rect;
    }
    struct buf url;
    buf_init(&url, alloc_heap());
    const struct spt_cover_image *img = nullptr;
    if (uiviz_cover_url(&player->playback, &url)) {
        img = spt_cache_get(&v->state->data.caches.images, buf_str(&url), v->mono_ms);
    }
    str caption[3];
    if (img == nullptr || !uiviz_caption(f, &player->playback.item, caption)) {
        buf_drop(&url);
        return rect;
    }
    uint16_t caption_height = 4; // a blank line, then the three
    // a cell is about twice as tall as it's wide, so a square cover is twice as wide as tall
    uint32_t tall = rect.height > caption_height ? (uint32_t)(rect.height - caption_height) * 2u : 0;
    uint16_t width = (uint16_t)(tall < rect.width / 2u ? tall : rect.width / 2u);
    uint16_t height = width / 2;
    struct tui_rect columns[3];
    TUI_SPLIT(a, rect, tui_horizontal, columns, TUI_LENGTH(width), TUI_LENGTH(1), TUI_FILL(0));
    const struct tui_constraint stack[] = {TUI_LENGTH(height), TUI_LENGTH(caption_height)};
    struct tui_layout l = tui_layout(tui_vertical, stack, 2);
    l.flex = tui_flex_center;
    struct tui_rect parts[2];
    tui_layout_split(a, &l, columns[0], parts);

    float levels[SPT_VIZ_BANDS];
    bool has_levels = spt_viz_band_levels(&v->viz->bands, v->mono_ms, levels);
    // the cover first: it draws the palette the caption is coloured from
    spt_ascii_cover_render(&v->viz->cover, mode, f->buffer, buf_str(&url), (const uint8_t *)img->rgb.ptr, img->width,
                           img->height, parts[0], has_levels ? levels : nullptr);
    buf_drop(&url);
    spt_bar_colors_of(theme, v->viz->cover.has_palette ? &v->viz->cover.palette : nullptr, colors);

    struct tui_text text;
    tui_text_init(&text, a);
    struct tui_line line;
    tui_line_init(&line, a);
    tui_text_push_line(&text, line);
    tui_line_init(&line, a);
    tui_line_push(&line, tui_span_styled(caption[0], tui_style_add(uiviz_fg(spt_bar_colors_accent(colors)), TUI_BOLD)));
    tui_text_push_line(&text, line);
    tui_line_init(&line, a);
    tui_line_push(&line, tui_span(caption[1]));
    tui_text_push_line(&text, line);
    tui_line_init(&line, a);
    tui_line_push(&line,
                  tui_span_styled(caption[2], tui_style_add(uiviz_fg(TUI_COLOR(dark_gray)), TUI_ITALIC)));
    tui_text_push_line(&text, line);
    struct tui_paragraph p = tui_paragraph(&text);
    p.alignment = tui_align_center;
    tui_paragraph_render(&p, parts[1], f->buffer);
    return columns[2];
}

// render_audio_visualization: the bands as ASCII bars filling rect, bass at the left.
static void uiviz_bars(struct tui_frame *f, const struct spt_view *v, const struct spt_bar_colors *colors,
                       struct tui_rect rect) {
    if (v->viz == nullptr) return;
    float levels[SPT_VIZ_BANDS], peaks[SPT_VIZ_BANDS];
    if (!spt_viz_band_levels(&v->viz->bands, v->mono_ms, levels)) return;
    if (tui_rect_is_empty(rect)) return;
    spt_viz_track_peaks(&v->viz->bands, levels, v->mono_ms, peaks);
    float rows = (float)rect.height;
    size_t width = rect.width;
    // columns share bands when the area is wider than the bands, and skip some when narrower
    float *heights = ALLOC(&f->arena->base, float, width);
    for (size_t col = 0; col < width; col++) heights[col] = levels[col * SPT_VIZ_BANDS / width] * rows;
    uint16_t bottom = (uint16_t)(tui_rect_bottom(rect) - 1);
    for (size_t col = 0; col < width; col++) {
        float h = heights[col];
        uint16_t x = (uint16_t)(rect.x + col);
        float turn = (UIVIZ_HUE_SWEEP * ((float)col / (float)width - 0.5f)) * (UIVIZ_PI / 180.0f);
        float sin = sinf(turn), cos = cosf(turn);
        uint16_t top = (uint16_t)h;
        for (uint16_t r = 0; r < top && r < rect.height; r++) {
            float t = (float)r / rows;
            char ch = uiviz_body[(size_t)(t * (float)(sizeof uiviz_body - 1))];
            uiviz_put(f->buffer, x, (uint16_t)(bottom - r), ch, spt_bar_colors_at(colors, t, sin, cos));
        }
        if (top < rect.height) {
            float left = col > 0 ? heights[col - 1] : h, right = col + 1 < width ? heights[col + 1] : h;
            uiviz_put(f->buffer, x, (uint16_t)(bottom - top), spt_viz_cap_glyph(left, h, right),
                      spt_bar_colors_at(colors, h / rows, sin, cos));
        }
        float peak = peaks[col * SPT_VIZ_BANDS / width];
        uint16_t peak_row = (uint16_t)(peak * rows);
        if (peak_row > top + 1 && peak_row < rect.height) {
            uiviz_put(f->buffer, x, (uint16_t)(bottom - peak_row), '\'', spt_bar_colors_at(colors, peak, sin, cos));
        }
    }
}

// render_transport: the play state, elapsed time, a progress line coloured like the bars, the
// duration, then the volume, device and what plays next.
static void uiviz_transport(struct tui_frame *f, const struct spt_view *v, const struct spt_bar_colors *colors,
                            struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    struct spt_state *s = v->state;
    const struct spt_app_config *app = &s->configs->app;
    // what a PC shows is the playback the session sent, also with none loaded
    struct spt_playback_metadata m;
    bool owned = false;
    if (s->player.has_buffered) {
        m = s->player.buffered; // borrowed
    } else if (s->player.has_playback) {
        spt_playback_metadata_of(&s->player.playback, &m, alloc_heap());
        owned = true;
    } else {
        return;
    }
    const struct spt_playable *item = spt_player_currently_playing(&s->player);
    int64_t duration_ms = 0;
    if (item != nullptr && item->kind == spt_playable_track) {
        duration_ms = spt_duration_ms(item->track.duration);
    } else if (item != nullptr && item->kind == spt_playable_episode) {
        duration_ms = spt_duration_ms(item->episode.duration);
    } else {
        if (owned) spt_playback_metadata_drop(&m);
        return;
    }
    int64_t progress_ms = 0;
    if (!spt_player_progress_ms(&s->player, v->mono_ms, &progress_ms)) progress_ms = 0;
    progress_ms = progress_ms < 0 ? 0 : progress_ms > duration_ms ? duration_ms : progress_ms;
    struct tui_color accent = spt_bar_colors_accent(colors);
    struct tui_style quiet = uiviz_fg(TUI_COLOR(dark_gray));

    struct buf text;
    buf_init(&text, alloc_heap());
    struct tui_line left;
    tui_line_init(&left, a);
    tui_line_push(&left, tui_span(STR(" ")));
    tui_line_push(&left, tui_span_styled(buf_str(m.is_playing ? &app->play_icon : &app->pause_icon),
                                         tui_style_add(uiviz_fg(accent), TUI_BOLD)));
    buf_put(&text, STR("  "));
    spt_format_duration(&text, progress_ms);
    buf_put_byte(&text, ' ');
    tui_line_push(&left, tui_span(tui_arena_copy(f->arena, buf_str(&text))));

    struct tui_line right;
    tui_line_init(&right, a);
    buf_clear(&text);
    buf_put_byte(&text, ' ');
    spt_format_duration(&text, duration_ms);
    tui_line_push(&right, tui_span_styled(tui_arena_copy(f->arena, buf_str(&text)), quiet));
    // repeat and shuffle show only while they're on
    for (size_t i = 0; i <= app->playback_metadata_fields.len + 3; i++) {
        const char *label = nullptr;
        buf_clear(&text);
        if (i < app->playback_metadata_fields.len) {
            str field = buf_str(&app->playback_metadata_fields.items[i]);
            if (str_eq(field, STR("volume"))) {
                label = "vol";
                if (m.has_mute) buf_format(&text, "%u%% muted", (unsigned)m.mute_state);
                else buf_format(&text, "%u%%", (unsigned)(m.has_volume ? m.volume : 0));
            } else if (str_eq(field, STR("device"))) {
                label = "on";
                buf_put(&text, buf_str(&m.device_name));
            } else if (str_eq(field, STR("repeat")) && m.repeat_state != spt_repeat_off) {
                label = "repeat";
                buf_put(&text, spt_repeat_state_decl.words[m.repeat_state]);
            } else if (str_eq(field, STR("shuffle")) && m.shuffle_state) {
                label = "shuffle";
                buf_put(&text, STR("on"));
            }
        } else if (i == app->playback_metadata_fields.len) {
            label = "next";
            buf_put(&text, spt_continue_label(s->session.session.continue_mode));
        } else if (i == app->playback_metadata_fields.len + 1 && !s->ui.mouse_capture) {
            label = "mouse";
            buf_put(&text, STR("off (select text)"));
        } else if (i == app->playback_metadata_fields.len + 2 && v->cast != nullptr && !spt_cast_is_listening(v->cast)) {
            label = "play here";
            buf_put(&text, STR("off"));
        }
        if (label == nullptr) continue;
        tui_line_push(&right, tui_span_styled(tui_arena_format(f->arena, "   %s ", label), quiet));
        tui_line_push(&right, tui_span(tui_arena_copy(f->arena, buf_str(&text))));
    }
    buf_drop(&text);
    if (owned) spt_playback_metadata_drop(&m);

    size_t lw = tui_line_width(&left), rw = tui_line_width(&right);
    struct tui_rect parts[3];
    TUI_SPLIT(a, rect, tui_horizontal, parts, TUI_LENGTH(lw > UINT16_MAX ? UINT16_MAX : (uint16_t)lw), TUI_FILL(1),
              TUI_LENGTH(rw > UINT16_MAX ? UINT16_MAX : (uint16_t)rw));
    tui_line_render(&left, parts[0], f->buffer);
    tui_line_render(&right, parts[2], f->buffer);

    struct tui_rect bar = parts[1];
    if (bar.width < 3) return;
    uiviz_put(f->buffer, bar.x, bar.y, '[', TUI_COLOR(dark_gray));
    uiviz_put(f->buffer, (uint16_t)(tui_rect_right(bar) - 1), bar.y, ']', TUI_COLOR(dark_gray));
    bar = tui_rect_inner(bar, (struct tui_margin){.horizontal = 1, .vertical = 0});
    size_t width = bar.width;
    int64_t whole = duration_ms > 1 ? duration_ms : 1;
    size_t filled = (size_t)((float)progress_ms / (float)whole * (float)width);
    for (size_t i = 0; i < width; i++) {
        uint16_t x = (uint16_t)(bar.x + i);
        if (i < filled) {
            uiviz_put(f->buffer, x, bar.y, '=',
                      spt_bar_colors_at(colors, 0.35f + 0.6f * (float)i / (float)width, 0.0f, 1.0f));
        } else if (i == filled) {
            uiviz_put(f->buffer, x, bar.y, '>', accent);
        } else {
            uiviz_put(f->buffer, x, bar.y, '.', TUI_COLOR(dark_gray));
        }
    }
    // a click on the line seeks, as on the playback window's progress bar
    s->ui.progress_bar = bar;
}

void spt_ui_visualization(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    // a blank line between the panel and the transport line
    struct tui_rect parts[3];
    TUI_SPLIT(a, rect, tui_vertical, parts, TUI_FILL(1), TUI_LENGTH(1), TUI_LENGTH(1));
    struct tui_style quiet = uiviz_fg(TUI_COLOR(dark_gray));
    struct tui_rect inner = spt_ui_styled_block(f, v, STR(" Visualization "), quiet, quiet, TUI_BORDER_ALL, parts[0]);
    struct spt_bar_colors colors;
    struct tui_rect bars = uiviz_cover(f, v, inner, &colors);
    uiviz_bars(f, v, &colors, bars);
    uiviz_transport(f, v, &colors, parts[2]);
}

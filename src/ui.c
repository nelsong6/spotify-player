// The screen (ui/mod.rs and ui/utils.rs): the order its windows are drawn in, and the parts they are
// drawn with.
#include "ui.h"
#include "base/utf8.h"

#include "key.h"
#include "screen_pc.h"
#include "viz.h"

// Every style at its default, for a UI with no theme yet.
static const struct spt_theme ui_default_theme;

const struct spt_theme *spt_ui_theme(const struct spt_view *v) {
    return v->state->ui.theme != nullptr ? v->state->ui.theme : &ui_default_theme;
}

struct tui_rect spt_ui_styled_block(struct tui_frame *f, const struct spt_view *v, str title,
                                    struct tui_style border_style, struct tui_style title_style, tui_borders borders,
                                    struct tui_rect rect) {
    enum spt_border_type type = v->state->configs->app.border_type;
    enum tui_border_type set = tui_border_plain;
    if (type == spt_border_rounded) set = tui_border_rounded;
    if (type == spt_border_double) set = tui_border_double;
    if (type == spt_border_thick) set = tui_border_thick;
    struct tui_block block = tui_block();
    block.borders = borders;
    block.border_style = border_style;
    block.border_set = tui_border_set_of(set);
    struct tui_rect inner = tui_block_inner(&block, rect);
    // Hidden is no borders, after the inner area is taken with them, so the windows keep their
    // spacing; the title moves in a column to line up with what's inside
    if (type == spt_border_hidden) {
        block.borders = TUI_BORDER_NONE;
        title = tui_arena_format(f->arena, " %.*s", (int)title.len, title.ptr);
    }
    struct tui_span span = tui_span_styled(title, title_style);
    struct tui_title t = {.line = tui_line_of(&span, 1)};
    block.titles = &t;
    block.title_count = 1;
    tui_block_render(&block, rect, f->buffer);
    return inner;
}

struct tui_rect spt_ui_block(struct tui_frame *f, const struct spt_view *v, str title, tui_borders borders,
                             struct tui_rect rect) {
    const struct spt_theme *theme = spt_ui_theme(v);
    return spt_ui_styled_block(f, v, title, spt_theme_component(theme, spt_component_border),
                               spt_theme_component(theme, spt_component_block_title), borders, rect);
}

void spt_ui_adjust_list(struct spt_list_state *s, size_t len) {
    if (s->selected.some) {
        if (s->selected.value >= len) s->selected.value = len > 0 ? len - 1 : 0;
    } else if (len > 0) {
        s->selected.some = true;
        s->selected.value = 0;
    }
}

void spt_ui_adjust_table(struct spt_table_state *s, size_t len) {
    if (s->selected.some) {
        if (s->selected.value >= len) s->selected.value = len > 0 ? len - 1 : 0;
    } else if (len > 0) {
        s->selected.some = true;
        s->selected.value = 0;
    }
}

size_t spt_ui_window(size_t count, size_t rows, size_t selected, size_t offset) {
    if (count == 0) return 0;
    if (rows == 0) rows = 1;
    if (offset >= count) offset = count - 1;
    if (selected < offset) return selected;
    return selected - offset >= rows ? selected - rows + 1 : offset;
}

static size_t ui_digits(size_t n) {
    size_t digits = 1;
    for (; n >= 10; n /= 10) digits++;
    return digits;
}

void spt_ui_list(struct tui_frame *f, const struct spt_view *v, const struct spt_ui_item *items, size_t count,
                 bool active, struct tui_rect rect, struct spt_list_state *state) {
    struct allocator *a = &f->arena->base;
    const struct spt_theme *theme = spt_ui_theme(v);
    // the numbers count from the place selected before it is moved onto an item
    bool numbered = active && v->state->configs->app.enable_relative_line_number && state->selected.some;
    size_t selected = state->selected.value;
    int width = ui_digits(count) < 2 ? 1 : 2;
    spt_ui_adjust_list(state, count);
    const size_t start = spt_ui_window(count, rect.height, state->selected.value, state->offset);
    const size_t shown = count - start < rect.height ? count - start : rect.height;
    struct tui_list_item *list = shown > 0 ? ALLOC(a, struct tui_list_item, shown) : nullptr;
    for (size_t i = start; i < start + shown; i++) {
        str text = items[i].text;
        if (numbered) {
            size_t diff = i > selected ? i - selected : selected - i;
            text = tui_arena_format(f->arena, "%*zu  %.*s", width, diff, (int)text.len, text.ptr);
        }
        tui_text_raw(&list[i - start].content, a, text);
        list[i - start].style = items[i].playing ? spt_theme_component(theme, spt_component_current_playing) : tui_style();
    }
    struct tui_list widget = tui_list(list, shown);
    widget.highlight_style = spt_theme_selection(theme, active);
    state->offset = start;
    if (shown == 0) return;
    struct tui_list_state from_start = {.has_selected = state->selected.some, .selected = state->selected.value - start};
    tui_list_render(&widget, rect, f->buffer, &from_start);
}

void spt_ui_format_genres(struct buf *out, const struct spt_genres *genres, uint8_t genre_num) {
    if (genre_num == 0) return;
    size_t len = genres->genres.len;
    for (size_t i = 0; i < len; i++) {
        buf_put(out, buf_str(&genres->genres.items[i]));
        if (i + 1 != len) {
            buf_put(out, STR(", "));
            if (i + 1 >= genre_num) {
                buf_put(out, STR("..."));
                break;
            }
        }
    }
}

void spt_ui_screen_text(const struct tui_buffer *b, struct platform_buf_list *out) {
    struct buf row;
    buf_init(&row, out->a);
    for (uint16_t y = 0; y < b->area.height; y++) {
        row.len = 0;
        for (uint16_t x = 0; x < b->area.width; x++) {
            buf_put(&row, tui_cell_symbol(&b->content[(size_t)y * b->area.width + x]));
        }
        // trim_end: up to the end of the last code point that isn't white space
        size_t end = 0;
        str s = buf_str(&row);
        for (size_t at = 0; at < s.len;) {
            size_t size = 0;
            uint32_t c = utf8_decode(s, at, &size);
            at += size > 0 ? size : 1;
            if (!utf8_is_space(c)) end = at;
        }
        platform_buf_list_push(out, str_slice(s, 0, end));
    }
    buf_drop(&row);
}

// Marks the screen as another PC's, at the right of the page's top border.
static void ui_lock(struct tui_frame *f, struct tui_rect rect) {
    struct tui_span span = tui_span(STR(" locked: space to take control "));
    struct tui_line line = tui_line_of(&span, 1);
    line.style = tui_style_add(tui_style_fg(tui_style(), TUI_COLOR(yellow)), TUI_BOLD);
    size_t wide = tui_line_width(&line);
    uint16_t room = rect.width >= 2 ? (uint16_t)(rect.width - 2) : 0;
    uint16_t width = wide < room ? (uint16_t)wide : room;
    uint16_t right = tui_rect_right(rect);
    uint16_t x = right >= width + 2 ? (uint16_t)(right - width - 2) : 0;
    tui_line_render(&line, tui_rect(x, rect.y, width, 1), f->buffer);
}

void spt_ui_draw(const struct spt_view *v, struct tui_frame *f) {
    struct allocator *a = &f->arena->base;
    struct tui_rect rect = f->area;
    // the app's background and foreground
    struct tui_block background = tui_block();
    background.style = spt_theme_app(spt_ui_theme(v));
    tui_block_render(&background, rect, f->buffer);

    // what's wrong takes the top row, above everything else, while anything is
    struct platform_buf_list shown;
    platform_buf_list_init(&shown, a);
    spt_ui_problems_shown(v, &shown);
    if (shown.len > 0) {
        struct tui_rect parts[2];
        TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(1), TUI_FILL(1));
        spt_ui_problems_render(f, &shown, v->now_ms, parts[0]);
        rect = parts[1];
    }
    platform_buf_list_drop(&shown);

    // the playback window, then the shortcut help, the popups, and the page; the visualization
    // carries the playback itself, in its caption and transport line
    if (!v->visualization) rect = spt_ui_playback(f, v, rect);
    struct tui_rect page_rect = rect;
    rect = spt_ui_shortcut_help(f, v, rect);
    bool page_active = true;
    struct tui_rect main_rect = spt_ui_popup(f, v, rect, &page_active);
    // the page, or the visualization; the analyzer skips its FFT while the visualization is hidden
    if (v->viz != nullptr) spt_viz_bands_set_enabled(&v->viz->bands, v->visualization);
    if (v->visualization) spt_ui_visualization(f, v, main_rect);
    else spt_ui_page(f, v, page_active, main_rect);

    // drawn over the page, so after it
    spt_ui_palette(f, v, page_rect);
    spt_ui_info(f, v, page_rect);
    if (v->screen != nullptr && spt_screen_is_locked(v->screen)) ui_lock(f, page_rect);
}

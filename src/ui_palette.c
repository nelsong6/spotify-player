// What is drawn over the page (ui/palette.rs and ui/info.rs): the command palette, from the frame
// fzt returned, and the info panel, as plain text the terminal can select.
#include "ui.h"
#include "base/utf8.h"

#include "key.h"
#include "yyjson.h"

static str palette_str(yyjson_val *v) {
    return yyjson_is_str(v) ? (str){yyjson_get_str(v), yyjson_get_len(v)} : (str){0};
}

// How many code points s has (chars().count()).
static size_t palette_chars(str s) {
    size_t n = 0;
    for (size_t at = 0; at < s.len; n++) {
        size_t size = 0;
        (void)utf8_decode(s, at, &size);
        at += size > 0 ? size : 1;
    }
    return n;
}

// Whether a code point's place is among fzt's match indices (an array of numbers, or null).
static bool palette_matched(yyjson_val *indices, size_t place) {
    size_t i = 0, max = 0;
    yyjson_val *index = nullptr;
    yyjson_arr_foreach(indices, i, max, index) {
        if (yyjson_is_uint(index) && yyjson_get_uint(index) == place) return true;
    }
    return false;
}

// text onto line, its matched code points in match_style and the rest in style, each run one span.
static void palette_highlight(struct tui_line *line, str text, yyjson_val *indices, struct tui_style style,
                              struct tui_style match_style) {
    size_t start = 0, place = 0;
    bool run_matched = false;
    for (size_t at = 0; at < text.len; place++) {
        size_t size = 0;
        (void)utf8_decode(text, at, &size);
        bool matched = palette_matched(indices, place);
        if (at > start && matched != run_matched) {
            tui_line_push(line, tui_span_styled(str_slice(text, start, at - start), run_matched ? match_style : style));
            start = at;
        }
        run_matched = matched;
        at += size > 0 ? size : 1;
    }
    if (text.len > start) {
        tui_line_push(line, tui_span_styled(str_slice(text, start, text.len - start), run_matched ? match_style : style));
    }
}

static size_t palette_depth(yyjson_val *row) {
    yyjson_val *depth = yyjson_obj_get(row, "depth");
    return yyjson_is_uint(depth) ? (size_t)yyjson_get_uint(depth) : 0;
}

// The prompt on its row and the menu's rows under it (render_open).
static void palette_open(struct tui_frame *f, const struct spt_view *v, yyjson_val *frame, struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    const struct spt_theme *theme = spt_ui_theme(v);
    struct tui_rect parts[3];
    TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(1), TUI_LENGTH(1), TUI_FILL(0));
    struct tui_style dim = tui_style_add(tui_style(), TUI_DIM);
    struct tui_style title = spt_theme_component(theme, spt_component_block_title);
    struct tui_style match_style = tui_style_add(title, TUI_BOLD);

    yyjson_val *prompt = yyjson_obj_get(frame, "prompt");
    struct tui_line line;
    tui_line_init(&line, a);
    tui_line_push(&line, tui_span_styled(STR("\xE2\x80\xBA "), title));
    size_t i = 0, max = 0;
    yyjson_val *scope = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(prompt, "scopePath"), i, max, scope) {
        str s = palette_str(scope);
        tui_line_push(&line, tui_span_styled(tui_arena_format(f->arena, "%.*s \xE2\x80\xBA ", (int)s.len, s.ptr), dim));
    }
    str query = palette_str(yyjson_obj_get(prompt, "query"));
    if (query.len == 0) {
        tui_line_push(&line, tui_span_styled(palette_str(yyjson_obj_get(prompt, "hint")), dim));
    } else {
        tui_line_push(&line, tui_span(query));
        tui_line_push(&line, tui_span_styled(palette_str(yyjson_obj_get(prompt, "ghost")), dim));
    }
    tui_line_render(&line, parts[0], f->buffer);

    yyjson_val *rows = yyjson_obj_get(frame, "rows");
    size_t count = yyjson_arr_size(rows), name_width = 0, selected = 0;
    bool found = false;
    yyjson_val *row = nullptr;
    yyjson_arr_foreach(rows, i, max, row) {
        size_t used = palette_depth(row) * 2 + 2 + palette_chars(palette_str(yyjson_obj_get(row, "name")));
        if (used > name_width) name_width = used;
        if (!found && yyjson_get_bool(yyjson_obj_get(row, "isSelected"))) {
            selected = i;
            found = true;
        }
    }
    name_width += 2;
    size_t height = parts[2].height;
    size_t offset = selected + 1 > height ? selected + 1 - height : 0;
    struct tui_style desc_style = spt_theme_component(theme, spt_component_playlist_desc);
    size_t shown = 0;
    struct tui_line *lines = count > 0 ? ALLOC(a, struct tui_line, count) : nullptr;
    yyjson_arr_foreach(rows, i, max, row) {
        if (i < offset || shown == height) continue;
        struct tui_line *l = &lines[shown++];
        tui_line_init(l, a);
        size_t depth = palette_depth(row);
        str name = palette_str(yyjson_obj_get(row, "name"));
        bool folder = yyjson_get_bool(yyjson_obj_get(row, "isFolder"));
        struct buf lead;
        buf_init(&lead, a);
        for (size_t d = 0; d < depth; d++) buf_put(&lead, STR("  "));
        buf_put(&lead, folder ? STR("\xE2\x96\xB8 ") : STR("  "));
        tui_line_push(l, tui_span(buf_str(&lead)));
        palette_highlight(l, name, yyjson_obj_get(row, "nameMatchIndices"), tui_style(), match_style);
        size_t used = depth * 2 + 2 + palette_chars(name);
        struct buf pad;
        buf_init(&pad, a);
        for (size_t p = used; p < name_width; p++) buf_put_byte(&pad, ' ');
        tui_line_push(l, tui_span(buf_str(&pad)));
        palette_highlight(l, palette_str(yyjson_obj_get(row, "description")),
                          yyjson_obj_get(row, "descMatchIndices"), desc_style, tui_style_patch(match_style, desc_style));
        if (yyjson_get_bool(yyjson_obj_get(row, "isSelected"))) l->style = spt_theme_selection(theme, true);
    }
    struct tui_text text = tui_text_of(lines, shown);
    struct tui_paragraph p = tui_paragraph(&text);
    tui_paragraph_render(&p, parts[2], f->buffer);
}

// A box over the page, titled title: said in it, or fzt's frame (JSON) drawn when nothing is said.
static void palette_box(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, str title, str said,
                        str frame) {
    struct allocator *a = &f->arena->base;
    struct tui_rect across[1], area[1];
    const struct tui_constraint width[] = {TUI_PERCENTAGE(70)}, height[] = {TUI_PERCENTAGE(70)};
    struct tui_layout l = tui_layout(tui_horizontal, width, 1);
    l.flex = tui_flex_center;
    tui_layout_split(a, &l, rect, across);
    l = tui_layout(tui_vertical, height, 1);
    l.flex = tui_flex_center;
    tui_layout_split(a, &l, across[0], area);
    tui_clear_render(area[0], f->buffer);
    struct tui_rect inner = spt_ui_block(f, v, title, TUI_BORDER_ALL, area[0]);
    if (said.len > 0) {
        struct tui_text text;
        tui_text_raw(&text, a,
                     tui_arena_format(f->arena, "%.*s\n\nPress any key to close.", (int)said.len, said.ptr));
        struct tui_paragraph p = tui_paragraph(&text);
        p.has_wrap = true;
        p.trim = false;
        tui_paragraph_render(&p, inner, f->buffer);
        return;
    }
    if (frame.len == 0) return;
    yyjson_doc *doc = yyjson_read(frame.ptr, frame.len, 0);
    if (doc == nullptr) return;
    palette_open(f, v, yyjson_doc_get_root(doc), inner);
    yyjson_doc_free(doc);
}

void spt_ui_palette(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect) {
    const struct spt_ui_state *ui = &v->state->ui;
    if (ui->local_popup == spt_popup_plays) {
        palette_box(f, v, rect, STR("Delete a play for good"), buf_str(&ui->local_said), buf_str(&ui->local_frame));
        return;
    }
    if (ui->local_popup != spt_popup_shared || !ui->screen.popup.some) return;
    const struct spt_popup *popup = &ui->screen.popup.value;
    if (!popup->command_palette.some) return;
    const struct spt_palette_popup *palette = &popup->command_palette.value;
    palette_box(f, v, rect, STR("Command palette"), palette->failed.some ? buf_str(&palette->failed.value) : STR(""),
                palette->shown.some ? buf_str(&palette->shown.value) : STR(""));
}

// --- The info panel ------------------------------------------------------------------------------------

#define INFO_HINT "Drag to select text. Press any key to close."
// The panel's borders, top and bottom or left and right.
#define INFO_BORDERS ((uint16_t)2)

void spt_ui_info_text(const struct platform_buf_list *labels, const struct platform_buf_list *values,
                      struct platform_buf_list *out) {
    size_t width = 0;
    for (size_t i = 0; i < labels->len; i++) {
        if (labels->items[i].len > width) width = labels->items[i].len;
    }
    width += 2;
    struct buf row;
    buf_init(&row, out->a);
    for (size_t i = 0; i < labels->len; i++) {
        row.len = 0;
        str label = buf_str(&labels->items[i]);
        buf_put(&row, label);
        // padded by characters, as format!'s {:<width$}
        for (size_t c = palette_chars(label); c < width; c++) buf_put_byte(&row, ' ');
        if (i < values->len) buf_put(&row, buf_str(&values->items[i]));
        platform_buf_list_push(out, buf_str(&row));
    }
    buf_drop(&row);
    platform_buf_list_push(out, STR(""));
    platform_buf_list_push(out, STR(INFO_HINT));
}

void spt_ui_info_paragraph(struct tui_frame *f, const struct platform_buf_list *text, struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    struct tui_line *lines = text->len > 0 ? ALLOC(a, struct tui_line, text->len) : nullptr;
    struct tui_style dim = tui_style_add(tui_style(), TUI_DIM);
    for (size_t i = 0; i < text->len; i++) {
        str row = buf_str(&text->items[i]);
        tui_line_init(&lines[i], a);
        tui_line_push(&lines[i], tui_span(row));
        if (str_eq(row, STR(INFO_HINT))) lines[i].style = dim;
    }
    struct tui_text t = tui_text_of(lines, text->len);
    struct tui_paragraph p = tui_paragraph(&t);
    p.has_wrap = true;
    p.trim = false;
    tui_paragraph_render(&p, rect, f->buffer);
}

struct tui_rect spt_ui_info_area(struct tui_frame *f, struct tui_rect rect, const struct platform_buf_list *text) {
    // wide enough that a value stays on one row, which is how it copies whole; a narrower terminal
    // wraps it
    size_t widest = 0;
    for (size_t i = 0; i < text->len; i++) {
        size_t w = tui_str_width(buf_str(&text->items[i]));
        if (w > widest) widest = w;
    }
    size_t wide = widest + INFO_BORDERS;
    uint16_t width = wide < rect.width ? (uint16_t)wide : rect.width;
    size_t inner = width > INFO_BORDERS ? (size_t)(width - INFO_BORDERS) : 1;
    size_t rows = 0;
    for (size_t i = 0; i < text->len; i++) {
        size_t w = tui_str_width(buf_str(&text->items[i]));
        size_t n = (w + inner - 1) / inner;
        // wrapping breaks at a space where it can, which can take one more row
        rows += n > 1 ? n + 1 : 1;
    }
    size_t tall = rows + INFO_BORDERS;
    uint16_t height = tall < rect.height ? (uint16_t)tall : rect.height;

    struct allocator *a = &f->arena->base;
    struct tui_rect across[1], area[1];
    const struct tui_constraint w[] = {TUI_LENGTH(width)}, h[] = {TUI_LENGTH(height)};
    struct tui_layout l = tui_layout(tui_horizontal, w, 1);
    l.flex = tui_flex_center;
    tui_layout_split(a, &l, rect, across);
    l = tui_layout(tui_vertical, h, 1);
    l.flex = tui_flex_center;
    tui_layout_split(a, &l, across[0], area);
    return area[0];
}

void spt_ui_info(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect) {
    const struct spt_ui_state *ui = &v->state->ui;
    if (ui->local_popup != spt_popup_info) return;
    struct platform_buf_list text;
    platform_buf_list_init(&text, &f->arena->base);
    spt_ui_info_text(&ui->info_labels, &ui->info_values, &text);
    struct tui_rect area = spt_ui_info_area(f, rect, &text);
    tui_clear_render(area, f->buffer);
    struct tui_rect inner = spt_ui_block(f, v, STR("Info"), TUI_BORDER_ALL, area);
    spt_ui_info_paragraph(f, &text, inner);
}

// The popups at the bottom of the page, and the shortcut help (ui/popup.rs).
#include "ui.h"

#include "cast.h"
#include "screen_pc.h"
#include "utils.h"

// A list popup of length rows at the bottom of rect (render_list_popup); the rest of rect.
static struct tui_rect popup_list(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, str title,
                                  const struct spt_ui_item *items, size_t count, uint16_t length,
                                  struct spt_list_state *state) {
    struct tui_rect parts[2];
    TUI_SPLIT(&f->arena->base, rect, tui_vertical, parts, TUI_FILL(0), TUI_LENGTH(length));
    struct tui_rect inner = spt_ui_block(f, v, title, TUI_BORDER_ALL, parts[1]);
    spt_ui_list(f, v, items, count, true, inner, state);
    return parts[0];
}

// The same of a part of the library: with no items it says why (spt_ui_empty).
static struct tui_rect popup_library(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, str title,
                                     const struct spt_ui_item *items, size_t count, uint16_t length,
                                     struct spt_list_state *state, str key, str none) {
    struct tui_rect parts[2];
    TUI_SPLIT(&f->arena->base, rect, tui_vertical, parts, TUI_FILL(0), TUI_LENGTH(length));
    struct tui_rect inner = spt_ui_block(f, v, title, TUI_BORDER_ALL, parts[1]);
    spt_ui_list(f, v, items, count, true, inner, state);
    spt_ui_empty(f, v, count, key, none, inner);
    return parts[0];
}

// A one-row popup with a bordered box at the bottom of rect, its text in it; the rest of rect.
static struct tui_rect popup_line(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, str title,
                                  str text) {
    struct tui_rect parts[2];
    TUI_SPLIT(&f->arena->base, rect, tui_vertical, parts, TUI_FILL(0), TUI_LENGTH(3));
    struct tui_rect inner = spt_ui_block(f, v, title, TUI_BORDER_ALL, parts[1]);
    struct tui_text t;
    tui_text_raw(&t, &f->arena->base, text);
    struct tui_paragraph p = tui_paragraph(&t);
    tui_paragraph_render(&p, inner, f->buffer);
    return parts[0];
}

// LineInput::widget: the text, with the cursor's character reversed when active (a space past the
// end). What follows the cursor starts one past it, as the Rust's does.
void spt_ui_line_input(struct tui_frame *f, const struct spt_line_input *in, bool active, struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    struct buf before, at, after;
    buf_init(&before, a);
    buf_init(&at, a);
    buf_init(&after, a);
    size_t len = in->line.len, cursor = in->cursor < len ? in->cursor : len;
    for (size_t i = 0; i < len; i++) {
        str ch = buf_str(&in->line.items[i]);
        if (!active || i < cursor) buf_put(&before, ch);
        else if (i == cursor) buf_put(&at, ch);
        else if (i > cursor) buf_put(&after, ch);
    }
    struct tui_line line;
    tui_line_init(&line, a);
    tui_line_push(&line, tui_span(buf_str(&before)));
    if (active) {
        if (cursor == len) buf_put_byte(&at, ' ');
        tui_line_push(&line, tui_span_styled(buf_str(&at), tui_style_add(tui_style(), TUI_REVERSED)));
        tui_line_push(&line, tui_span(buf_str(&after)));
    }
    struct tui_text text = tui_text_of(&line, 1);
    struct tui_paragraph p = tui_paragraph(&text);
    tui_paragraph_render(&p, rect, f->buffer);
}

static struct tui_rect popup_playlist_create(struct tui_frame *f, const struct spt_view *v,
                                             const struct spt_playlist_create_popup *pc, struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    struct tui_rect rows[2], halves[2];
    TUI_SPLIT(a, rect, tui_vertical, rows, TUI_MIN(0), TUI_LENGTH(3));
    TUI_SPLIT(a, rows[1], tui_horizontal, halves, TUI_PERCENTAGE(50), TUI_PERCENTAGE(50));
    struct tui_rect name = spt_ui_block(f, v, STR("Enter Name for New Playlist:"), TUI_BORDER_ALL, halves[0]);
    struct tui_rect desc = spt_ui_block(f, v, STR("Enter Description for New Playlist:"), TUI_BORDER_ALL, halves[1]);
    spt_ui_line_input(f, &pc->name, pc->current_field == spt_playlist_create_name, name);
    spt_ui_line_input(f, &pc->desc, pc->current_field == spt_playlist_create_desc, desc);
    return rows[0];
}

static struct tui_rect popup_actions(struct tui_frame *f, const struct spt_view *v, struct spt_action_popup *ap,
                                     struct tui_rect rect) {
    size_t count = 0;
    const enum spt_action *actions = spt_action_item_actions(&ap->item, &count);
    struct spt_ui_item *items = count > 0 ? ALLOC(&f->arena->base, struct spt_ui_item, count) : nullptr;
    for (size_t i = 0; i < count; i++) {
        str name = spt_action_name(actions[i]);
        items[i] = (struct spt_ui_item){tui_arena_format(f->arena, "[%zu] %.*s", i, (int)name.len, name.ptr), false};
    }
    str name = spt_action_item_name(&ap->item);
    str title = tui_arena_format(f->arena, "Actions on %.*s", (int)name.len, name.ptr);
    // two rows for the borders
    uint16_t length = count + 2 > UINT16_MAX ? UINT16_MAX : (uint16_t)(count + 2);
    return popup_list(f, v, rect, title, items, count, length, &ap->list);
}

static struct tui_rect popup_pcs(struct tui_frame *f, const struct spt_view *v, struct spt_list_state *state,
                                 struct tui_rect rect) {
    struct spt_pc_list pcs = {0};
    if (v->screen != nullptr) spt_screen_pcs(v->screen, &pcs, alloc_heap());
    size_t count = SPT_SCREEN_GROUP_COUNT + pcs.items.len;
    struct spt_ui_item *items = ALLOC(&f->arena->base, struct spt_ui_item, count);
    for (size_t g = 0; g < SPT_SCREEN_GROUP_COUNT; g++) {
        items[g] = (struct spt_ui_item){spt_screen_group_label((enum spt_screen_group)g), false};
    }
    for (size_t i = 0; i < pcs.items.len; i++) {
        const struct spt_pc *pc = &pcs.items.items[i];
        str text = tui_arena_format(f->arena, "%.*s | play here: %s", (int)pc->name.len, pc->name.ptr,
                                    pc->muted ? "off" : "on");
        items[SPT_SCREEN_GROUP_COUNT + i] = (struct spt_ui_item){text, str_eq(buf_str(&pc->id), v->host)};
    }
    struct tui_rect rest = popup_list(f, v, rect, STR("PCs"), items, count, 9, state);
    decl_drop(&spt_pc_list_decl, &pcs);
    return rest;
}

static struct tui_rect popup_outputs(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect) {
    struct spt_ui_state *ui = &v->state->ui;
    size_t count = ui->local_items.len;
    struct spt_ui_item *items = count > 0 ? ALLOC(&f->arena->base, struct spt_ui_item, count) : nullptr;
    for (size_t i = 0; i < count; i++) {
        str name = buf_str(&ui->local_items.items[i]);
        items[i] = (struct spt_ui_item){name, false};
        if (v->cast == nullptr) continue;
        enum spt_cast_output_choice choice = spt_cast_output_choice(v->cast, name);
        const char *plays = choice == spt_cast_output_default ? "default, always on"
                            : choice == spt_cast_output_on    ? "on"
                                                              : "off";
        items[i].text = tui_arena_format(f->arena, "%.*s | %s", (int)name.len, name.ptr, plays);
    }
    return popup_list(f, v, rect, STR("Outputs on this PC"), items, count, 7, &ui->local_list);
}

static struct tui_rect popup_themes(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect) {
    struct spt_ui_state *ui = &v->state->ui;
    size_t count = ui->local_items.len;
    struct spt_ui_item *items = count > 0 ? ALLOC(&f->arena->base, struct spt_ui_item, count) : nullptr;
    for (size_t i = 0; i < count; i++) items[i] = (struct spt_ui_item){buf_str(&ui->local_items.items[i]), false};
    return popup_list(f, v, rect, STR("Themes"), items, count, 7, &ui->local_list);
}

static struct tui_rect popup_playlists(struct tui_frame *f, const struct spt_view *v, struct spt_playlist_popup *pp,
                                       struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    const struct spt_user_data *data = &v->state->data.user_data;
    size_t folder = spt_playlist_popup_folder(&pp->action);
    str query = spt_playlist_popup_query(&pp->action);
    bool browse = pp->action.browse.some;
    struct buf lower;
    buf_init(&lower, a);
    spt_lowercase(&lower, query);
    struct spt_ui_item *items =
        data->playlists.len > 0 ? ALLOC(a, struct spt_ui_item, data->playlists.len) : nullptr;
    size_t count = 0;
    for (size_t i = 0; i < data->playlists.len; i++) {
        const struct spt_playlist_folder_item *item = &data->playlists.items[i];
        if (!spt_playlist_item_in_folder(item, folder)) continue;
        if (!browse && !spt_playlist_item_modifiable(data, item)) continue;
        struct buf text;
        buf_init(&text, a);
        spt_playlist_folder_item_display(&text, item);
        if (!spt_query_matches(buf_str(&lower), buf_str(&text))) continue;
        items[count++] = (struct spt_ui_item){buf_str(&text), false};
    }
    struct tui_rect parts[3];
    TUI_SPLIT(a, rect, tui_vertical, parts, TUI_LENGTH(3), TUI_FILL(0), TUI_LENGTH(10));
    struct tui_rect search = spt_ui_block(f, v, STR("Search Playlists (type to search, backspace on empty to close)"),
                                          TUI_BORDER_ALL, parts[0]);
    struct tui_text text;
    tui_text_raw(&text, a, tui_arena_format(f->arena, "\xF0\x9F\x94\x8D %.*s", (int)query.len, query.ptr));
    struct tui_paragraph p = tui_paragraph(&text);
    tui_paragraph_render(&p, search, f->buffer);
    return popup_library(f, v, parts[2], STR("User Playlists"), items, count, 10, &pp->list, STR(SPT_LOAD_PLAYLISTS),
                         query.len > 0 ? STR("No playlist here has that in its name")
                         : browse      ? STR("No playlists")
                                       : STR("No playlists that you can change"));
}

// A list popup of artists' names (Artist's Display).
static struct tui_rect popup_artists(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, str title,
                                     const struct spt_artist *artists, size_t count, uint16_t length,
                                     struct spt_list_state *state) {
    struct spt_ui_item *items = count > 0 ? ALLOC(&f->arena->base, struct spt_ui_item, count) : nullptr;
    for (size_t i = 0; i < count; i++) items[i] = (struct spt_ui_item){buf_str(&artists[i].name), false};
    return popup_list(f, v, rect, title, items, count, length, state);
}

static struct tui_rect popup_albums(struct tui_frame *f, const struct spt_view *v, struct spt_list_state *state,
                                    struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    const struct spt_user_data *data = &v->state->data.user_data;
    size_t count = data->saved_albums.len;
    struct spt_ui_item *items = count > 0 ? ALLOC(a, struct spt_ui_item, count) : nullptr;
    for (size_t i = 0; i < count; i++) {
        struct buf text;
        buf_init(&text, a);
        spt_album_display(&text, &data->saved_albums.items[i]);
        items[i] = (struct spt_ui_item){buf_str(&text), false};
    }
    return popup_library(f, v, rect, STR("User Saved Albums"), items, count, 7, state, STR(SPT_LOAD_ALBUMS),
                         STR("No saved albums"));
}

struct tui_rect spt_ui_popup(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, bool *page_active) {
    struct spt_ui_state *ui = &v->state->ui;
    *page_active = false;
    switch (ui->local_popup) {
    case spt_popup_theme_list: return popup_themes(f, v, rect);
    case spt_popup_output_list: return popup_outputs(f, v, rect);
    case spt_popup_plays:
    case spt_popup_info: return rect;
    case spt_popup_shared: break;
    }
    if (!ui->screen.popup.some) {
        *page_active = true;
        return rect;
    }
    struct spt_popup *p = &ui->screen.popup.value;
    const struct spt_user_data *data = &v->state->data.user_data;
    if (p->playlist_create.some) {
        *page_active = true;
        return popup_playlist_create(f, v, &p->playlist_create.value, rect);
    }
    if (p->search.some) {
        *page_active = true;
        str query = buf_str(&p->search.value.query);
        return popup_line(f, v, rect, STR("Search"), tui_arena_format(f->arena, "/%.*s", (int)query.len, query.ptr));
    }
    if (p->confirm_action.some) {
        *page_active = true;
        str message = buf_str(&p->confirm_action.value.message);
        return popup_line(f, v, rect, STR("Confirm"),
                          tui_arena_format(f->arena, "%.*s (y/n)", (int)message.len, message.ptr));
    }
    if (p->action_list.some) return popup_actions(f, v, &p->action_list.value.t, rect);
    if (p->pc_list.some) return popup_pcs(f, v, &p->pc_list.value, rect);
    if (p->user_playlist_list.some) return popup_playlists(f, v, &p->user_playlist_list.value.t, rect);
    if (p->user_followed_artist_list.some) {
        const size_t count = data->followed_artists.len;
        struct spt_ui_item *items = count > 0 ? ALLOC(&f->arena->base, struct spt_ui_item, count) : nullptr;
        for (size_t i = 0; i < count; i++) {
            items[i] = (struct spt_ui_item){buf_str(&data->followed_artists.items[i].name), false};
        }
        return popup_library(f, v, rect, STR("User Followed Artists"), items, count, 7,
                             &p->user_followed_artist_list.value, STR(SPT_LOAD_ARTISTS), STR("No followed artists"));
    }
    if (p->user_saved_album_list.some) return popup_albums(f, v, &p->user_saved_album_list.value, rect);
    if (p->artist_list.some) {
        struct spt_artist_popup *ap = &p->artist_list.value.t;
        return popup_artists(f, v, rect, STR("Artists"), ap->artists.items, ap->artists.len, 5, &ap->list);
    }
    // the command palette is drawn over the page
    return rect;
}

// Whether prefix's keys begin seq's (KeySequence::is_prefix).
static bool popup_is_prefix(const struct spt_key_sequence *prefix, const struct spt_key_sequence *seq) {
    if (prefix->len > seq->len) return false;
    for (uint8_t i = 0; i < prefix->len; i++) {
        if (!spt_key_eq(prefix->keys[i], seq->keys[i])) return false;
    }
    return true;
}

struct tui_rect spt_ui_shortcut_help(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect) {
    struct allocator *a = &f->arena->base;
    const struct spt_key_sequence *input = &v->state->ui.input;
    if (input->len == 0) return rect;
    const struct spt_keymap_config *config = &v->state->configs->keymap;
    // each keymap the keys so far begin, by the keys left to type and its command
    size_t count = 0;
    str *matches = config->keymaps.len > 0 ? ALLOC(a, str, config->keymaps.len) : nullptr;
    for (size_t i = 0; i < config->keymaps.len; i++) {
        const struct spt_keymap *km = &config->keymaps.items[i];
        if (!popup_is_prefix(input, &km->key_sequence)) continue;
        if (km->key_sequence.len == input->len || km->command.kind == spt_command_none) continue;
        struct spt_key_sequence rest = {.len = (uint8_t)(km->key_sequence.len - input->len)};
        for (uint8_t k = 0; k < rest.len; k++) rest.keys[k] = km->key_sequence.keys[input->len + k];
        struct buf text;
        buf_init(&text, a);
        spt_key_sequence_write(&text, &rest);
        buf_put(&text, STR(": "));
        spt_command_debug(&text, km->command);
        matches[count++] = buf_str(&text);
    }
    if (count == 0) return rect;

    struct tui_rect parts[2];
    TUI_SPLIT(a, rect, tui_vertical, parts, TUI_FILL(0), TUI_LENGTH(7));
    struct tui_rect inner = spt_ui_block(f, v, STR("Shortcuts"), TUI_BORDER_ALL, parts[1]);
    // three to a row
    size_t row_count = (count + 2) / 3;
    struct tui_row *rows = ALLOC(a, struct tui_row, row_count);
    struct tui_table_cell *cells = ALLOC(a, struct tui_table_cell, count);
    for (size_t i = 0; i < count; i++) {
        struct tui_text text;
        tui_text_raw(&text, a, matches[i]);
        cells[i] = tui_table_cell(text);
    }
    for (size_t r = 0; r < row_count; r++) {
        size_t first = r * 3, n = count - first < 3 ? count - first : 3;
        rows[r] = tui_row(&cells[first], n);
    }
    static const struct tui_constraint widths[] = {TUI_RATIO(1, 3), TUI_RATIO(1, 3), TUI_RATIO(1, 3)};
    struct tui_table table = tui_table(rows, row_count, widths, 3);
    struct tui_table_state state = {0};
    tui_table_render(&table, inner, f->buffer, &state);
    return parts[0];
}

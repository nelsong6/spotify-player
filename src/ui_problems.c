// The row at the top of the screen that says what's wrong, while anything is (ui/problems.rs).
#include "ui.h"

#include "platform/system.h"
#include "screen_pc.h"

// A request a person asked for shows once it has run this long, a whole second.
#define PROBLEMS_SLOW_ACTION_MS ((uint64_t)1000)
// How long each of several problems shows before the next.
#define PROBLEMS_TURN_SECS ((int64_t)4)
// A lasting problem says when it started once it has lasted this long.
#define PROBLEMS_SAY_SINCE_AFTER_MS ((int64_t)60000)

void spt_ui_duration(struct buf *out, uint64_t secs) {
    if (secs < 60) {
        buf_format(out, "%zu s", (size_t)secs);
    } else if (secs < 3600) {
        buf_format(out, "%zu min", (size_t)((secs + 59) / 60));
    } else {
        buf_format(out, "%zu h %zu min", (size_t)(secs / 3600), (size_t)(secs % 3600 / 60));
    }
}

static int64_t problems_floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

void spt_ui_problem_describe(struct buf *out, const struct spt_problem *p, int64_t now_ms) {
    str text = buf_str(&p->text);
    if (p->until_ms.some && p->kind.kind == spt_problem_waiting) {
        int64_t left = p->until_ms.value - now_ms;
        buf_put(out, text);
        buf_put(out, STR(": "));
        spt_ui_duration(out, left > 0 ? (uint64_t)left / 1000 : 0);
        buf_put(out, STR(" left"));
        return;
    }
    if (!p->until_ms.some && now_ms - p->since_ms >= PROBLEMS_SAY_SINCE_AFTER_MS) {
        // the local time it started, as chrono's "%-I:%M %p"
        int64_t secs = problems_floor_div(p->since_ms, 1000);
        int64_t local = secs + platform_utc_offset(secs);
        int64_t day = local - problems_floor_div(local, 86400) * 86400;
        int hour = (int)(day / 3600);
        int minute = (int)(day % 3600 / 60);
        int twelve = hour % 12 == 0 ? 12 : hour % 12;
        buf_format(out, "%.*s (since %d:%02d %s)", (int)text.len, text.ptr, twelve, minute, hour < 12 ? "AM" : "PM");
        return;
    }
    buf_put(out, text);
}

// When the row says p otherwise: it is over, less of its time is left (by the second, then by the minute), or it has
// lasted long enough to say since when.
static void problems_changes(const struct spt_view *v, const struct spt_problem *p) {
    if (!p->until_ms.some) {
        const int64_t lasted = v->now_ms - p->since_ms;
        if (lasted < PROBLEMS_SAY_SINCE_AFTER_MS) spt_ui_changes_in(v, PROBLEMS_SAY_SINCE_AFTER_MS - lasted);
        return;
    }
    const int64_t left = p->until_ms.value - v->now_ms;
    const int64_t step = left < 60000 ? 1000 : 60000;
    spt_ui_changes_in(v, p->kind.kind == spt_problem_waiting ? left % step + 1 : left);
}

struct problems_entry {
    enum spt_problem_kind kind;
    struct buf text;
};

void spt_ui_problems_shown(const struct spt_view *v, struct platform_buf_list *out) {
    struct allocator *a = alloc_heap();
    struct spt_problems here = {0}, session = {0};
    spt_problems_current(&here, a);
    if (v->screen != nullptr) spt_screen_session_problems(v->screen, &session, a);
    size_t cap = here.items.len + session.items.len + 1, len = 0;
    struct problems_entry *entries = ALLOC(a, struct problems_entry, cap);
    for (size_t i = 0; i < here.items.len; i++) {
        const struct spt_problem *p = &here.items.items[i];
        entries[len].kind = p->kind.kind;
        buf_init(&entries[len].text, a);
        spt_ui_problem_describe(&entries[len++].text, p, v->now_ms);
        problems_changes(v, p);
    }
    for (size_t i = 0; i < session.items.len; i++) {
        const struct spt_problem *p = &session.items.items[i];
        if (!spt_problem_is_current(p, v->now_ms)) continue;
        entries[len].kind = p->kind.kind;
        buf_init(&entries[len].text, a);
        spt_ui_problem_describe(&entries[len++].text, p, v->now_ms);
        problems_changes(v, p);
    }
    str action = {0};
    uint64_t running_ms = 0;
    const bool asked = spt_request_slowest_action(&v->state->requests, &action, &running_ms);
    if (asked) spt_ui_changes_in(v, 1000 - (int64_t)(running_ms % 1000));
    if (asked && running_ms >= PROBLEMS_SLOW_ACTION_MS) {
        struct buf *text = &entries[len].text;
        entries[len++].kind = spt_problem_command;
        buf_init(text, a);
        // capitalized: the actions are the program's own words, in ASCII
        if (action.len > 0) {
            char first = action.ptr[0];
            buf_put_byte(text, first >= 'a' && first <= 'z' ? (char)(first - 'a' + 'A') : first);
            buf_put(text, str_slice(action, 1, action.len - 1));
        }
        buf_put(text, STR(": waiting for an answer, "));
        spt_ui_duration(text, running_ms / 1000);
    }
    // sort_by_key, which keeps the order of those of a kind
    for (size_t i = 1; i < len; i++) {
        struct problems_entry e = entries[i];
        size_t j = i;
        for (; j > 0 && entries[j - 1].kind > e.kind; j--) entries[j] = entries[j - 1];
        entries[j] = e;
    }
    for (size_t i = 0; i < len; i++) {
        platform_buf_list_push(out, buf_str(&entries[i].text));
        buf_drop(&entries[i].text);
    }
    ALLOC_DROP(a, entries, cap);
    decl_drop(&spt_problems_decl, &here);
    decl_drop(&spt_problems_decl, &session);
}

void spt_ui_problems_render(struct tui_frame *f, const struct spt_view *v, const struct platform_buf_list *shown,
                            struct tui_rect rect) {
    if (shown->len == 0) return;
    const int64_t turn_ms = PROBLEMS_TURN_SECS * 1000;
    int64_t turn = problems_floor_div(v->now_ms, turn_ms);
    if (shown->len > 1) spt_ui_changes_in(v, (turn + 1) * turn_ms - v->now_ms);
    size_t index = turn > 0 ? (size_t)turn % shown->len : 0;
    str item = buf_str(&shown->items[index]);
    str text = shown->len == 1 ? tui_arena_format(f->arena, " ! %.*s", (int)item.len, item.ptr)
                               : tui_arena_format(f->arena, " ! %zu/%zu %.*s", index + 1, shown->len,
                                                  (int)item.len, item.ptr);
    struct tui_span span = tui_span(text);
    struct tui_line line = tui_line_of(&span, 1);
    line.style = tui_style_add(tui_style_bg(tui_style_fg(tui_style(), TUI_COLOR(white)), TUI_COLOR(red)), TUI_BOLD);
    tui_line_render(&line, rect, f->buffer);
}

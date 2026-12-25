// The screen as the terminal shows it (ui/): the problems row, the playback window, the popups,
// the page, the command palette and the info panel over it, and the lock mark. The visualization
// comes with its own file; until then its area stays empty.
#ifndef SPT_UI_H
#define SPT_UI_H

#include "app_state.h"
#include "platform/text.h"
#include "problem.h"
#include "tui.h"
#include "tui_widgets.h"
#include "utils.h"

struct spt_screen_link;
struct spt_cast;

// What a draw reads besides the state, which the caller holds locked for it.
struct spt_viz;

struct spt_view {
    struct spt_state *state;
    struct spt_screen_link *screen; // the session's screen, or nullptr (no session)
    struct spt_cast *cast;          // this PC's audio, or nullptr (none)
    str host;                       // this machine's name, as the PC list names it
    struct spt_log_lines *logs;     // the lines the logs page shows, or nullptr (none kept)
    bool visualization;             // whether the visualization takes the page and the playback
    struct spt_viz *viz;            // the visualization's bands and cover, or nullptr (none)
    int64_t now_ms;                 // the wall clock, ms since the Unix epoch
    uint64_t mono_ms;               // the monotonic clock (platform_timer_ms)
    uint64_t *changes_ms;           // when what is drawn changes by itself, on it (spt_ui_changes_in); UINT64_MAX: never
};

// render_application, after the app's background: everything onto the frame.
void spt_ui_draw(const struct spt_view *v, struct tui_frame *f);
// What was just drawn says another thing in_ms from now: nothing wakes the window for that but its own wait, so whatever
// is drawn from a clock says when it changes. 0: at the next frame.
void spt_ui_changes_in(const struct spt_view *v, int64_t in_ms);
// The same for the time into what plays, said by the second, until its end.
void spt_ui_progress_changes(const struct spt_view *v, int64_t progress_ms, int64_t duration_ms);
// The drawn frame as lines of text, as the terminal shows it: each row's symbols, trimmed at the
// end (screen_text), pushed onto out.
void spt_ui_screen_text(const struct tui_buffer *b, struct platform_buf_list *out);

// --- The parts the windows are drawn with (ui/utils.rs) -------------------------------------------

// The theme drawn with: the UI's, or the default styles when there is none.
const struct spt_theme *spt_ui_theme(const struct spt_view *v);
// A window's borders and title in the theme's styles (construct_and_render_block); the area inside.
struct tui_rect spt_ui_block(struct tui_frame *f, const struct spt_view *v, str title, tui_borders borders,
                             struct tui_rect rect);
// The same with the border and title in the given styles.
struct tui_rect spt_ui_styled_block(struct tui_frame *f, const struct spt_view *v, str title,
                                    struct tui_style border_style, struct tui_style title_style, tui_borders borders,
                                    struct tui_rect rect);

// A list's item: its text, and whether it plays now.
struct spt_ui_item {
    str text;
    bool playing;
};
// construct_list_widget and render_list_window: the items, numbered from the selected one when
// active and the config asks for it, the selection moved onto an item first.
void spt_ui_list(struct tui_frame *f, const struct spt_view *v, const struct spt_ui_item *items, size_t count,
                 bool active, struct tui_rect rect, struct spt_list_state *state);
// The selected place moved onto one of len items, or the first when none is selected.
void spt_ui_adjust_list(struct spt_list_state *s, size_t len);
void spt_ui_adjust_table(struct spt_table_state *s, size_t len);
// LineInput::widget: the text, with the cursor's character reversed when active.
void spt_ui_line_input(struct tui_frame *f, const struct spt_line_input *in, bool active, struct tui_rect rect);
// format_genres: "a, b, ..." with at most genre_num named, appended to out.
void spt_ui_format_genres(struct buf *out, const struct spt_genres *genres, uint8_t genre_num);

// --- The windows (each file's) ---------------------------------------------------------------------

// What's wrong now, the most urgent first: this PC's problems, the session's, and a request still
// waiting for an answer (problems.rs's shown), pushed onto out.
void spt_ui_problems_shown(const struct spt_view *v, struct platform_buf_list *out);
// A problem as the row says it at now_ms, appended to out.
void spt_ui_problem_describe(struct buf *out, const struct spt_problem *p, int64_t now_ms);
// "5 s", "2 min" or "19 h 0 min", appended to out.
void spt_ui_duration(struct buf *out, uint64_t secs);
// The row, the problems taking turns.
void spt_ui_problems_render(struct tui_frame *f, const struct spt_view *v, const struct platform_buf_list *shown,
                            struct tui_rect rect);

// The playback window at its place in rect; the rest of rect.
struct tui_rect spt_ui_playback(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect);
// What the window says when Spotify has no playback, appended to out.
// What is said in place of what plays while the session hasn't told it, or can't be reached; empty once it is known.
str spt_ui_unknown(const struct spt_view *v);
void spt_ui_idle_text(const struct spt_view *v, struct buf *out);

// The shortcuts that finish the keys typed so far, at the bottom of rect; the rest of rect.
struct tui_rect spt_ui_shortcut_help(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect);
// The popup, if any; the rest of rect, and whether the page keeps the focus.
struct tui_rect spt_ui_popup(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect, bool *page_active);
// What a part of the library with count items says in place of its list when that is none: that it loads, why it couldn't
// be loaded (loads.h's key), or none's words.
void spt_ui_empty(struct tui_frame *f, const struct spt_view *v, size_t count, str key, str none, struct tui_rect rect);
// The current page in rect (render_main_layout), focused when active (ui_page.c).
void spt_ui_page(struct tui_frame *f, const struct spt_view *v, bool active, struct tui_rect rect);
// render_visualization_page: the visualization in place of the page and the playback window.
void spt_ui_visualization(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect);
// HumanTime's rough English for a time at_ms against now_ms ("3 days ago", "now", "in an hour").
void spt_ui_human_time(struct buf *out, int64_t at_ms, int64_t now_ms);
// The command palette and the info panel, over the page when open.
void spt_ui_palette(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect);
void spt_ui_info(struct tui_frame *f, const struct spt_view *v, struct tui_rect rect);
// The info panel's place in rect for its lines (panel_area).
struct tui_rect spt_ui_info_area(struct tui_frame *f, struct tui_rect rect, const struct platform_buf_list *text);
// The panel's lines: each label padded to the widest plus two, its value, a blank line and the hint.
void spt_ui_info_text(const struct platform_buf_list *labels, const struct platform_buf_list *values,
                      struct platform_buf_list *out);
// The panel's lines in rect, wrapped, the hint dim.
void spt_ui_info_paragraph(struct tui_frame *f, const struct platform_buf_list *text, struct tui_rect rect);

#endif

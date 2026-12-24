// What the events' parts share: the event being handled under the state's lock, the items of a
// window as the actions take them, and the handlers each part gives the others.
#ifndef SPT_EVENTS_INTERNAL_H
#define SPT_EVENTS_INTERNAL_H

#include "events.h"
#include "fzt.h"
#include "key.h"
#include "tui.h"

// What's done once the state's lock is let go: play here and the shared screen keep locks of
// their own.
enum spt_event_after : uint8_t {
    spt_after_nothing,
    spt_after_leave,            // the cast is left (Quit)
    spt_after_toggle_listening, // PlayHere
    spt_after_output_list,      // the output list opens with the outputs' names (PlayHereOutputs)
    spt_after_set_group,        // group
    spt_after_follow_spotify,
    spt_after_set_muted,     // pc is muted or unmuted, as muted says (the PC list)
    spt_after_plays_open,    // the play history is read, to delete a play (DeletePlay)
    spt_after_plays_forget,  // the play picked there is deleted
    spt_after_plays_close,   // what it kept is given back
    spt_after_toggle_output, // the output named output is turned on or off (the output list)
};

// A key or click being handled, with the state locked.
struct spt_event {
    struct spt_events *e;
    struct spt_state *s;
    struct spt_ui_state *ui;
    struct allocator *a; // the state's, for what outlives the event
    struct tui_arena scratch;
    uint64_t now_ms; // the monotonic clock
    enum spt_event_after after;
    enum spt_screen_group group;
    struct spt_pc pc; // spt_after_set_muted's, from a
    bool muted;
    struct buf output; // spt_after_toggle_output's, from a
};

// A copy of a declared value (through its JSON), from a.
void spt_event_copy(const struct decl_type *type, const void *from, void *to, struct allocator *a);
// Sends a request, taking what *r owns.
void spt_event_send(struct spt_event *c, struct spt_client_request *r);
// Said on the screen for a while: a key he pressed did nothing, and why.
void spt_event_say(str text);
// Sends a player request, taking what *p owns.
void spt_event_send_player(struct spt_event *c, struct spt_player_request *p);

// --- Items -------------------------------------------------------------------------------------------

// What a window lists, as ActionContext takes its items.
enum spt_ev_item_kind : uint8_t {
    spt_ev_item_track,
    spt_ev_item_album,
    spt_ev_item_artist,
    spt_ev_item_playlist,
    spt_ev_item_show,
    spt_ev_item_episode,
    spt_ev_item_folder_item, // a playlist or a folder
    spt_ev_item_category,    // a browse category, which has no actions
};

// A window's items: pointers to their records, which the state holds.
struct spt_items {
    enum spt_ev_item_kind kind;
    const void **items;
    size_t len;
};

// The items whose Display the search popup's query matches (search_filtered_items), from an array
// of count records of size bytes each. The pointers come from the event's scratch.
void spt_items_filtered(struct spt_event *c, enum spt_ev_item_kind kind, const void *records, size_t size, size_t count,
                        struct spt_items *out);
// The same from pointers to the records.
void spt_items_filtered_refs(struct spt_event *c, enum spt_ev_item_kind kind, const void *const *refs, size_t count,
                             struct spt_items *out);
// All count records, unfiltered.
void spt_items_all(struct spt_event *c, enum spt_ev_item_kind kind, const void *records, size_t size, size_t count,
                   struct spt_items *out);

// --- The handlers -----------------------------------------------------------------------------------

// An action on an item (handle_action_in_context): *handled false when the item has no such action.
STATUS enum status spt_event_action(struct spt_event *c, enum spt_action action, enum spt_ev_item_kind kind,
                                    const void *item, bool *handled, struct error *err);
// Opens the action list on the item, its actions as the library has it, and DeleteFromPlaylist
// after them when delete_from_playlist.
void spt_event_show_actions(struct spt_event *c, enum spt_ev_item_kind kind, const void *item,
                            bool delete_from_playlist);
// The artists' page, or a list to choose one from when there are several (handle_go_to_artist).
void spt_event_go_to_artist(struct spt_event *c, const struct spt_artist *artists, size_t count);
// Opens a context page browsing id (a copy).
void spt_event_browse(struct spt_event *c, const struct spt_context_id *id);
// Opens a context page browsing the context of the kind and id.
void spt_event_browse_id(struct spt_event *c, enum spt_context_kind kind, str id);
// Closes the popup and opens a new one, which the caller fills; the popup's record is returned.
struct spt_popup *spt_event_new_popup(struct spt_event *c);
// The selected item of the page's focused window, 0 when none is.
size_t spt_event_selected(struct spt_event *c);

// handle_navigation_command: moves the page's selection (or scroll) from id among len items.
bool spt_event_navigate(struct spt_event *c, struct spt_command command, size_t id, size_t len);

// The window handlers (window.rs), for the command on the window's items.
STATUS enum status spt_event_action_on_selected(struct spt_event *c, enum spt_action action,
                                                const struct spt_items *items, bool *handled, struct error *err);
STATUS enum status spt_event_focused_context_action(struct spt_event *c, enum spt_action action, bool *handled,
                                                    struct error *err);
STATUS enum status spt_event_focused_context_command(struct spt_event *c, struct spt_command command, bool *handled,
                                                     struct error *err);
bool spt_event_track_list(struct spt_event *c, struct spt_command command, const struct spt_items *tracks);
bool spt_event_artist_list(struct spt_event *c, struct spt_command command, const struct spt_items *artists);
bool spt_event_album_list(struct spt_event *c, struct spt_command command, const struct spt_items *albums);
bool spt_event_playlist_list(struct spt_event *c, struct spt_command command, const struct spt_items *playlists);
bool spt_event_show_list(struct spt_event *c, struct spt_command command, const struct spt_items *shows);
bool spt_event_episode_list(struct spt_event *c, struct spt_command command, const struct spt_items *episodes);

// The keys for the page shown, and for the popup open: whether they did something.
STATUS enum status spt_event_page_keys(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                       struct error *err);
STATUS enum status spt_event_popup_keys(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                        struct error *err);

// The global commands and actions (handle_global_command, handle_global_action): *handled false
// when there's nothing for them to act on.
STATUS enum status spt_event_global_command(struct spt_event *c, struct spt_command command, bool *handled,
                                            struct error *err);
STATUS enum status spt_event_global_action(struct spt_event *c, enum spt_action action,
                                           enum spt_action_target target, bool *handled, struct error *err);

// Opens the command palette (palette::open).
void spt_event_open_palette(struct spt_event *c);
// The palette's keys, with its popup open (palette::handle_key_sequence).
STATUS enum status spt_event_palette_keys(struct spt_event *c, const struct spt_key_sequence *seq,
                                          struct error *err);
// Gives back the palette's session, if one is open.
void spt_event_drop_palette(struct spt_events *e);

// The key as fzt names it, false for one it doesn't take.
bool spt_event_fzt_key(struct spt_key key, struct fzt_key_event *ev);

// The play history's popup (events_plays.c): opened, its pick deleted and its session given back, each with the state's
// lock let go, and its keys, under it.
void spt_event_plays_open(struct spt_events *e);
void spt_event_plays_forget(struct spt_events *e);
void spt_event_plays_drop(struct spt_events *e);
STATUS enum status spt_event_plays_keys(struct spt_event *c, const struct spt_key_sequence *seq, struct error *err);

// What a key does to a text field (LineInput::input): a plain character, backspace, left or right.
enum spt_input_effect spt_event_line_input(struct spt_line_input *in, struct spt_key key, struct allocator *a);

#endif

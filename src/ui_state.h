// What the screen shows (state/ui): the pages in their history, the popup, and each window's place.
// Everything the PCs share is declared in serde's forms, since the shared screen carries it as JSON
// (screen/pc.rs): externally tagged enums are records of options of which one is set, and tuple
// variants are records whose keys are "0", "1", ... written as JSON arrays.
#ifndef SPT_UI_STATE_H
#define SPT_UI_STATE_H

#include "base.h"
#include "command.h"
#include "config.h"
#include "decl.h"
#include "library.h"
#include "model.h"
#include "platform/text.h"
#include "tui.h"

// --- Windows -----------------------------------------------------------------------------------------

// ratatui's ListState and TableState.
#define SPT_LIST_STATE_FIELDS(X)                                                                                       \
    X(usize, offset, "offset")                                                                                         \
    X(opt(usize), selected, "selected")
DECL_RECORD(spt_list_state, SPT_LIST_STATE_FIELDS);

#define SPT_TABLE_STATE_FIELDS(X)                                                                                      \
    X(usize, offset, "offset")                                                                                         \
    X(opt(usize), selected, "selected")                                                                                \
    X(opt(usize), selected_column, "selected_column")
DECL_RECORD(spt_table_state, SPT_TABLE_STATE_FIELDS);

// A text field: its characters, one string each (serde's Vec<char>), and the cursor's place among
// them.
#define SPT_LINE_INPUT_FIELDS(X)                                                                                       \
    X(list(string), line, "line")                                                                                      \
    X(usize, cursor, "cursor")
DECL_RECORD(spt_line_input, SPT_LINE_INPUT_FIELDS);

// What a key did to a text field.
enum spt_input_effect : uint8_t {
    spt_input_none, // not the field's key
    spt_input_text_changed,
    spt_input_cursor_moved,
    spt_input_ack, // the field's key, with nothing to do
};

// The keys a text field takes: a character (its UTF-8), backspace, left and right.
enum spt_input_key : uint8_t { spt_input_char, spt_input_backspace, spt_input_left, spt_input_right };
enum spt_input_effect spt_line_input_key(struct spt_line_input *in, enum spt_input_key key, str ch,
                                         struct allocator *a);
// The text, appended to out.
void spt_line_input_text(const struct spt_line_input *in, struct buf *out);
void spt_line_input_set(struct spt_line_input *in, str text, struct allocator *a);

// --- Pages -------------------------------------------------------------------------------------------

#define SPT_LIBRARY_FOCUSES(X)                                                                                         \
    X(spt_library_focus_playlists, "Playlists")                                                                        \
    X(spt_library_focus_saved_albums, "SavedAlbums")                                                                   \
    X(spt_library_focus_followed_artists, "FollowedArtists")
DECL_CHOICE(spt_library_focus, SPT_LIBRARY_FOCUSES);

#define SPT_ARTIST_FOCUSES(X)                                                                                          \
    X(spt_artist_focus_top_tracks, "TopTracks")                                                                        \
    X(spt_artist_focus_albums, "Albums")                                                                               \
    X(spt_artist_focus_related_artists, "RelatedArtists")                                                              \
    X(spt_artist_focus_liked_songs, "LikedSongs")
DECL_CHOICE(spt_artist_focus, SPT_ARTIST_FOCUSES);

#define SPT_SEARCH_FOCUSES(X)                                                                                          \
    X(spt_search_focus_input, "Input")                                                                                 \
    X(spt_search_focus_tracks, "Tracks")                                                                               \
    X(spt_search_focus_albums, "Albums")                                                                               \
    X(spt_search_focus_artists, "Artists")                                                                             \
    X(spt_search_focus_playlists, "Playlists")                                                                         \
    X(spt_search_focus_shows, "Shows")                                                                                 \
    X(spt_search_focus_episodes, "Episodes")
DECL_CHOICE(spt_search_focus, SPT_SEARCH_FOCUSES);

#define SPT_LIBRARY_PAGE_FIELDS(X)                                                                                     \
    X(record(spt_list_state), playlist_list, "playlist_list")                                                          \
    X(record(spt_list_state), saved_album_list, "saved_album_list")                                                    \
    X(record(spt_list_state), followed_artist_list, "followed_artist_list")                                            \
    X(choice(spt_library_focus), focus, "focus")                                                                       \
    X(usize, playlist_folder_id, "playlist_folder_id")
DECL_RECORD(spt_library_page, SPT_LIBRARY_PAGE_FIELDS);

#define SPT_SEARCH_PAGE_FIELDS(X)                                                                                      \
    X(record(spt_list_state), track_list, "track_list")                                                                \
    X(record(spt_list_state), album_list, "album_list")                                                                \
    X(record(spt_list_state), artist_list, "artist_list")                                                              \
    X(record(spt_list_state), playlist_list, "playlist_list")                                                          \
    X(record(spt_list_state), show_list, "show_list")                                                                  \
    X(record(spt_list_state), episode_list, "episode_list")                                                            \
    X(choice(spt_search_focus), focus, "focus")
DECL_RECORD(spt_search_page, SPT_SEARCH_PAGE_FIELDS);

// A context page shows what plays now ("CurrentPlaying") or the context browsed ({"Browsing": id}).
struct spt_context_page_type {
    bool browsing;
    struct spt_context_id id;
};
extern const struct decl_type spt_context_page_type_decl;
// "Current Playing", or the kind of context browsed ("Radio" for a radio's tracks).
void spt_context_page_title(const struct spt_context_page_type *t, struct buf *out);

#define SPT_ONE_TABLE_FIELDS(X) X(record(spt_table_state), track_table, "track_table")
DECL_RECORD(spt_track_table_page, SPT_ONE_TABLE_FIELDS);
#define SPT_EPISODE_TABLE_FIELDS(X) X(record(spt_table_state), episode_table, "episode_table")
DECL_RECORD(spt_episode_table_page, SPT_EPISODE_TABLE_FIELDS);

#define SPT_ARTIST_PAGE_FIELDS(X)                                                                                      \
    X(record(spt_table_state), top_track_table, "top_track_table")                                                     \
    X(record(spt_table_state), album_table, "album_table")                                                             \
    X(record(spt_list_state), related_artist_list, "related_artist_list")                                              \
    X(record(spt_table_state), liked_track_table, "liked_track_table")                                                 \
    X(choice(spt_artist_focus), focus, "focus")
DECL_RECORD(spt_artist_page, SPT_ARTIST_PAGE_FIELDS);

// ContextPageUIState: one of these is set.
#define SPT_CONTEXT_PAGE_STATE_FIELDS(X)                                                                               \
    X(opt(record(spt_track_table_page)), playlist, "Playlist", .flags = DECL_OMIT_EMPTY)                               \
    X(opt(record(spt_track_table_page)), album, "Album", .flags = DECL_OMIT_EMPTY)                                     \
    X(opt(record(spt_artist_page)), artist, "Artist", .flags = DECL_OMIT_EMPTY)                                        \
    X(opt(record(spt_track_table_page)), tracks, "Tracks", .flags = DECL_OMIT_EMPTY)                                   \
    X(opt(record(spt_episode_table_page)), show, "Show", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_context_page_state, SPT_CONTEXT_PAGE_STATE_FIELDS);

// The window state a context of the kind starts with.
void spt_context_page_state_new(struct spt_context_page_state *out, enum spt_context_kind kind);

#define SPT_CATEGORY_LIST_FIELDS(X) X(record(spt_list_state), state, "state")
DECL_RECORD(spt_category_list_page, SPT_CATEGORY_LIST_FIELDS);
#define SPT_CATEGORY_PLAYLISTS_FIELDS(X)                                                                               \
    X(record(spt_category), category, "category")                                                                      \
    X(record(spt_list_state), state, "state")
DECL_RECORD(spt_category_playlists_page, SPT_CATEGORY_PLAYLISTS_FIELDS);

#define SPT_BROWSE_PAGE_FIELDS(X)                                                                                      \
    X(opt(record(spt_category_list_page)), category_list, "CategoryList", .flags = DECL_OMIT_EMPTY)                    \
    X(opt(record(spt_category_playlists_page)), category_playlist_list, "CategoryPlaylistList",                        \
      .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_browse_page, SPT_BROWSE_PAGE_FIELDS);

// The pages' variants' bodies.
#define SPT_LIBRARY_VARIANT_FIELDS(X) X(record(spt_library_page), state, "state")
DECL_RECORD(spt_library_variant, SPT_LIBRARY_VARIANT_FIELDS);

#define SPT_CONTEXT_VARIANT_FIELDS(X)                                                                                  \
    X(opt(record(spt_context_id)), id, "id")                                                                           \
    X(custom(spt_context_page_type), context_page_type, "context_page_type")                                           \
    X(opt(record(spt_context_page_state)), state, "state")
DECL_RECORD(spt_context_variant, SPT_CONTEXT_VARIANT_FIELDS);

#define SPT_SEARCH_VARIANT_FIELDS(X)                                                                                   \
    X(record(spt_line_input), line_input, "line_input")                                                                \
    X(string, current_query, "current_query")                                                                          \
    X(record(spt_search_page), state, "state")
DECL_RECORD(spt_search_variant, SPT_SEARCH_VARIANT_FIELDS);

#define SPT_LYRICS_VARIANT_FIELDS(X)                                                                                   \
    X(string, track_uri, "track_uri")                                                                                  \
    X(string, track, "track")                                                                                          \
    X(string, artists, "artists")
DECL_RECORD(spt_lyrics_variant, SPT_LYRICS_VARIANT_FIELDS);

#define SPT_BROWSE_VARIANT_FIELDS(X) X(record(spt_browse_page), state, "state")
DECL_RECORD(spt_browse_variant, SPT_BROWSE_VARIANT_FIELDS);

#define SPT_SCROLL_VARIANT_FIELDS(X) X(usize, scroll_offset, "scroll_offset")
DECL_RECORD(spt_scroll_variant, SPT_SCROLL_VARIANT_FIELDS);

// PageState: one of these is set.
#define SPT_PAGE_FIELDS(X)                                                                                             \
    X(opt(record(spt_library_variant)), library, "Library", .flags = DECL_OMIT_EMPTY)                                  \
    X(opt(record(spt_context_variant)), context, "Context", .flags = DECL_OMIT_EMPTY)                                  \
    X(opt(record(spt_search_variant)), search, "Search", .flags = DECL_OMIT_EMPTY)                                     \
    X(opt(record(spt_lyrics_variant)), lyrics, "Lyrics", .flags = DECL_OMIT_EMPTY)                                     \
    X(opt(record(spt_browse_variant)), browse, "Browse", .flags = DECL_OMIT_EMPTY)                                     \
    X(opt(record(spt_scroll_variant)), queue, "Queue", .flags = DECL_OMIT_EMPTY)                                       \
    X(opt(record(spt_scroll_variant)), command_help, "CommandHelp", .flags = DECL_OMIT_EMPTY)                          \
    X(opt(record(spt_scroll_variant)), logs, "Logs", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_page, SPT_PAGE_FIELDS);

enum spt_page_type : uint8_t {
    spt_page_library,
    spt_page_context,
    spt_page_search,
    spt_page_browse,
    spt_page_lyrics,
    spt_page_queue,
    spt_page_command_help,
    spt_page_logs,
};
enum spt_page_type spt_page_type(const struct spt_page *p);

// A new page of each kind, as the Rust's constructors make them.
void spt_page_new_library(struct spt_page *out);
void spt_page_new_search(struct spt_page *out);
// A context page, its id and windows not yet known: browsing id (a copy), or (browsing false) what
// plays now.
void spt_page_new_context(struct spt_page *out, bool browsing, const struct spt_context_id *id,
                          struct allocator *a);
void spt_page_new_scroll(struct spt_page *out, enum spt_page_type type);

// The focused window: a list, a table, a scroll offset, or none.
struct spt_window {
    struct spt_list_state *list;
    struct spt_table_state *table;
    size_t *scroll;
};
struct spt_window spt_page_focus_window(struct spt_page *p);
// Selects the id-th item of the focused window.
void spt_page_select(struct spt_page *p, size_t id);
// The focused window's selected item; false when there is none.
bool spt_page_selected(struct spt_page *p, size_t *id);
// Moves the focus to the next (or previous) window, and selects its first item.
void spt_page_focus_next(struct spt_page *p);
void spt_page_focus_previous(struct spt_page *p);
// Whether two pages are the same (PartialEq).
bool spt_page_eq(const struct spt_page *x, const struct spt_page *y);

// --- Popups ------------------------------------------------------------------------------------------

#define SPT_ARTIST_POPUP_ACTIONS(X)                                                                                    \
    X(spt_artist_popup_browse, "Browse")                                                                               \
    X(spt_artist_popup_show_actions, "ShowActions")
DECL_CHOICE(spt_artist_popup_action, SPT_ARTIST_POPUP_ACTIONS);

#define SPT_PLAYLIST_CREATE_FIELDS_(X)                                                                                 \
    X(spt_playlist_create_name, "Name")                                                                                \
    X(spt_playlist_create_desc, "Desc")
DECL_CHOICE(spt_playlist_create_field, SPT_PLAYLIST_CREATE_FIELDS_);

#define SPT_PLAYLIST_BROWSE_FIELDS(X)                                                                                  \
    X(usize, folder_id, "folder_id")                                                                                   \
    X(string, search_query, "search_query")
DECL_RECORD(spt_playlist_browse, SPT_PLAYLIST_BROWSE_FIELDS);
#define SPT_PLAYLIST_ADD_TRACK_FIELDS(X)                                                                               \
    X(usize, folder_id, "folder_id")                                                                                   \
    X(custom(spt_track_id), track_id, "track_id")                                                                      \
    X(string, search_query, "search_query")
DECL_RECORD(spt_playlist_add_track, SPT_PLAYLIST_ADD_TRACK_FIELDS);
#define SPT_PLAYLIST_ADD_EPISODE_FIELDS(X)                                                                             \
    X(usize, folder_id, "folder_id")                                                                                   \
    X(custom(spt_episode_id), episode_id, "episode_id")                                                                \
    X(string, search_query, "search_query")
DECL_RECORD(spt_playlist_add_episode, SPT_PLAYLIST_ADD_EPISODE_FIELDS);

// PlaylistPopupAction: one of these is set.
#define SPT_PLAYLIST_POPUP_ACTION_FIELDS(X)                                                                            \
    X(opt(record(spt_playlist_browse)), browse, "Browse", .flags = DECL_OMIT_EMPTY)                                    \
    X(opt(record(spt_playlist_add_track)), add_track, "AddTrack", .flags = DECL_OMIT_EMPTY)                            \
    X(opt(record(spt_playlist_add_episode)), add_episode, "AddEpisode", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_playlist_popup_action, SPT_PLAYLIST_POPUP_ACTION_FIELDS);

// The folder and search query of any of them.
size_t spt_playlist_popup_folder(const struct spt_playlist_popup_action *a);
str spt_playlist_popup_query(const struct spt_playlist_popup_action *a);
// The playlists it lists: the folder's (only those the user may change, when adding to one) that the query matches, as
// pointers into data, in an array from a; how many.
size_t spt_playlist_popup_items(const struct spt_user_data *data, const struct spt_playlist_popup_action *action,
                                const struct spt_playlist_folder_item ***out, struct allocator *a);

// The tuple variants' bodies, and their custom types that read and write them as arrays.
#define SPT_PLAYLIST_POPUP_FIELDS(X)                                                                                   \
    X(record(spt_playlist_popup_action), action, "0")                                                                  \
    X(record(spt_list_state), list, "1")
DECL_RECORD(spt_playlist_popup, SPT_PLAYLIST_POPUP_FIELDS);
struct spt_playlist_popup_tuple {
    struct spt_playlist_popup t;
};
extern const struct decl_type spt_playlist_popup_tuple_decl;

#define SPT_ARTIST_POPUP_FIELDS(X)                                                                                     \
    X(choice(spt_artist_popup_action), action, "0")                                                                    \
    X(list(record(spt_artist)), artists, "1")                                                                          \
    X(record(spt_list_state), list, "2")
DECL_RECORD(spt_artist_popup, SPT_ARTIST_POPUP_FIELDS);
struct spt_artist_popup_tuple {
    struct spt_artist_popup t;
};
extern const struct decl_type spt_artist_popup_tuple_decl;

// An item and the actions on it: ActionListItem's variants, each (item, actions).
#define SPT_TRACK_ACTIONS_FIELDS(X)                                                                                    \
    X(record(spt_track), item, "0")                                                                                    \
    X(list(choice(spt_action)), actions, "1")
DECL_RECORD(spt_track_actions, SPT_TRACK_ACTIONS_FIELDS);
#define SPT_ARTIST_ACTIONS_FIELDS(X)                                                                                   \
    X(record(spt_artist), item, "0")                                                                                   \
    X(list(choice(spt_action)), actions, "1")
DECL_RECORD(spt_artist_actions, SPT_ARTIST_ACTIONS_FIELDS);
#define SPT_ALBUM_ACTIONS_FIELDS(X)                                                                                    \
    X(record(spt_album), item, "0")                                                                                    \
    X(list(choice(spt_action)), actions, "1")
DECL_RECORD(spt_album_actions, SPT_ALBUM_ACTIONS_FIELDS);
#define SPT_PLAYLIST_ACTIONS_FIELDS(X)                                                                                 \
    X(record(spt_playlist), item, "0")                                                                                 \
    X(list(choice(spt_action)), actions, "1")
DECL_RECORD(spt_playlist_actions, SPT_PLAYLIST_ACTIONS_FIELDS);
#define SPT_SHOW_ACTIONS_FIELDS(X)                                                                                     \
    X(record(spt_show), item, "0")                                                                                     \
    X(list(choice(spt_action)), actions, "1")
DECL_RECORD(spt_show_actions, SPT_SHOW_ACTIONS_FIELDS);
#define SPT_EPISODE_ACTIONS_FIELDS(X)                                                                                  \
    X(record(spt_episode), item, "0")                                                                                  \
    X(list(choice(spt_action)), actions, "1")
DECL_RECORD(spt_episode_actions, SPT_EPISODE_ACTIONS_FIELDS);
// Each tuple's custom type holds its record as t.
struct spt_track_actions_tuple {
    struct spt_track_actions t;
};
extern const struct decl_type spt_track_actions_tuple_decl;
struct spt_artist_actions_tuple {
    struct spt_artist_actions t;
};
extern const struct decl_type spt_artist_actions_tuple_decl;
struct spt_album_actions_tuple {
    struct spt_album_actions t;
};
extern const struct decl_type spt_album_actions_tuple_decl;
struct spt_playlist_actions_tuple {
    struct spt_playlist_actions t;
};
extern const struct decl_type spt_playlist_actions_tuple_decl;
struct spt_show_actions_tuple {
    struct spt_show_actions t;
};
extern const struct decl_type spt_show_actions_tuple_decl;
struct spt_episode_actions_tuple {
    struct spt_episode_actions t;
};
extern const struct decl_type spt_episode_actions_tuple_decl;

// ActionListItem: one of these is set.
#define SPT_ACTION_ITEM_FIELDS(X)                                                                                      \
    X(opt(custom(spt_track_actions_tuple)), track, "Track", .flags = DECL_OMIT_EMPTY)                                  \
    X(opt(custom(spt_artist_actions_tuple)), artist, "Artist", .flags = DECL_OMIT_EMPTY)                               \
    X(opt(custom(spt_album_actions_tuple)), album, "Album", .flags = DECL_OMIT_EMPTY)                                  \
    X(opt(custom(spt_playlist_actions_tuple)), playlist, "Playlist", .flags = DECL_OMIT_EMPTY)                         \
    X(opt(custom(spt_show_actions_tuple)), show, "Show", .flags = DECL_OMIT_EMPTY)                                     \
    X(opt(custom(spt_episode_actions_tuple)), episode, "Episode", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_action_item, SPT_ACTION_ITEM_FIELDS);

// The item's name, and its actions: a pointer to them, and how many.
str spt_action_item_name(const struct spt_action_item *item);
const enum spt_action *spt_action_item_actions(const struct spt_action_item *item, size_t *count);

#define SPT_ACTION_POPUP_FIELDS(X)                                                                                     \
    X(record(spt_action_item), item, "0")                                                                              \
    X(record(spt_list_state), list, "1")
DECL_RECORD(spt_action_popup, SPT_ACTION_POPUP_FIELDS);
struct spt_action_popup_tuple {
    struct spt_action_popup t;
};
extern const struct decl_type spt_action_popup_tuple_decl;

#define SPT_DELETE_TRACK_FIELDS(X)                                                                                     \
    X(custom(spt_playlist_id), playlist_id, "playlist_id")                                                             \
    X(custom(spt_track_id), track_id, "track_id")
DECL_RECORD(spt_delete_track, SPT_DELETE_TRACK_FIELDS);

// ConfirmableAction: one of these is set.
#define SPT_CONFIRMABLE_FIELDS(X)                                                                                      \
    X(opt(record(spt_delete_track)), delete_track_from_playlist, "DeleteTrackFromPlaylist",                            \
      .flags = DECL_OMIT_EMPTY)                                                                                        \
    X(opt(record(spt_item_id)), delete_from_library, "DeleteFromLibrary", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_confirmable, SPT_CONFIRMABLE_FIELDS);

#define SPT_SEARCH_POPUP_FIELDS(X) X(string, query, "query")
DECL_RECORD(spt_search_popup, SPT_SEARCH_POPUP_FIELDS);

#define SPT_PLAYLIST_CREATE_POPUP_FIELDS(X)                                                                            \
    X(record(spt_line_input), name, "name")                                                                            \
    X(record(spt_line_input), desc, "desc")                                                                            \
    X(choice(spt_playlist_create_field), current_field, "current_field")
DECL_RECORD(spt_playlist_create_popup, SPT_PLAYLIST_CREATE_POPUP_FIELDS);

#define SPT_CONFIRM_POPUP_FIELDS(X)                                                                                    \
    X(string, message, "message")                                                                                      \
    X(record(spt_confirmable), action, "action")
DECL_RECORD(spt_confirm_popup, SPT_CONFIRM_POPUP_FIELDS);

// The command palette as the PC that opened it draws it (fzt's frame, kept as its JSON), or why
// it couldn't open. The fzt session itself stays on that PC, outside the screen.
#define SPT_PALETTE_POPUP_FIELDS(X)                                                                                    \
    X(opt(raw), shown, "Shown", .flags = DECL_OMIT_EMPTY)                                                              \
    X(opt(string), failed, "Failed", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_palette_popup, SPT_PALETTE_POPUP_FIELDS);

// PopupState's shared variants: one of these is set. The theme list, the output list and the info
// panel are this PC's own and never shared (spt_popup_local).
#define SPT_POPUP_FIELDS(X)                                                                                            \
    X(opt(record(spt_search_popup)), search, "Search", .flags = DECL_OMIT_EMPTY)                                       \
    X(opt(custom(spt_playlist_popup_tuple)), user_playlist_list, "UserPlaylistList", .flags = DECL_OMIT_EMPTY)         \
    X(opt(record(spt_list_state)), user_followed_artist_list, "UserFollowedArtistList", .flags = DECL_OMIT_EMPTY)      \
    X(opt(record(spt_list_state)), user_saved_album_list, "UserSavedAlbumList", .flags = DECL_OMIT_EMPTY)              \
    X(opt(record(spt_list_state)), pc_list, "PcList", .flags = DECL_OMIT_EMPTY)                                        \
    X(opt(custom(spt_artist_popup_tuple)), artist_list, "ArtistList", .flags = DECL_OMIT_EMPTY)                        \
    X(opt(custom(spt_action_popup_tuple)), action_list, "ActionList", .flags = DECL_OMIT_EMPTY)                        \
    X(opt(record(spt_playlist_create_popup)), playlist_create, "PlaylistCreate", .flags = DECL_OMIT_EMPTY)             \
    X(opt(record(spt_confirm_popup)), confirm_action, "ConfirmAction", .flags = DECL_OMIT_EMPTY)                       \
    X(opt(record(spt_palette_popup)), command_palette, "CommandPalette", .flags = DECL_OMIT_EMPTY)
DECL_RECORD(spt_popup, SPT_POPUP_FIELDS);

// The popups only this PC shows.
enum spt_popup_local : uint8_t {
    spt_popup_shared, // none of these: the popup is spt_popup's
    spt_popup_theme_list,
    spt_popup_output_list,
    spt_popup_info,
    spt_popup_plays, // the play history, to delete one of (events_plays.c)
};

// Whether any shared popup is set.
bool spt_popup_is_set(const struct spt_popup *p);
// A list popup's list state, or nullptr for the search, playlist-create, confirm and palette ones.
struct spt_list_state *spt_popup_list(struct spt_popup *p);

// --- The UI state ------------------------------------------------------------------------------------

enum spt_orientation : uint8_t { spt_orientation_vertical, spt_orientation_horizontal };
// Horizontal when the terminal is more than 2.3 times as wide as tall (cells aren't square).
enum spt_orientation spt_orientation_from_size(uint16_t columns, uint16_t rows);

// What every PC shows (screen/pc.rs's Screen): written by the PC in control, read by the others.
#define SPT_SCREEN_FIELDS(X)                                                                                           \
    X(list(record(spt_page)), history, "history")                                                                      \
    X(opt(record(spt_popup)), popup, "popup")                                                                          \
    X(bool, visualization, "visualization")                                                                            \
    X(choice(spt_ascii_cover_mode), ascii_cover, "ascii_cover")
DECL_RECORD(spt_screen, SPT_SCREEN_FIELDS);

struct spt_ui_state {
    struct allocator *a;
    bool is_running;
    // Whether the app takes mouse events; off leaves the mouse to the terminal to select text.
    bool mouse_capture;
    enum spt_orientation orientation;
    struct spt_screen screen; // history (never empty) and the shared popup
    enum spt_popup_local local_popup;
    struct spt_list_state local_list; // the theme or output list's place
    // A count before a key (5j), or none.
    bool has_count;
    size_t count_prefix;
    // The theme drawn with, one of the configs' (the theme list moves it as it previews each).
    const struct spt_theme *theme;
    // The keys pressed so far toward a keymap's sequence.
    struct spt_key_sequence input;
    // Where the progress bar was last drawn, for a click to seek.
    struct tui_rect progress_bar;
    // The theme list's themes by name, the current one first, or the output list's outputs.
    struct platform_buf_list local_items;
    // The play history's popup: fzt's frame as JSON, or what it says in its place while this isn't empty.
    struct buf local_frame;
    struct buf local_said;
    // The info panel's lines: each label, and its value at the same index.
    struct platform_buf_list info_labels;
    struct platform_buf_list info_values;
};

void spt_ui_state_init(struct spt_ui_state *ui, struct allocator *a);
void spt_ui_state_drop(struct spt_ui_state *ui);
struct spt_page *spt_ui_current_page(struct spt_ui_state *ui);
// Closes the popup and opens the page, unless it is the one shown.
void spt_ui_new_page(struct spt_ui_state *ui, struct spt_page *page);
// Opens the search popup and selects the page's first item.
void spt_ui_new_search_popup(struct spt_ui_state *ui);
void spt_ui_close_popup(struct spt_ui_state *ui);
// Whether a popup takes the keys: any but the search popup.
bool spt_ui_has_focused_popup(const struct spt_ui_state *ui);
// Whether the app takes the mouse now: the info panel leaves it to the terminal.
bool spt_ui_takes_mouse(const struct spt_ui_state *ui);
// The search popup's query, or an empty one when it isn't open.
str spt_ui_search_query(const struct spt_ui_state *ui);

#endif

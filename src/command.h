// The app's commands, actions and their targets (command.rs). Which actions an item offers needs the
// library, and is with the state.
#ifndef SPT_COMMAND_H
#define SPT_COMMAND_H

#include "base.h"
#include "decl.h"

// Each command: its name (as the keymaps and Debug name it) and what it does (desc). VolumeChange,
// SeekForward and SeekBackward carry a value and describe themselves.
#define SPT_COMMANDS(X)                                                                                                \
    X(none, "None", "do nothing")                                                                                      \
    X(next_track, "NextTrack", "next track")                                                                           \
    X(previous_track, "PreviousTrack", "previous track")                                                               \
    X(resume_pause, "ResumePause", "resume/pause based on the current playback")                                       \
    X(play_random, "PlayRandom", "play a random track in the current context")                                         \
    X(repeat, "Repeat", "cycle the repeat mode")                                                                       \
    X(shuffle, "Shuffle", "toggle the shuffle mode")                                                                   \
    X(volume_change, "VolumeChange", "")                                                                               \
    X(mute, "Mute", "toggle playback volume between 0% and previous level")                                            \
    X(seek_start, "SeekStart", "seek to track start")                                                                  \
    X(seek_forward, "SeekForward", "")                                                                                 \
    X(seek_backward, "SeekBackward", "")                                                                               \
    X(quit, "Quit", "quit the application")                                                                            \
    X(open_command_help, "OpenCommandHelp", "go to the command help page")                                             \
    X(close_popup, "ClosePopup", "close a popup")                                                                      \
    X(select_next_or_scroll_down, "SelectNextOrScrollDown",                                                            \
      "select the next item in a list/table or scroll down (supports vim-style count: 5j)")                            \
    X(select_previous_or_scroll_up, "SelectPreviousOrScrollUp",                                                        \
      "select the previous item in a list/table or scroll up (supports vim-style count: 10k)")                         \
    X(page_select_next_or_scroll_down, "PageSelectNextOrScrollDown",                                                   \
      "select the next page item in a list/table or scroll a page down (supports vim-style count: 3C-f)")              \
    X(page_select_previous_or_scroll_up, "PageSelectPreviousOrScrollUp",                                               \
      "select the previous page item in a list/table or scroll a page up (supports vim-style count: 2C-b)")            \
    X(select_first_or_scroll_to_top, "SelectFirstOrScrollToTop",                                                       \
      "select the first item in a list/table or scroll to the top")                                                    \
    X(select_last_or_scroll_to_bottom, "SelectLastOrScrollToBottom",                                                   \
      "select the last item in a list/table or scroll to the bottom")                                                  \
    X(jump_to_current_track_in_context, "JumpToCurrentTrackInContext", "jump to the current track in the context")     \
    X(choose_selected, "ChooseSelected", "choose the selected item and act on it")                                     \
    X(refresh_playback, "RefreshPlayback", "manually refresh the current playback")                                    \
    X(refresh_library, "RefreshLibrary",                                                                               \
      "load the library from Spotify again: playlists, liked songs, albums, artists")                                  \
    X(focus_next_window, "FocusNextWindow", "focus the next focusable window (if any)")                                \
    X(focus_previous_window, "FocusPreviousWindow", "focus the previous focusable window (if any)")                    \
    X(switch_theme, "SwitchTheme", "open a popup for switching theme")                                                 \
    X(search, "Search", "open a popup for searching in the current page")                                              \
    X(queue, "Queue", "go to the queue page")                                                                          \
    X(show_actions_on_selected_item, "ShowActionsOnSelectedItem", "open a popup showing actions on a selected item")   \
    X(show_actions_on_current_track, "ShowActionsOnCurrentTrack", "open a popup showing actions on the current track") \
    X(show_actions_on_current_context, "ShowActionsOnCurrentContext",                                                  \
      "open a popup showing actions on the current context")                                                           \
    X(add_selected_item_to_queue, "AddSelectedItemToQueue", "add the selected item to queue")                          \
    X(jump_to_highlight_track_in_context, "JumpToHighlightTrackInContext",                                             \
      "jump to the currently highlighted search result in the context")                                                \
    X(browse_user_playlists, "BrowseUserPlaylists", "open a popup for browsing user's playlists")                      \
    X(browse_user_followed_artists, "BrowseUserFollowedArtists", "open a popup for browsing user's followed artists")  \
    X(browse_user_saved_albums, "BrowseUserSavedAlbums", "open a popup for browsing user's saved albums")              \
    X(currently_playing_context_page, "CurrentlyPlayingContextPage", "go to the currently playing context page")       \
    X(top_track_page, "TopTrackPage", "go to the user top track page")                                                 \
    X(recently_played_track_page, "RecentlyPlayedTrackPage", "go to the user recently played track page")              \
    X(liked_track_page, "LikedTrackPage", "go to the user liked track page")                                           \
    X(lyrics_page, "LyricsPage", "go to the lyrics page of the current track")                                         \
    X(library_page, "LibraryPage", "go to the user library page")                                                      \
    X(search_page, "SearchPage", "go to the search page")                                                              \
    X(browse_page, "BrowsePage", "go to the browse page")                                                              \
    X(previous_page, "PreviousPage", "go to the previous page")                                                        \
    X(open_spotify_link_from_clipboard, "OpenSpotifyLinkFromClipboard", "open a Spotify link from clipboard")          \
    X(sort_track_by_title, "SortTrackByTitle", "sort the track table (if any) by track's title")                       \
    X(sort_track_by_artists, "SortTrackByArtists", "sort the track table (if any) by track's artists")                 \
    X(sort_track_by_album, "SortTrackByAlbum", "sort the track table (if any) by track's album")                       \
    X(sort_track_by_duration, "SortTrackByDuration", "sort the track table (if any) by track's duration")              \
    X(sort_track_by_added_date, "SortTrackByAddedDate", "sort the track table (if any) by track's added date")         \
    X(reverse_track_order, "ReverseTrackOrder", "reverse the order of the track table (if any)")                       \
    X(sort_library_alphabetically, "SortLibraryAlphabetically", "sort the library alphabetically")                     \
    X(sort_library_by_recent, "SortLibraryByRecent", "sort the library (playlists and albums) by recently added items") \
    X(move_playlist_item_up, "MovePlaylistItemUp", "move playlist item up one position")                               \
    X(move_playlist_item_down, "MovePlaylistItemDown", "move playlist item down one position")                         \
    X(create_playlist, "CreatePlaylist", "create a new playlist")                                                      \
    X(open_logs, "OpenLogs", "go to the application logs page")                                                        \
    X(toggle_mouse_capture, "ToggleMouseCapture", "toggle mouse capture (off: the terminal can select text again)")    \
    X(cycle_continue_mode, "CycleContinueMode",                                                                        \
      "cycle what plays when the playback runs out: playlist radio, song radio, stop")                                 \
    X(toggle_visualization, "ToggleVisualization", "show or hide the audio visualization")                             \
    X(cycle_ascii_cover, "CycleAsciiCover", "cycle the ASCII cover beside the audio visualization (pulse, still, off)") \
    X(play_here, "PlayHere",                                                                                           \
      "turn play here on or off: play the session's audio on this PC, or only show it (the session pauses when no PC " \
      "plays it here)")                                                                                                \
    X(play_here_on_pc, "PlayHereOnPc", "open a popup to turn play here on or off for each PC, or for all at once")     \
    X(play_here_outputs, "PlayHereOutputs",                                                                            \
      "open a popup to choose which of this PC's audio outputs play the radio besides its default")               \
    X(play_here_everywhere, "PlayHereEverywhere", "turn play here on for every PC")                                    \
    X(play_here_nowhere, "PlayHereNowhere", "turn play here off for every PC (the session pauses)")                    \
    X(play_here_only_here, "PlayHereOnlyHere", "turn play here on for this PC and off for every other")                \
    X(play_here_all_but_here, "PlayHereAllButHere", "turn play here off for this PC and on for every other")           \
    X(follow_spotify, "FollowSpotify",                                                                                 \
      "follow what Spotify plays, wherever it's driven from, until play takes control back")                           \
    X(approve_spotify, "ApproveSpotify",                                                                               \
      "open Spotify's page in the browser, to approve ix there anew (Spotify asks for it every six months)")           \
    X(delete_play, "DeletePlay", "pick a play of the play history and delete it for good")                             \
    X(open_command_palette, "OpenCommandPalette", "open the command palette: search and run what's in the menu")

#define SPT_COMMAND_ENUMERATOR_(id, name, desc) spt_command_##id,
enum spt_command_kind : uint8_t { SPT_COMMANDS(SPT_COMMAND_ENUMERATOR_) spt_command_count };
#undef SPT_COMMAND_ENUMERATOR_

// A command and its value: offset for VolumeChange, an optional duration in seconds for
// SeekForward and SeekBackward (5 when none is given).
struct spt_command {
    enum spt_command_kind kind;
    bool has_duration;
    uint16_t duration;
    int32_t offset;
};

#define SPT_COMMAND(id) ((struct spt_command){.kind = spt_command_##id})

bool spt_command_eq(struct spt_command a, struct spt_command b);
// As the Rust's derived Ord: by the enum's order, then the value (no duration first).
int spt_command_compare(struct spt_command a, struct spt_command b);
// The command's name alone ("VolumeChange").
str spt_command_name(enum spt_command_kind kind);
// The command as the Rust's Debug writes it ("NextTrack", "VolumeChange { offset: -5 }",
// "SeekForward { duration: Some(10) }"), appended to out.
void spt_command_debug(struct buf *out, struct spt_command c);
// What the command does, appended to out.
void spt_command_desc(struct buf *out, struct spt_command c);
// A command by its name, for one without a value (a value's command gets its zero value); false
// for a name that isn't a command's.
bool spt_command_from_name(str name, struct spt_command *out);

// A command as the keymaps' JSON has it: "NextTrack", or { VolumeChange = { offset = 5 } }.
extern const struct decl_type spt_command_decl;

#define SPT_ACTIONS(X)                                                                                                 \
    X(spt_action_go_to_artist, "GoToArtist")                                                                           \
    X(spt_action_go_to_album, "GoToAlbum")                                                                             \
    X(spt_action_go_to_radio, "GoToRadio")                                                                             \
    X(spt_action_go_to_random_song_radio, "GoToRandomSongRadio")                                                       \
    X(spt_action_go_to_show, "GoToShow")                                                                               \
    X(spt_action_add_to_library, "AddToLibrary")                                                                       \
    X(spt_action_add_to_playlist, "AddToPlaylist")                                                                     \
    X(spt_action_add_to_queue, "AddToQueue")                                                                           \
    X(spt_action_add_to_liked, "AddToLiked")                                                                           \
    X(spt_action_delete_from_liked, "DeleteFromLiked")                                                                 \
    X(spt_action_delete_from_library, "DeleteFromLibrary")                                                             \
    X(spt_action_delete_from_playlist, "DeleteFromPlaylist")                                                           \
    X(spt_action_show_actions_on_album, "ShowActionsOnAlbum")                                                          \
    X(spt_action_show_actions_on_artist, "ShowActionsOnArtist")                                                        \
    X(spt_action_show_actions_on_show, "ShowActionsOnShow")                                                            \
    X(spt_action_toggle_liked, "ToggleLiked")                                                                          \
    X(spt_action_copy_link, "CopyLink")                                                                                \
    X(spt_action_follow, "Follow")                                                                                     \
    X(spt_action_unfollow, "Unfollow")
DECL_CHOICE(spt_action, SPT_ACTIONS);

// The action's name, as Debug and the config write it ("GoToRadio").
str spt_action_name(enum spt_action action);

#define SPT_ACTION_TARGETS(X)                                                                                          \
    X(spt_action_target_playing_track, "PlayingTrack")                                                                 \
    X(spt_action_target_selected_item, "SelectedItem")
DECL_CHOICE(spt_action_target, SPT_ACTION_TARGETS);

#endif

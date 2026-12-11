// spotify-player's command line (cli/*): the subcommands (`spt playback next`, `spt get key
// playback`, `spt playlist list`, ...) and the UDP socket on 127.0.0.1:client_port they reach the
// open spt by. A subcommand sends one request and prints the answer; with no spt open it starts a
// client of its own, on the session's relay, to answer it (a PC signs in to nothing, kb
// spt-one-spotify-sign-in). The process around it (main.c, then the core's app table) is the seam.
#ifndef SPT_CLI_H
#define SPT_CLI_H

#include "app.h"
#include "base.h"
#include "client.h"
#include "config.h"
#include "decl.h"
#include "platform/ipc.h"
#include "platform/thread.h"

// The largest request a datagram carries (MAX_REQUEST_SIZE), and the size of each piece of an answer.
#define SPT_CLI_MAX_REQUEST 4096

// --- The request -----------------------------------------------------------------------------------
//
// cli/mod.rs's Request, as serde_json writes it: externally tagged, its words the Rust's.

enum spt_cli_key : uint8_t {
    spt_cli_key_playback,
    spt_cli_key_devices,
    spt_cli_key_user_playlists,
    spt_cli_key_user_liked_tracks,
    spt_cli_key_user_saved_albums,
    spt_cli_key_user_followed_artists,
    spt_cli_key_user_top_tracks,
    spt_cli_key_queue,
    spt_cli_key_app,
};

// ItemType; ContextType is its first three.
enum spt_cli_item_type : uint8_t {
    spt_cli_item_playlist,
    spt_cli_item_album,
    spt_cli_item_artist,
    spt_cli_item_track,
};

enum spt_cli_request_kind : uint8_t {
    spt_cli_get_key,
    spt_cli_get_item,
    spt_cli_playback,
    spt_cli_like,
    spt_cli_playlist,
    spt_cli_search,
    spt_cli_lyrics,
    spt_cli_quit,
};

// Command.
enum spt_cli_playback_kind : uint8_t {
    spt_cli_start_context,
    spt_cli_start_track,
    spt_cli_start_liked_tracks,
    spt_cli_start_radio,
    spt_cli_play_pause,
    spt_cli_play,
    spt_cli_pause,
    spt_cli_next,
    spt_cli_previous,
    spt_cli_shuffle,
    spt_cli_repeat,
    spt_cli_volume,
    spt_cli_seek,
};

// PlaylistCommand.
enum spt_cli_playlist_kind : uint8_t {
    spt_cli_playlist_new,
    spt_cli_playlist_delete,
    spt_cli_playlist_list,
    spt_cli_playlist_import,
    spt_cli_playlist_fork,
    spt_cli_playlist_sync,
    spt_cli_playlist_edit,
};

// An item by its id or by a name to search for (IdOrName).
struct spt_cli_target {
    bool is_name;
    struct buf text;
};

// One request. Which fields count follows the kinds:
// - key: GetKey's. item_type: GetItem's, StartContext's (a context type) and StartRadio's.
// - has_target, target: GetItem's, StartContext's, StartTrack's and StartRadio's id or name, and
//   Lyrics' when it names a track.
// - flag: StartContext's shuffle, StartLikedTracks' random, StartRadio's random song, Like's unlike,
//   Volume's is_offset, New's public, Import's and Sync's delete.
// - number: StartLikedTracks' limit, Volume's percent, Seek's offset in ms.
// - text: Search's query, New's name; desc: New's description.
// - id: the playlist (Delete, Fork, Edit's playlist_id, Import's from, Sync's when has_id); to:
//   Import's to. Ids are bare ids, as rspotify writes them.
// - is_delete: Edit's action (Delete, else Add); has_track, track and has_album, album: Edit's.
struct spt_cli_request {
    enum spt_cli_request_kind kind;
    enum spt_cli_key key;
    enum spt_cli_item_type item_type;
    enum spt_cli_playback_kind playback;
    enum spt_cli_playlist_kind playlist;
    bool has_target;
    bool flag;
    bool collab;
    bool has_id;
    bool is_delete;
    bool has_track;
    bool has_album;
    int64_t number;
    struct spt_cli_target target;
    struct buf text;
    struct buf desc;
    struct buf id;
    struct buf to;
    struct buf track;
    struct buf album;
};

void spt_cli_request_init(struct spt_cli_request *r, struct allocator *a);
void spt_cli_request_drop(struct spt_cli_request *r);

// The request as serde_json writes it, appended to out.
void spt_cli_request_write(const struct spt_cli_request *r, struct buf *out);
// A request read from its JSON (into an initialized r); err says why one isn't.
STATUS enum status spt_cli_request_read(str json, struct spt_cli_request *r, struct error *err);

// Response: {"Ok":[bytes]} or {"Err":[bytes]}, a byte array as serde_json writes a Vec<u8>.
void spt_cli_response_write(bool ok, str data, struct buf *out);
STATUS enum status spt_cli_response_read(str json, bool *ok, struct buf *data, struct error *err);

// --- The command line ------------------------------------------------------------------------------

// What the command line asks for: the app (none), one of the subcommands, or for the process to
// print text and exit (help, version or a mistyped line).
enum spt_cli_command : uint8_t {
    spt_cli_none,
    spt_cli_cmd_get_key,
    spt_cli_cmd_get_item,
    spt_cli_cmd_start_context,
    spt_cli_cmd_start_track,
    spt_cli_cmd_start_liked,
    spt_cli_cmd_start_radio,
    spt_cli_cmd_play_pause,
    spt_cli_cmd_play,
    spt_cli_cmd_pause,
    spt_cli_cmd_next,
    spt_cli_cmd_previous,
    spt_cli_cmd_shuffle,
    spt_cli_cmd_repeat,
    spt_cli_cmd_volume,
    spt_cli_cmd_seek,
    spt_cli_cmd_like,
    spt_cli_cmd_authenticate,
    spt_cli_cmd_playlist_new,
    spt_cli_cmd_playlist_delete,
    spt_cli_cmd_playlist_import,
    spt_cli_cmd_playlist_list,
    spt_cli_cmd_playlist_fork,
    spt_cli_cmd_playlist_sync,
    spt_cli_cmd_playlist_edit,
    spt_cli_cmd_search,
    spt_cli_cmd_features,
    spt_cli_cmd_lyrics,
    spt_cli_cmd_quit,
};

// The values the command table writes, pointing into the command line; a str not given has a null
// ptr.
struct spt_cli_values {
    struct decl_strs overrides; // each -o KEY=VALUE, in order
    str theme;
    str config_folder;
    str cache_folder;
    str key;
    str item_type; // get item's and radio's item_type, context's context_type
    str id;        // --id
    str name;      // --name
    str edit_action;
    str playlist_id;
    str track_id;
    str album_id;
    str first;  // new's name, delete's, fork's and sync's id, import's from
    str second; // new's description, import's to
    str query;
    int64_t number; // volume's percent, seek's offset
    uint64_t limit;
    bool shuffle;
    bool random;
    bool random_song;
    bool offset;
    bool unlike;
    bool public_;
    bool collab;
    bool delete_;
};

struct spt_cli_line {
    enum spt_cli_command command;
    struct spt_cli_values values;
    // The folders: -c and -C, else ~/.config/spotify-player and ~/.cache/spotify-player.
    struct buf config_folder;
    struct buf cache_folder;
    // Set when the process prints text to stderr (else stdout) and exits with code.
    bool exit;
    bool to_stderr;
    int code;
    struct buf text;
};

// Reads the command line after the program's name (init_cli's clap table) into line, whose strings
// point into args. status_failed only when the home folder can't be found for the defaults
// ("cannot find the $HOME folder").
STATUS enum status spt_cli_parse(size_t count, const str *args, struct spt_cli_line *line, struct allocator *a,
                                 struct error *err);
void spt_cli_line_drop(struct spt_cli_line *line);

// The default folders, under the home folder.
STATUS enum status spt_cli_default_config_folder(struct buf *out, struct error *err);
STATUS enum status spt_cli_default_cache_folder(struct buf *out, struct error *err);

// What a subcommand prints and its exit code.
struct spt_cli_output {
    struct buf out;
    struct buf err;
    int code;
};
void spt_cli_output_init(struct spt_cli_output *o, struct allocator *a);
void spt_cli_output_drop(struct spt_cli_output *o);

// Runs the subcommand line chose (handle_cli_subcommand) with configs, its output in out. A failure
// that isn't the answer's (no socket, a reply that isn't one) is status_failed, which the process
// prints as "Error: <err>" and exits 1 with, as the Rust's run did.
STATUS enum status spt_cli_handle_subcommand(const struct spt_cli_line *line, const struct spt_configs *configs,
                                             struct spt_cli_output *out, struct allocator *a, struct error *err);

// --- The socket ------------------------------------------------------------------------------------

// The socket that answers requests (start_socket): the open app's, or a subcommand's own when no
// spt is open, with its own client on the relay.
struct spt_cli_server {
    struct allocator *a;
    const struct spt_configs *configs;
    struct spt_client *client;
    struct spt_app *app; // or nullptr: no open app
    struct platform_udp udp;
    uint16_t port; // the port it bound; 0 for one a move handed across
    struct platform_thread *thread;
    bool bound;
    // A quit with no app (the Rust's process::exit(0)): the subcommand ends with nothing printed.
    _Atomic bool quit;
};

// The app's hook (struct spt_app_hooks.start_socket, its ctx a struct spt_cli_server): holds the
// socket a move handed across, or binds 127.0.0.1:client_port, and answers on a thread of its own;
// a port that can't be bound is logged and the app goes on without it. The app's save keeps the
// socket for the next move (ORD-698).
void spt_cli_start_socket(void *ctx, struct spt_app *app);
// Binds and starts a socket for client (and app, or nullptr) on port.
STATUS enum status spt_cli_server_start(struct spt_cli_server *s, const struct spt_configs *configs,
                                        struct spt_client *client, struct spt_app *app, uint16_t port,
                                        struct allocator *a, struct error *err);
// Starts one on a socket a move handed across (platform_handle_take's): h is the server's once it
// holds it, and the caller's when it fails.
STATUS enum status spt_cli_server_hold(struct spt_cli_server *s, const struct spt_configs *configs,
                                       struct spt_client *client, struct spt_app *app, struct platform_handle h,
                                       struct allocator *a, struct error *err);
// Stops the thread and closes the socket, or leaves it when it went to the new build in a move;
// safe on one that never started.
void spt_cli_server_stop(struct spt_cli_server *s);

// Handles one request (handle_socket_request), appending the answer's bytes to data; err is the
// request's failure, which the socket answers as "Bad request: <err>".
STATUS enum status spt_cli_handle_request(struct spt_cli_server *s, const struct spt_cli_request *r, struct buf *data,
                                          struct error *err);

#endif

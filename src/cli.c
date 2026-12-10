// The command line (cli/mod.rs's init_cli, cli/commands.rs, cli/handlers.rs): clap's table as
// ix/decl's, and a subcommand's side of the socket: it finds the open spt (or starts its own
// client when there is none), sends its request and prints the answer.
#include "cli.h"

#include "buildinfo.h"
#include "model.h"
#include "platform/file.h"
#include "platform/system.h"

#include <stddef.h>
#include <stdio.h>

// --- The table ---------------------------------------------------------------------------------------

#define CLI_V(field) offsetof(struct spt_cli_values, field)

static const char *const cli_keys[] = {
    "playback",        "devices",          "user-playlists", "user-liked-tracks", "user-saved-albums",
    "user-followed-artists", "user-top-tracks", "queue",      "app",              nullptr,
};
static const char *const cli_item_types[] = {"playlist", "album", "artist", "track", nullptr};
static const char *const cli_context_types[] = {"playlist", "album", "artist", nullptr};
static const char *const cli_edit_actions[] = {"add", "delete", nullptr};
static const char *const cli_id_conflicts[] = {"name", nullptr};
static const char *const cli_name_conflicts[] = {"id", nullptr};
static const char *const cli_track_conflicts[] = {"album-id", nullptr};
static const char *const cli_album_conflicts[] = {"track-id", nullptr};

// The id_or_name group: --id or --name, not both.
#define CLI_ID_OR_NAME                                                                                                 \
    {.kind = decl_arg_str, .long_name = "id", .short_name = 'i', .value_name = "ID", .offset = CLI_V(id),          \
     .conflicts = cli_id_conflicts},                                                                                   \
        {.kind = decl_arg_str, .long_name = "name", .short_name = 'n', .value_name = "NAME", .offset = CLI_V(name), \
         .conflicts = cli_name_conflicts}

static const struct decl_arg cli_key_args[] = {
    {.kind = decl_arg_str, .value_name = "key", .choices = cli_keys, .offset = CLI_V(key)},
};
static const struct decl_arg cli_item_args[] = {
    {.kind = decl_arg_str, .value_name = "item_type", .choices = cli_item_types, .offset = CLI_V(item_type)},
    CLI_ID_OR_NAME,
};
static const struct decl_command cli_get_commands[] = {
    {.name = "key", .about = "Get data by key", .args = cli_key_args, .arg_count = 1, .id = spt_cli_cmd_get_key},
    {.name = "item", .about = "Get a Spotify item's data", .args = cli_item_args, .arg_count = 3,
     .id = spt_cli_cmd_get_item},
};

static const struct decl_arg cli_context_args[] = {
    {.kind = decl_arg_str, .value_name = "context_type", .choices = cli_context_types, .offset = CLI_V(item_type)},
    {.kind = decl_arg_switch, .long_name = "shuffle", .short_name = 's',
     .help = "Shuffle tracks within the launched playback", .offset = CLI_V(shuffle)},
    CLI_ID_OR_NAME,
};
static const struct decl_arg cli_track_args[] = {CLI_ID_OR_NAME};
static const struct decl_arg cli_liked_args[] = {
    {.kind = decl_arg_u64, .long_name = "limit", .short_name = 'l', .value_name = "LIMIT", .default_value = "200",
     .help = "The limit for number of tracks to play", .offset = CLI_V(limit)},
    {.kind = decl_arg_switch, .long_name = "random", .short_name = 'r',
     .help = "Randomly pick the tracks instead of picking tracks from the beginning", .offset = CLI_V(random)},
};
static const struct decl_arg cli_radio_args[] = {
    {.kind = decl_arg_str, .value_name = "item_type", .choices = cli_item_types, .flags = DECL_OPTIONAL,
     .offset = CLI_V(item_type)},
    {.kind = decl_arg_switch, .long_name = "random-song", .short_name = 'r',
     .help = "Seed the radio with a random song from the playlist", .offset = CLI_V(random_song)},
    CLI_ID_OR_NAME,
};
static const struct decl_command cli_start_commands[] = {
    {.name = "context", .about = "Start a context playback", .args = cli_context_args, .arg_count = 4,
     .id = spt_cli_cmd_start_context},
    {.name = "track", .about = "Start playback for a track", .args = cli_track_args, .arg_count = 2,
     .id = spt_cli_cmd_start_track},
    {.name = "liked", .about = "Start a liked tracks playback", .args = cli_liked_args, .arg_count = 2,
     .id = spt_cli_cmd_start_liked},
    {.name = "radio", .about = "Start a radio playback", .args = cli_radio_args, .arg_count = 4,
     .id = spt_cli_cmd_start_radio},
};

static const struct decl_arg cli_volume_args[] = {
    {.kind = decl_arg_i64, .value_name = "percent", .offset = CLI_V(number)},
    {.kind = decl_arg_switch, .long_name = "offset", .help = "Increase the volume percent by an offset",
     .offset = CLI_V(offset)},
};
static const struct decl_arg cli_seek_args[] = {
    {.kind = decl_arg_i64, .value_name = "position_offset_ms", .offset = CLI_V(number)},
};
static const struct decl_command cli_playback_commands[] = {
    {.name = "start", .about = "Start a new playback", .subcommands = cli_start_commands,
     .subcommand_count = sizeof cli_start_commands / sizeof cli_start_commands[0], .subcommand_required = true},
    {.name = "play-pause", .about = "Toggle between play and pause", .id = spt_cli_cmd_play_pause},
    {.name = "play", .about = "Resume the current playback if stopped", .id = spt_cli_cmd_play},
    {.name = "pause", .about = "Pause the current playback if playing", .id = spt_cli_cmd_pause},
    {.name = "next", .about = "Skip to the next track", .id = spt_cli_cmd_next},
    {.name = "previous", .about = "Skip to the previous track", .id = spt_cli_cmd_previous},
    {.name = "shuffle", .about = "Toggle the shuffle mode", .id = spt_cli_cmd_shuffle},
    {.name = "repeat", .about = "Cycle the repeat mode", .id = spt_cli_cmd_repeat},
    {.name = "volume", .about = "Set the volume percentage", .args = cli_volume_args, .arg_count = 2,
     .id = spt_cli_cmd_volume},
    {.name = "seek", .about = "Seek by an offset milliseconds", .args = cli_seek_args, .arg_count = 1,
     .id = spt_cli_cmd_seek},
};

static const struct decl_arg cli_like_args[] = {
    {.kind = decl_arg_switch, .long_name = "unlike", .short_name = 'u', .help = "Unlike the currently playing track",
     .offset = CLI_V(unlike)},
};

static const struct decl_arg cli_new_args[] = {
    {.kind = decl_arg_str, .value_name = "name", .flags = DECL_OPTIONAL, .offset = CLI_V(first)},
    {.kind = decl_arg_str, .value_name = "description", .flags = DECL_OPTIONAL, .offset = CLI_V(second)},
    {.kind = decl_arg_switch, .long_name = "public", .short_name = 'p', .help = "Sets the playlist to public",
     .offset = CLI_V(public_)},
    {.kind = decl_arg_switch, .long_name = "collab", .short_name = 'c', .help = "Sets the playlist to collaborative",
     .offset = CLI_V(collab)},
};
static const struct decl_arg cli_one_id_args[] = {
    {.kind = decl_arg_str, .value_name = "id", .flags = DECL_OPTIONAL, .offset = CLI_V(first)},
};
static const struct decl_arg cli_import_args[] = {
    {.kind = decl_arg_str, .value_name = "from", .flags = DECL_OPTIONAL, .offset = CLI_V(first)},
    {.kind = decl_arg_str, .value_name = "to", .flags = DECL_OPTIONAL, .offset = CLI_V(second)},
    {.kind = decl_arg_switch, .long_name = "delete", .short_name = 'd',
     .help = "Deletes any previously imported tracks that are no longer in the imported playlist since last import.",
     .offset = CLI_V(delete_)},
};
static const struct decl_arg cli_sync_args[] = {
    {.kind = decl_arg_str, .value_name = "id", .flags = DECL_OPTIONAL, .offset = CLI_V(first)},
    {.kind = decl_arg_switch, .long_name = "delete", .short_name = 'd',
     .help = "Deletes any previously imported tracks that are no longer in an imported playlist since last import.",
     .offset = CLI_V(delete_)},
};
static const struct decl_arg cli_edit_args[] = {
    {.kind = decl_arg_str, .value_name = "action", .help = "Action to perform", .choices = cli_edit_actions,
     .offset = CLI_V(edit_action)},
    {.kind = decl_arg_str, .value_name = "playlist_id", .help = "Playlist ID", .offset = CLI_V(playlist_id)},
    {.kind = decl_arg_str, .long_name = "track-id", .short_name = 't', .value_name = "TRACK_ID",
     .help = "Track ID to add or remove", .offset = CLI_V(track_id), .conflicts = cli_track_conflicts},
    {.kind = decl_arg_str, .long_name = "album-id", .short_name = 'a', .value_name = "ALBUM_ID",
     .help = "Album ID to add or remove", .offset = CLI_V(album_id), .conflicts = cli_album_conflicts},
};
static const struct decl_command cli_playlist_commands[] = {
    {.name = "new", .about = "Create a new playlist", .args = cli_new_args, .arg_count = 4,
     .id = spt_cli_cmd_playlist_new},
    {.name = "delete", .about = "Delete a playlist", .args = cli_one_id_args, .arg_count = 1,
     .id = spt_cli_cmd_playlist_delete},
    {.name = "import", .about = "Imports all songs from a playlist into another playlist.", .args = cli_import_args,
     .arg_count = 3, .id = spt_cli_cmd_playlist_import},
    {.name = "list", .about = "Lists all user playlists.", .id = spt_cli_cmd_playlist_list},
    {.name = "fork", .about = "Creates a copy of a playlist and imports it.", .args = cli_one_id_args, .arg_count = 1,
     .id = spt_cli_cmd_playlist_fork},
    {.name = "sync", .about = "Syncs imports for all playlists or a single playlist.", .args = cli_sync_args,
     .arg_count = 2, .id = spt_cli_cmd_playlist_sync},
    {.name = "edit", .about = "Add or remove tracks or albums from a playlist.", .args = cli_edit_args,
     .arg_count = 4, .id = spt_cli_cmd_playlist_edit},
};

static const struct decl_arg cli_search_args[] = {
    {.kind = decl_arg_str, .value_name = "query", .help = "Search query", .offset = CLI_V(query)},
};
static const struct decl_arg cli_lyrics_args[] = {CLI_ID_OR_NAME};

static const struct decl_command cli_commands[] = {
    {.name = "get", .about = "Get Spotify data", .subcommands = cli_get_commands,
     .subcommand_count = sizeof cli_get_commands / sizeof cli_get_commands[0], .subcommand_required = true},
    {.name = "playback", .about = "Interact with the playback", .subcommands = cli_playback_commands,
     .subcommand_count = sizeof cli_playback_commands / sizeof cli_playback_commands[0],
     .subcommand_required = true},
    {.name = "like", .about = "Like currently playing track", .args = cli_like_args, .arg_count = 1,
     .id = spt_cli_cmd_like},
    {.name = "authenticate", .about = "Authenticate the application", .id = spt_cli_cmd_authenticate},
    {.name = "playlist", .about = "Playlist editing", .subcommands = cli_playlist_commands,
     .subcommand_count = sizeof cli_playlist_commands / sizeof cli_playlist_commands[0],
     .subcommand_required = true},
    {.name = "search", .about = "Search spotify", .args = cli_search_args, .arg_count = 1, .id = spt_cli_cmd_search},
    {.name = "features", .about = "Print compiled in features", .id = spt_cli_cmd_features},
    {.name = "lyrics", .about = "Print provided track's lyrics or current playing track, if no argument specified",
     .args = cli_lyrics_args, .arg_count = 2, .id = spt_cli_cmd_lyrics},
    {.name = "quit", .about = "Quit the running application", .id = spt_cli_cmd_quit},
};

// After import's help (clap's after_help).
#define CLI_IMPORT_AFTER_HELP                                                                                          \
    "Import data for each playlist is stored inside the application's cache folder. If imported again, the command " \
    "only imports new tracks since last import."

// --- Parsing -----------------------------------------------------------------------------------------

STATUS static enum status cli_home_folder(struct buf *out, const char *under, struct error *err) {
    struct buf home;
    buf_init(&home, out->a);
    // dirs_next::home_dir: on Unix $HOME when it's set, else the passwd entry (platform_home reads
    // the entry first); on Windows the profile folder.
    bool found = false;
#ifndef _WIN32
    found = platform_env(platform_env_home, &home) && home.len > 0;
    if (!found) buf_clear(&home);
#endif
    if (!found && (!platform_home(&home) || home.len == 0)) {
        buf_drop(&home);
        error_set(err, "cannot find the $HOME folder");
        return status_failed;
    }
    platform_path_join(out, buf_str(&home), str_from(under));
    buf_drop(&home);
    return status_ok;
}

STATUS enum status spt_cli_default_config_folder(struct buf *out, struct error *err) {
    return cli_home_folder(out, ".config/spotify-player", err);
}

STATUS enum status spt_cli_default_cache_folder(struct buf *out, struct error *err) {
    return cli_home_folder(out, ".cache/spotify-player", err);
}

// clap's error for the id_or_name or content_id group, none of whose flags was given.
static void cli_group_missing(struct spt_cli_line *line, const char *group) {
    line->exit = true;
    line->to_stderr = true;
    line->code = 2;
    buf_format(&line->text,
               "error: the following required arguments were not provided:\n  <%s>\n\nFor more information, try "
               "'--help'.\n",
               group);
}

// clap's value_parser!(i8).range(-100..=100) on volume's percent.
static void cli_percent_out_of_range(struct spt_cli_line *line, int64_t n) {
    line->exit = true;
    line->to_stderr = true;
    line->code = 2;
    buf_format(&line->text,
               "error: invalid value '%lld' for '<percent>': %lld is not in -100..=100\n\nFor more information, "
               "try '--help'.\n",
               (long long)n, (long long)n);
}

// NonEmptyStringValueParser: an empty value is refused.
static bool cli_empty_refused(struct spt_cli_line *line, str value, const char *name) {
    if (value.ptr == nullptr || value.len > 0) return false;
    line->exit = true;
    line->to_stderr = true;
    line->code = 2;
    buf_format(&line->text,
               "error: a value is required for '[%s]' but none was supplied\n\nFor more information, try '--help'.\n",
               name);
    return true;
}

// The checks clap's table makes that decl's has no field for.
static void cli_check(struct spt_cli_line *line) {
    const struct spt_cli_values *v = &line->values;
    switch (line->command) {
    case spt_cli_cmd_get_item:
    case spt_cli_cmd_start_context:
    case spt_cli_cmd_start_track:
    case spt_cli_cmd_start_radio:
        if (v->id.ptr == nullptr && v->name.ptr == nullptr) cli_group_missing(line, "--id <ID>|--name <NAME>");
        return;
    case spt_cli_cmd_volume:
        if (v->number < -100 || v->number > 100) cli_percent_out_of_range(line, v->number);
        return;
    case spt_cli_cmd_playlist_new:
        if (!cli_empty_refused(line, v->first, "name")) (void)cli_empty_refused(line, v->second, "description");
        return;
    case spt_cli_cmd_playlist_delete:
    case spt_cli_cmd_playlist_fork:
    case spt_cli_cmd_playlist_sync: (void)cli_empty_refused(line, v->first, "id"); return;
    case spt_cli_cmd_playlist_import:
        if (!cli_empty_refused(line, v->first, "from")) (void)cli_empty_refused(line, v->second, "to");
        return;
    case spt_cli_cmd_playlist_edit:
        if (cli_empty_refused(line, v->playlist_id, "playlist_id") || cli_empty_refused(line, v->track_id, "track_id") ||
            cli_empty_refused(line, v->album_id, "album_id")) {
            return;
        }
        if (v->track_id.ptr == nullptr && v->album_id.ptr == nullptr) {
            cli_group_missing(line, "--track-id <TRACK_ID>|--album-id <ALBUM_ID>");
        }
        return;
    case spt_cli_none:
    case spt_cli_cmd_get_key:
    case spt_cli_cmd_start_liked:
    case spt_cli_cmd_play_pause:
    case spt_cli_cmd_play:
    case spt_cli_cmd_pause:
    case spt_cli_cmd_next:
    case spt_cli_cmd_previous:
    case spt_cli_cmd_shuffle:
    case spt_cli_cmd_repeat:
    case spt_cli_cmd_seek:
    case spt_cli_cmd_like:
    case spt_cli_cmd_authenticate:
    case spt_cli_cmd_playlist_list:
    case spt_cli_cmd_search:
    case spt_cli_cmd_features:
    case spt_cli_cmd_lyrics:
    case spt_cli_cmd_quit: return;
    }
}

STATUS enum status spt_cli_parse(size_t count, const str *args, struct spt_cli_line *line, struct allocator *a,
                                 struct error *err) {
    *line = (struct spt_cli_line){0};
    buf_init(&line->config_folder, a);
    buf_init(&line->cache_folder, a);
    buf_init(&line->text, a);
    line->values.overrides.a = a;
    // CI's release tag, else dev (buildinfo::tag)
    static char version[64];
    str tag = buildinfo_tag();
    if (tag.len == 0) tag = STR("dev");
    (void)snprintf(version, sizeof version, "%.*s", (int)tag.len, tag.ptr);
    // the folders' defaults, which the help shows (init_cli fails without a home folder)
    struct buf default_config, default_cache;
    buf_init(&default_config, a);
    buf_init(&default_cache, a);
    if (spt_cli_default_config_folder(&default_config, err) != status_ok ||
        spt_cli_default_cache_folder(&default_cache, err) != status_ok) {
        buf_drop(&default_config);
        buf_drop(&default_cache);
        return status_failed;
    }
    buf_put_byte(&default_config, '\0');
    buf_put_byte(&default_cache, '\0');
    const struct decl_arg root_args[] = {
        {.kind = decl_arg_str, .long_name = "theme", .short_name = 't', .value_name = "THEME",
         .help = "Application theme", .offset = CLI_V(theme)},
        {.kind = decl_arg_str, .long_name = "config-folder", .short_name = 'c', .value_name = "FOLDER",
         .default_value = default_config.ptr, .help = "Path to the application's config folder",
         .offset = CLI_V(config_folder)},
        {.kind = decl_arg_str, .long_name = "cache-folder", .short_name = 'C', .value_name = "FOLDER",
         .default_value = default_cache.ptr, .help = "Path to the application's cache folder",
         .offset = CLI_V(cache_folder)},
        {.kind = decl_arg_list, .long_name = "config-override", .short_name = 'o', .value_name = "KEY=VALUE",
         .help = "Override a config option (e.g. -o device.volume=80 -o theme=dracula)", .offset = CLI_V(overrides)},
    };
    const struct decl_command root = {
        .name = "spotify_player",
        .about = "A Spotify player in the terminal with full feature parity",
        .version = version,
        .args = root_args,
        .arg_count = sizeof root_args / sizeof root_args[0],
        .subcommands = cli_commands,
        .subcommand_count = sizeof cli_commands / sizeof cli_commands[0],
        .id = spt_cli_none,
        .style = decl_style_gnu,
    };
    struct decl_parsed parsed;
    if (decl_args_parse(&root, count, args, &line->values, a, &parsed, err) != status_ok) {
        fault("spt: its command line table is wrong: %s", err->text);
    }
    // the values may point at the defaults, which go now
    buf_put(&line->config_folder, line->values.config_folder);
    buf_put(&line->cache_folder, line->values.cache_folder);
    line->values.config_folder = buf_str(&line->config_folder);
    line->values.cache_folder = buf_str(&line->cache_folder);
    buf_drop(&default_config);
    buf_drop(&default_cache);
    if (parsed.exit) {
        line->exit = true;
        line->to_stderr = parsed.stream == decl_stderr;
        line->code = parsed.code;
        buf_put(&line->text, buf_str(&parsed.text));
        if (parsed.code == 0 && parsed.command != nullptr && parsed.command->id == spt_cli_cmd_playlist_import &&
            str_find(buf_str(&parsed.text), STR("Usage:")) < parsed.text.len) {
            buf_put(&line->text, STR("\n" CLI_IMPORT_AFTER_HELP "\n"));
        }
        decl_parsed_drop(&parsed);
        return status_ok;
    }
    line->command = (enum spt_cli_command)parsed.command->id;
    decl_parsed_drop(&parsed);
    cli_check(line);
    return status_ok;
}

void spt_cli_line_drop(struct spt_cli_line *line) {
    decl_strs_drop(&line->values.overrides);
    buf_drop(&line->config_folder);
    buf_drop(&line->cache_folder);
    buf_drop(&line->text);
    *line = (struct spt_cli_line){0};
}

// --- The request -------------------------------------------------------------------------------------

void spt_cli_output_init(struct spt_cli_output *o, struct allocator *a) {
    *o = (struct spt_cli_output){0};
    buf_init(&o->out, a);
    buf_init(&o->err, a);
}

void spt_cli_output_drop(struct spt_cli_output *o) {
    buf_drop(&o->out);
    buf_drop(&o->err);
    *o = (struct spt_cli_output){0};
}

static void cli_target(const struct spt_cli_values *v, struct spt_cli_request *r) {
    r->has_target = v->id.ptr != nullptr || v->name.ptr != nullptr;
    r->target.is_name = v->id.ptr == nullptr;
    buf_put(&r->target.text, r->target.is_name ? v->name : v->id);
}

static enum spt_cli_item_type cli_item_type(str word) {
    if (str_eq(word, STR("album"))) return spt_cli_item_album;
    if (str_eq(word, STR("artist"))) return spt_cli_item_artist;
    if (str_eq(word, STR("track"))) return spt_cli_item_track;
    return spt_cli_item_playlist;
}

// rspotify's PlaylistId::from_id (and its kin): an id that isn't one fails as IdError's Display.
STATUS static enum status cli_from_id(enum spt_id_type type, str id, struct buf *out, struct error *err) {
    if (!spt_id_is_valid(type, id)) {
        error_set(err, "InvalidId");
        return status_failed;
    }
    buf_put(out, id);
    return status_ok;
}

// clap's Arg the handler expected that wasn't required (a panic in the Rust).
STATUS static enum status cli_expect(str value, const char *what, struct error *err) {
    if (value.ptr != nullptr) return status_ok;
    error_set(err, "%s", what);
    return status_failed;
}

STATUS static enum status cli_playback_request(const struct spt_cli_line *line, struct spt_cli_request *r,
                                               struct error *err) {
    const struct spt_cli_values *v = &line->values;
    r->kind = spt_cli_playback;
    switch (line->command) {
    case spt_cli_cmd_start_context:
        r->playback = spt_cli_start_context;
        r->item_type = cli_item_type(v->item_type);
        r->flag = v->shuffle;
        cli_target(v, r);
        return status_ok;
    case spt_cli_cmd_start_track: r->playback = spt_cli_start_track; cli_target(v, r); return status_ok;
    case spt_cli_cmd_start_liked:
        r->playback = spt_cli_start_liked_tracks;
        r->number = v->limit > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)v->limit;
        r->flag = v->random;
        return status_ok;
    case spt_cli_cmd_start_radio:
        if (cli_expect(v->item_type, "item_type is required", err) != status_ok) return status_failed;
        r->playback = spt_cli_start_radio;
        r->item_type = cli_item_type(v->item_type);
        r->flag = v->random_song;
        cli_target(v, r);
        return status_ok;
    case spt_cli_cmd_play_pause: r->playback = spt_cli_play_pause; return status_ok;
    case spt_cli_cmd_play: r->playback = spt_cli_play; return status_ok;
    case spt_cli_cmd_pause: r->playback = spt_cli_pause; return status_ok;
    case spt_cli_cmd_next: r->playback = spt_cli_next; return status_ok;
    case spt_cli_cmd_previous: r->playback = spt_cli_previous; return status_ok;
    case spt_cli_cmd_shuffle: r->playback = spt_cli_shuffle; return status_ok;
    case spt_cli_cmd_repeat: r->playback = spt_cli_repeat; return status_ok;
    case spt_cli_cmd_volume:
        r->playback = spt_cli_volume;
        r->number = v->number;
        r->flag = v->offset;
        return status_ok;
    case spt_cli_cmd_seek: r->playback = spt_cli_seek; r->number = v->number; return status_ok;
    case spt_cli_none:
    case spt_cli_cmd_get_key:
    case spt_cli_cmd_get_item:
    case spt_cli_cmd_like:
    case spt_cli_cmd_authenticate:
    case spt_cli_cmd_playlist_new:
    case spt_cli_cmd_playlist_delete:
    case spt_cli_cmd_playlist_import:
    case spt_cli_cmd_playlist_list:
    case spt_cli_cmd_playlist_fork:
    case spt_cli_cmd_playlist_sync:
    case spt_cli_cmd_playlist_edit:
    case spt_cli_cmd_search:
    case spt_cli_cmd_features:
    case spt_cli_cmd_lyrics:
    case spt_cli_cmd_quit: break;
    }
    error_set(err, "invalid command!");
    return status_failed;
}

// handle_playlist_subcommand; what it prints before sending goes to out.
STATUS static enum status cli_playlist_request(const struct spt_cli_line *line, struct spt_cli_request *r,
                                               struct buf *out, struct error *err) {
    const struct spt_cli_values *v = &line->values;
    r->kind = spt_cli_playlist;
    switch (line->command) {
    case spt_cli_cmd_playlist_new:
        if (cli_expect(v->first, "name arg is required", err) != status_ok) return status_failed;
        r->playlist = spt_cli_playlist_new;
        buf_put(&r->text, v->first);
        if (v->second.ptr != nullptr) buf_put(&r->desc, v->second);
        r->flag = v->public_;
        r->collab = v->collab;
        return status_ok;
    case spt_cli_cmd_playlist_delete:
        if (cli_expect(v->first, "id arg is required", err) != status_ok) return status_failed;
        r->playlist = spt_cli_playlist_delete;
        r->has_id = true;
        return cli_from_id(spt_id_playlist, v->first, &r->id, err);
    case spt_cli_cmd_playlist_list: r->playlist = spt_cli_playlist_list; return status_ok;
    case spt_cli_cmd_playlist_import:
        if (cli_expect(v->first, "'from' PlaylistID is required.", err) != status_ok ||
            cli_expect(v->second, "'to' PlaylistID is required.", err) != status_ok) {
            return status_failed;
        }
        r->playlist = spt_cli_playlist_import;
        r->has_id = true;
        r->flag = v->delete_;
        if (cli_from_id(spt_id_playlist, v->first, &r->id, err) != status_ok ||
            cli_from_id(spt_id_playlist, v->second, &r->to, err) != status_ok) {
            return status_failed;
        }
        buf_format(out, "Importing '%.*s' into '%.*s'...\n\n", (int)v->first.len, v->first.ptr, (int)v->second.len,
                   v->second.ptr);
        return status_ok;
    case spt_cli_cmd_playlist_fork:
        if (cli_expect(v->first, "Playlist id is required.", err) != status_ok) return status_failed;
        r->playlist = spt_cli_playlist_fork;
        r->has_id = true;
        if (cli_from_id(spt_id_playlist, v->first, &r->id, err) != status_ok) return status_failed;
        buf_format(out, "Forking '%.*s'...\n\n", (int)v->first.len, v->first.ptr);
        return status_ok;
    case spt_cli_cmd_playlist_sync:
        r->playlist = spt_cli_playlist_sync;
        r->flag = v->delete_;
        if (v->first.ptr == nullptr) {
            buf_put(out, STR("Syncing imports for all playlists...\n\n"));
            return status_ok;
        }
        buf_format(out, "Syncing imports for playlist '%.*s'...\n\n", (int)v->first.len, v->first.ptr);
        r->has_id = true;
        return cli_from_id(spt_id_playlist, v->first, &r->id, err);
    case spt_cli_cmd_playlist_edit:
        r->playlist = spt_cli_playlist_edit;
        r->has_id = true;
        if (cli_from_id(spt_id_playlist, v->playlist_id, &r->id, err) != status_ok) return status_failed;
        r->is_delete = str_eq(v->edit_action, STR("delete"));
        r->has_track = v->track_id.ptr != nullptr;
        if (r->has_track && cli_from_id(spt_id_track, v->track_id, &r->track, err) != status_ok) return status_failed;
        r->has_album = v->album_id.ptr != nullptr;
        if (r->has_album && cli_from_id(spt_id_album, v->album_id, &r->album, err) != status_ok) return status_failed;
        return status_ok;
    case spt_cli_none:
    case spt_cli_cmd_get_key:
    case spt_cli_cmd_get_item:
    case spt_cli_cmd_start_context:
    case spt_cli_cmd_start_track:
    case spt_cli_cmd_start_liked:
    case spt_cli_cmd_start_radio:
    case spt_cli_cmd_play_pause:
    case spt_cli_cmd_play:
    case spt_cli_cmd_pause:
    case spt_cli_cmd_next:
    case spt_cli_cmd_previous:
    case spt_cli_cmd_shuffle:
    case spt_cli_cmd_repeat:
    case spt_cli_cmd_volume:
    case spt_cli_cmd_seek:
    case spt_cli_cmd_like:
    case spt_cli_cmd_authenticate:
    case spt_cli_cmd_search:
    case spt_cli_cmd_features:
    case spt_cli_cmd_lyrics:
    case spt_cli_cmd_quit: break;
    }
    error_set(err, "invalid command!");
    return status_failed;
}

// The request a subcommand sends.
STATUS static enum status cli_request(const struct spt_cli_line *line, struct spt_cli_request *r, struct buf *out,
                                      struct error *err) {
    const struct spt_cli_values *v = &line->values;
    switch (line->command) {
    case spt_cli_cmd_get_key: {
        r->kind = spt_cli_get_key;
        for (size_t i = 0; cli_keys[i] != nullptr; i++) {
            if (str_eq(v->key, str_from(cli_keys[i]))) r->key = (enum spt_cli_key)i;
        }
        return status_ok;
    }
    case spt_cli_cmd_get_item:
        r->kind = spt_cli_get_item;
        r->item_type = cli_item_type(v->item_type);
        cli_target(v, r);
        return status_ok;
    case spt_cli_cmd_like: r->kind = spt_cli_like; r->flag = v->unlike; return status_ok;
    case spt_cli_cmd_quit: r->kind = spt_cli_quit; return status_ok;
    case spt_cli_cmd_search: r->kind = spt_cli_search; buf_put(&r->text, v->query); return status_ok;
    case spt_cli_cmd_lyrics: r->kind = spt_cli_lyrics; cli_target(v, r); return status_ok;
    case spt_cli_cmd_start_context:
    case spt_cli_cmd_start_track:
    case spt_cli_cmd_start_liked:
    case spt_cli_cmd_start_radio:
    case spt_cli_cmd_play_pause:
    case spt_cli_cmd_play:
    case spt_cli_cmd_pause:
    case spt_cli_cmd_next:
    case spt_cli_cmd_previous:
    case spt_cli_cmd_shuffle:
    case spt_cli_cmd_repeat:
    case spt_cli_cmd_volume:
    case spt_cli_cmd_seek: return cli_playback_request(line, r, err);
    case spt_cli_cmd_playlist_new:
    case spt_cli_cmd_playlist_delete:
    case spt_cli_cmd_playlist_import:
    case spt_cli_cmd_playlist_list:
    case spt_cli_cmd_playlist_fork:
    case spt_cli_cmd_playlist_sync:
    case spt_cli_cmd_playlist_edit: return cli_playlist_request(line, r, out, err);
    case spt_cli_none:
    case spt_cli_cmd_authenticate:
    case spt_cli_cmd_features: break;
    }
    error_set(err, "invalid command!");
    return status_failed;
}

// --- The subcommand's side of the socket -------------------------------------------------------------

// print_features: the PC build's (cast, ascii-cover, media-control).
static void cli_features(struct buf *out) {
    static const struct {
        const char *name;
        bool on;
    } features[] = {
        {"streaming", false}, {"cast", true},           {"ascii-cover", true}, {"media-control", true},
        {"image", false},     {"ratatui-image", false}, {"sixel", false},      {"pixelate", false},
        {"notify", false},    {"fzf", false},
    };
    buf_put(out, STR("Compile-time features:\n"));
    for (size_t i = 0; i < sizeof features / sizeof features[0]; i++) {
        buf_format(out, "  %s %s\n", features[i].on ? "\xE2\x9C\x93" : "\xE2\x9C\x97", features[i].name);
    }
}

// The subcommand's own socket and, with no spt open, its own client and the socket answering it.
struct cli_session {
    struct allocator *a;
    struct platform_udp udp;
    bool own;
    struct spt_client client;
    struct spt_cli_server server;
};

// try_connect_to_client: an empty datagram to client_port asks whether an spt is there. Refused,
// none is: this process starts a client on the relay and answers itself.
STATUS static enum status cli_connect(struct cli_session *s, const struct spt_configs *configs, struct error *err) {
    uint16_t port = configs->app.client_port;
    if (platform_udp_connect(&s->udp, platform_udp_loopback(port), err) != status_ok) return status_failed;
    if (platform_udp_send(&s->udp, STR(""), err) != status_ok) return status_failed;
    char byte[1];
    size_t got = 0;
    struct platform_udp_peer from;
    enum platform_udp_failure why = platform_udp_other;
    struct error recv_err;
    if (platform_udp_receive(&s->udp, byte, sizeof byte, &got, &from, &why, &recv_err) == status_ok) return status_ok;
    if (why != platform_udp_refused) {
        *err = recv_err;
        return status_failed;
    }
    // no running spt: a client of this process's own, a PC's, on the session's relay
    struct buf base, key_path;
    buf_init(&base, s->a);
    buf_init(&key_path, s->a);
    spt_relay_base_url(&base, buf_str(&configs->app.cast_server));
    spt_relay_key_path(&key_path, spt_session_folder(configs));
    spt_client_init_at(&s->client, nullptr, buf_str(&base), buf_str(&key_path), s->a);
    buf_drop(&base);
    buf_drop(&key_path);
    s->own = true;
    // bound before its thread starts, so the request sent next finds it
    return spt_cli_server_start(&s->server, configs, &s->client, nullptr, port, s->a, err);
}

// receive_response: the answer's pieces until an empty one, then the Response they make.
STATUS static enum status cli_receive(struct cli_session *s, bool *ok, struct buf *data, struct error *err) {
    struct buf json;
    buf_init(&json, s->a);
    char *piece = ALLOC(s->a, char, SPT_CLI_MAX_REQUEST);
    enum status result = status_ok;
    for (;;) {
        size_t got = 0;
        struct platform_udp_peer from;
        enum platform_udp_failure why;
        if (platform_udp_receive(&s->udp, piece, SPT_CLI_MAX_REQUEST, &got, &from, &why, err) != status_ok) {
            result = status_failed;
            break;
        }
        if (got == 0) break;
        buf_put(&json, (str){piece, got});
    }
    ALLOC_DROP(s->a, piece, SPT_CLI_MAX_REQUEST);
    if (result == status_ok) result = spt_cli_response_read(buf_str(&json), ok, data, err);
    buf_drop(&json);
    return result;
}

// What the answer prints: Ok's bytes with each "\n" escape made a line break, then a line break.
static void cli_print_ok(str data, struct buf *out) {
    for (size_t i = 0; i < data.len; i++) {
        if (data.ptr[i] == '\\' && i + 1 < data.len && data.ptr[i + 1] == 'n') {
            buf_put_byte(out, '\n');
            i++;
        } else {
            buf_put_byte(out, data.ptr[i]);
        }
    }
    buf_put_byte(out, '\n');
}

STATUS enum status spt_cli_handle_subcommand(const struct spt_cli_line *line, const struct spt_configs *configs,
                                             struct spt_cli_output *out, struct allocator *a, struct error *err) {
    out->code = 0;
    // the commands that need no client
    switch (line->command) {
    case spt_cli_cmd_authenticate:
        // a PC signs in to nothing (kb spt-one-spotify-sign-in)
        buf_put(&out->out, STR("Nothing to sign in to here: the session holds the one Spotify sign-in, and a PC "
                               "reaches Spotify through its relay.\n"));
        return status_ok;
    case spt_cli_cmd_features: cli_features(&out->out); return status_ok;
    case spt_cli_none:
    case spt_cli_cmd_get_key:
    case spt_cli_cmd_get_item:
    case spt_cli_cmd_start_context:
    case spt_cli_cmd_start_track:
    case spt_cli_cmd_start_liked:
    case spt_cli_cmd_start_radio:
    case spt_cli_cmd_play_pause:
    case spt_cli_cmd_play:
    case spt_cli_cmd_pause:
    case spt_cli_cmd_next:
    case spt_cli_cmd_previous:
    case spt_cli_cmd_shuffle:
    case spt_cli_cmd_repeat:
    case spt_cli_cmd_volume:
    case spt_cli_cmd_seek:
    case spt_cli_cmd_like:
    case spt_cli_cmd_playlist_new:
    case spt_cli_cmd_playlist_delete:
    case spt_cli_cmd_playlist_import:
    case spt_cli_cmd_playlist_list:
    case spt_cli_cmd_playlist_fork:
    case spt_cli_cmd_playlist_sync:
    case spt_cli_cmd_playlist_edit:
    case spt_cli_cmd_search:
    case spt_cli_cmd_lyrics:
    case spt_cli_cmd_quit: break;
    }

    struct cli_session s = {.a = a};
    uint16_t bound = 0;
    bool in_use = false;
    if (platform_udp_bind(0, &s.udp, &bound, &in_use, err) != status_ok) return status_failed;
    enum status result = cli_connect(&s, configs, err);
    if (result != status_ok) {
        struct error cause = *err;
        error_set(err, "try to connect to a client\n\nCaused by:\n    %s", cause.text);
    }

    struct spt_cli_request r;
    spt_cli_request_init(&r, a);
    if (result == status_ok) result = cli_request(line, &r, &out->out, err);
    struct buf request;
    buf_init(&request, a);
    if (result == status_ok) {
        spt_cli_request_write(&r, &request);
        if (request.len > SPT_CLI_MAX_REQUEST) {
            error_set(err, "the request is %zu bytes, more than a datagram's %d", request.len, SPT_CLI_MAX_REQUEST);
            result = status_failed;
        }
    }
    if (result == status_ok) result = platform_udp_send(&s.udp, buf_str(&request), err);
    bool ok = false;
    struct buf data;
    buf_init(&data, a);
    if (result == status_ok) result = cli_receive(&s, &ok, &data, err);
    if (result == status_ok) {
        if (s.own && atomic_load(&s.server.quit)) {
            // the Rust's process::exit(0) from its own socket's thread: nothing printed
        } else if (ok) {
            cli_print_ok(buf_str(&data), &out->out);
        } else {
            buf_put(&out->err, buf_str(&data));
            buf_put_byte(&out->err, '\n');
            out->code = 1;
        }
    }
    buf_drop(&data);
    buf_drop(&request);
    spt_cli_request_drop(&r);
    if (s.own) {
        spt_cli_server_stop(&s.server);
        spt_client_drop(&s.client);
    }
    platform_udp_close(&s.udp);
    return result;
}

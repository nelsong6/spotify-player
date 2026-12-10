// Commands: their descriptions, Debug forms, order, and keymap.toml's forms of them.
#include "../src/command.h"

#include "check.h"

static bool desc_is(struct spt_command c, const char *expected) {
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_command_desc(&out, c);
    bool same = str_eq(buf_str(&out), str_from(expected));
    buf_drop(&out);
    return same;
}

static bool debug_is(struct spt_command c, const char *expected) {
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_command_debug(&out, c);
    bool same = str_eq(buf_str(&out), str_from(expected));
    buf_drop(&out);
    return same;
}

#define ONE_FIELDS(X) X(custom(spt_command), command, "command")
DECL_RECORD(spt_test_one, ONE_FIELDS);
DECL_DESCRIBE(spt_test_one, ONE_FIELDS);

static bool reads(const char *toml, struct spt_command *out) {
    struct spt_test_one value;
    struct error err;
    if (decl_toml_read(&spt_test_one_decl, str_from(toml), &value, alloc_heap(), &err) != status_ok) return false;
    *out = value.command;
    decl_drop(&spt_test_one_decl, &value);
    return true;
}

static bool fails_with(const char *toml, const char *words) {
    struct spt_test_one value;
    struct error err;
    if (decl_toml_read(&spt_test_one_decl, str_from(toml), &value, alloc_heap(), &err) == status_ok) {
        decl_drop(&spt_test_one_decl, &value);
        return false;
    }
    return str_find(error_text(&err), str_from(words)) < error_text(&err).len;
}

int main(void) {
    CHECK(desc_is(SPT_COMMAND(next_track), "next track"));
    CHECK(desc_is((struct spt_command){.kind = spt_command_volume_change, .offset = -5}, "change playback volume by -5"));
    CHECK(desc_is(SPT_COMMAND(seek_forward), "seek forward by 5s"));
    CHECK(desc_is((struct spt_command){.kind = spt_command_seek_backward, .has_duration = true, .duration = 10},
                  "seek backward by 10s"));
    CHECK(desc_is(SPT_COMMAND(open_command_palette), "open the command palette: search and run what's in the menu"));

    CHECK(debug_is(SPT_COMMAND(quit), "Quit"));
    CHECK(debug_is((struct spt_command){.kind = spt_command_volume_change, .offset = 5}, "VolumeChange { offset: 5 }"));
    CHECK(debug_is(SPT_COMMAND(seek_forward), "SeekForward { duration: None }"));
    CHECK(debug_is((struct spt_command){.kind = spt_command_seek_forward, .has_duration = true, .duration = 3},
                   "SeekForward { duration: Some(3) }"));
    CHECK(str_eq(spt_action_name(spt_action_go_to_random_song_radio), STR("GoToRandomSongRadio")));

    // the derived order: by variant, then the value, None first
    struct spt_command some3 = {.kind = spt_command_seek_forward, .has_duration = true, .duration = 3};
    CHECK(spt_command_compare(SPT_COMMAND(none), SPT_COMMAND(next_track)) < 0);
    CHECK(spt_command_compare(SPT_COMMAND(seek_forward), some3) < 0);
    CHECK(spt_command_eq(SPT_COMMAND(mute), SPT_COMMAND(mute)));

    struct spt_command c;
    CHECK(reads("command = \"NextTrack\"", &c) && c.kind == spt_command_next_track);
    CHECK(reads("command = { VolumeChange = { offset = 1 } }", &c) && c.kind == spt_command_volume_change &&
          c.offset == 1);
    CHECK(reads("command = { SeekForward = { duration = 10 } }", &c) && c.has_duration && c.duration == 10);
    CHECK(reads("command = { SeekBackward = {} }", &c) && c.kind == spt_command_seek_backward && !c.has_duration);
    CHECK(fails_with("command = \"Nope\"", "unknown variant `Nope`"));
    CHECK(fails_with("command = \"VolumeChange\"", "expected struct variant"));
    CHECK(fails_with("command = { VolumeChange = {} }", "missing field `offset`"));
    CHECK(fails_with("command = { SeekForward = { duration = 70000 } }", "expected u16"));
    CHECK(fails_with("command = { Quit = {} }", "expected unit variant Command::Quit"));
    CHECK(fails_with("\n\ncommand = 5", "TOML parse error at line 3"));
    return check_end("command_test");
}

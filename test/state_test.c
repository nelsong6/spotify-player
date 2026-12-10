// The saved session, the problems, the request tracker and the small helpers.
#include "../src/problem.h"
#include "../src/requests.h"
#include "../src/session.h"
#include "../src/utils.h"

#include "check.h"
#include "platform.h"

#include <stdio.h>

static bool text_is(struct buf *b, const char *expected) {
    bool same = str_eq(buf_str(b), str_from(expected));
    if (!same) (void)fprintf(stderr, "  got \"%.*s\", want \"%s\"\n", (int)b->len, b->ptr, expected);
    buf_clear(b);
    return same;
}

static void helpers(void) {
    struct buf b;
    buf_init(&b, alloc_heap());
    spt_format_duration(&b, 215999);
    CHECK(text_is(&b, "3:35"));
    spt_format_duration(&b, 5000);
    CHECK(text_is(&b, "0:05"));
    spt_parse_uri(&b, STR("spotify:user:someone:playlist:37i9dQZF1DXcBWIGoYBM5M"));
    CHECK(text_is(&b, "spotify:playlist:37i9dQZF1DXcBWIGoYBM5M"));
    spt_parse_uri(&b, STR("spotify:track:4iV5W9uYEdYUVa79Axb7Rh"));
    CHECK(text_is(&b, "spotify:track:4iV5W9uYEdYUVa79Axb7Rh"));
    CHECK(spt_query_matches(STR(""), STR("anything")));
    CHECK(spt_query_matches(STR("abba water"), STR("Waterloo \xE2\x80\xA2 ABBA")));
    CHECK(!spt_query_matches(STR("abba fire"), STR("Waterloo \xE2\x80\xA2 ABBA")));
    buf_drop(&b);
}

static void temp_path(struct buf *path) {
    struct buf temp;
    buf_init(&temp, alloc_heap());
    platform_temp_dir(&temp);
    uint64_t r = 0;
    struct error err;
    CHECK(platform_random(&r, sizeof r, &err) == status_ok);
    char leaf[64];
    int len = snprintf(leaf, sizeof leaf, "spt-session-%llx.json", (unsigned long long)r);
    platform_path_join(path, buf_str(&temp), (str){leaf, (size_t)len});
    buf_drop(&temp);
}

static bool file_is(str path, const char *expected) {
    struct buf text;
    buf_init(&text, alloc_heap());
    struct error err;
    bool same = platform_file_read(path, &text, &err) == status_ok && str_eq(buf_str(&text), str_from(expected));
    if (!same) (void)fprintf(stderr, "  got %.*s\n", (int)text.len, text.ptr);
    buf_drop(&text);
    return same;
}

static void saved_session(void) {
    struct buf b, path;
    buf_init(&b, alloc_heap());
    buf_init(&path, alloc_heap());
    spt_session_path(&b, STR(""), STR("cache"));
    CHECK(str_ends_with(buf_str(&b), STR("last_session.json")));
    buf_clear(&b);
    temp_path(&path);
    struct error err;

    CHECK(spt_continue_next(spt_continue_stop) == spt_continue_playlist_radio);
    CHECK(str_eq(spt_continue_label(spt_continue_song_radio), STR("song radio")));

    struct spt_session_state s;
    spt_session_state_init(&s, buf_str(&path), alloc_heap());
    // a radio page recorded before its tracks start playing stays in the session
    struct spt_track tracks[1] = {0};
    buf_init(&tracks[0].id.id, alloc_heap());
    buf_put(&tracks[0].id.id, STR("4iV5W9uYEdYUVa79Axb7Rh"));
    buf_init(&tracks[0].name, alloc_heap());
    buf_put(&tracks[0].name, STR("Song"));
    spt_session_record_radio(&s, STR("radio:x"), STR("Song Radio"), tracks, 1, false, STR(""));
    struct spt_playback_start start = {.is_uris = true};
    buf_init(DECL_PUSH(start.uris, alloc_heap()), alloc_heap());
    buf_put(&start.uris.items[0], STR("spotify:track:4iV5W9uYEdYUVa79Axb7Rh"));
    spt_session_record_start(&s, &start);
    CHECK(s.session.radio.some);
    CHECK(file_is(buf_str(&path),
                  "{\"context_uri\":null,\"uris\":[\"spotify:track:4iV5W9uYEdYUVa79Axb7Rh\"],\"radio\":{\"uri\":"
                  "\"radio:x\",\"kind\":\"Song Radio\",\"tracks\":[{\"id\":\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":"
                  "\"Song\",\"artists\":[],\"album\":null,\"duration\":{\"secs\":0,\"nanos\":0},\"explicit\":false}],"
                  "\"source_playlist\":null},\"current_uri\":null,\"progress_ms\":0,\"continue_mode\":"
                  "\"PlaylistRadio\"}"));
    CHECK(spt_saved_session_holds(&s.session, false, STR(""), STR("spotify:track:4iV5W9uYEdYUVa79Axb7Rh")));
    CHECK(!spt_saved_session_holds(&s.session, false, STR(""), STR("spotify:track:5iV5W9uYEdYUVa79Axb7Rh")));

    // a context's playback drops the radio
    struct spt_playback_start context = {0};
    spt_context_id_set(&context.context, spt_context_album, STR("0sNOF9WDwhWunNAHPD3Baj"), alloc_heap());
    spt_session_record_start(&s, &context);
    CHECK(!s.session.radio.some);
    CHECK(spt_saved_session_holds(&s.session, true, STR("spotify:album:0sNOF9WDwhWunNAHPD3Baj"), STR("")));
    spt_session_cycle_continue_mode(&s);
    CHECK(s.session.continue_mode == spt_continue_song_radio);

    // another instance's write is taken in
    CHECK(platform_file_write(buf_str(&path),
                              STR("{\"context_uri\":\"spotify:playlist:37i9dQZF1DXcBWIGoYBM5M\",\"uris\":[],"
                                  "\"radio\":null,\"current_uri\":null,\"progress_ms\":5,\"continue_mode\":\"Stop\"}"),
                              &err) == status_ok);
    // the file's time may not have moved on a coarse clock; forget it as the other instance's would
    s.seen = false;
    spt_session_sync(&s);
    CHECK(s.session.progress_ms == 5 && s.session.continue_mode == spt_continue_stop);

    // a file that can't be read is a problem, not a session
    CHECK(platform_file_write(buf_str(&path), STR("{\"uris\":3}"), &err) == status_ok);
    struct spt_saved_session loaded;
    CHECK(!spt_session_load(buf_str(&path), &loaded, alloc_heap()));
    CHECK(spt_problem_get(spt_problem_saved_session, &b));
    CHECK(str_starts_with(buf_str(&b), STR("The radio's saved place couldn't be read")));
    buf_clear(&b);
    spt_problem_clear(spt_problem_saved_session);
    // continue_mode may be missing
    CHECK(platform_file_write(buf_str(&path), STR("{\"context_uri\":null,\"uris\":[\"a\"],\"progress_ms\":1}"), &err) ==
          status_ok);
    CHECK(spt_session_load(buf_str(&path), &loaded, alloc_heap()));
    CHECK(loaded.continue_mode == spt_continue_playlist_radio);
    decl_drop(&spt_saved_session_decl, &loaded);

    decl_drop(&spt_playback_start_decl, &start);
    decl_drop(&spt_playback_start_decl, &context);
    spt_session_state_drop(&s);
    CHECK(platform_file_remove(buf_str(&path), &err) == status_ok);
    buf_drop(&path);
    buf_drop(&b);
}

static void problems(void) {
    spt_problem_set(spt_problem_keeper, STR("can't refill Bike"));
    spt_problem_set(spt_problem_no_player, STR("no player"));
    struct spt_problems list = {0};
    spt_problems_current(&list, alloc_heap());
    CHECK(list.items.len == 2);
    if (list.items.len == 2) {
        CHECK(list.items.items[0].kind.kind == spt_problem_no_player);
        CHECK(list.items.items[1].kind.kind == spt_problem_keeper);
    }
    // the same problem reported again doesn't change the list
    uint64_t version = spt_problems_version();
    spt_problem_set(spt_problem_no_player, STR("no player"));
    CHECK(spt_problems_version() == version);
    CHECK(spt_problems_wait_change(version, 1) == version);

    // a longer wait isn't shortened by a shorter one
    spt_problem_wait(spt_problem_other, STR("rate limit"), 60000);
    spt_problem_wait(spt_problem_other, STR("rate limit"), 1000);
    decl_drop(&spt_problems_decl, &list);
    list = (struct spt_problems){0};
    spt_problems_current(&list, alloc_heap());
    CHECK(list.items.len == 3);
    if (list.items.len == 3) {
        CHECK(list.items.items[2].until_ms.value - list.items.items[2].since_ms >= 59000);
    }

    // one shown for no time has passed
    spt_problem_show_for(spt_problem_follow, STR("play failed"), 0);
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK(!spt_problem_get(spt_problem_follow, &b));
    buf_drop(&b);

    spt_problem_clear(spt_problem_no_player);
    spt_problem_clear(spt_problem_keeper);
    spt_problem_clear(spt_problem_other);
    spt_problem_clear(spt_problem_follow);
    decl_drop(&spt_problems_decl, &list);
    list = (struct spt_problems){0};
    spt_problems_current(&list, alloc_heap());
    CHECK(list.items.len == 0);

    // a kind from a newer release still reads
    struct spt_problem p = {0};
    struct error err;
    CHECK(decl_json_read(&spt_problem_decl, STR("{\"kind\":\"something_new\",\"text\":\"x\",\"since_ms\":0}"), &p,
                         alloc_heap(), &err) == status_ok);
    CHECK(p.kind.kind == spt_problem_other && !p.until_ms.some);
    decl_drop(&spt_problem_decl, &p);
    decl_drop(&spt_problems_decl, &list);
}

static void requests(void) {
    struct spt_request_tracker t;
    spt_request_tracker_init(&t, alloc_heap());
    uint64_t a = spt_request_start(&t, STR("GetUser"), STR(""));
    uint64_t b = spt_request_start(&t, STR("Play"), STR("playing"));
    str action = {0};
    uint64_t running = 0;
    CHECK(spt_request_slowest_action(&t, 0, &action, &running) && str_eq(action, STR("playing")));
    CHECK(!spt_request_slowest_action(&t, 60000, &action, &running));
    spt_request_finish(&t, a, true, STR("timed out"));
    spt_request_finish(&t, b, false, STR(""));
    for (int i = 0; i < 25; i++) {
        spt_request_finish(&t, spt_request_start(&t, STR("Next"), STR("")), true, STR("no device"));
    }
    CHECK(t.failure_len == SPT_MAX_FAILURES && t.in_flight_len == 0);
    CHECK(str_eq(buf_str(&t.failures[0].request), STR("Next")));

    struct buf out;
    buf_init(&out, alloc_heap());
    struct decl_json_writer w;
    decl_json_writer_init(&w, &out, decl_json_compact);
    spt_request_write_in_flight(&t, &w);
    CHECK(text_is(&out, "[]"));
    buf_drop(&out);
    spt_request_tracker_drop(&t);
}

int main(void) {
    helpers();
    saved_session();
    problems();
    requests();
    spt_problems_finish();
    return check_end("state_test");
}

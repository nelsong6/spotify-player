// The session app (session_app.c, play_report.c, last_session.c; SES-1020's P12 and P12b), without Spotify:
// - the last session's edits and resume: a radio's page kept for its own tracks, a song that isn't the session's
//   not recorded, where a song is later, the load asked for;
// - the play report's events, field for field, for a song played out, a skip past 30 s, a skip before it (none),
//   and an episode (none);
// - following Spotify: follow.rs's position and follows tests, a cluster followed on purpose with a player playing
//   along, the radio's place moved on inside it, and driving again on our speaker;
// - the Web API's token as rspotify keeps it, expired 10 s early, and refreshed;
// - "not yet" while a song plays, on a clock of the test's own: the answer to the backend, and what the session's World is
//   told, song after song, paused, playing along, and past the longest it may last;
// - the stored credentials read and written as credentials.json, and the pause when nobody plays it aloud.
// The play history and the last session in their database, and the job's run: pcs_test.c.
#include "check.h"
#include "follow.h"
#include "web_session.h"
#include "last_session.h"
#include "not_yet.h"
#include "platform.h"
#include "play_report.h"
#include "session_app.h"
#include "session_shown.h"

#include <house_backend.h>

#include <string.h>

static struct allocator *heap;

// --- The last session's edits and its resume, without the house

static void test_last_session(void) {
    struct buf a;
    buf_init(&a, heap);
    struct spt_rec_saved_track tracks[2] = {{.id = STR("0000000000000000000001")}, {.id = STR("0000000000000000000002")}};
    struct spt_rec_saved_radio radio = {.uri = STR("spotify:track:0000000000000000000001"), .kind = STR("track")};
    radio.tracks.items = tracks;
    radio.tracks.len = 2;
    const str radio_uris[] = {STR("spotify:track:0000000000000000000001"), STR("spotify:track:0000000000000000000002")};
    struct spt_rec_last_session s = {.continue_mode = STR("SongRadio"), .radio = &radio};

    // A playback of the radio's tracks keeps its page and the continue mode; one of others' drops the page.
    CHECK(spt_last_session_edit_start(&s, &(struct spt_last_start){.is_tracks = true, .uris = radio_uris,
                                                                   .uri_count = 2}));
    CHECK(s.radio == &radio && str_eq(s.continue_mode, STR("SongRadio")) && s.uris.len == 2 && !s.has_context_uri);
    // A song of the session's is recorded; one that isn't (what Spotify loads by itself) is not.
    struct spt_last_place place = {.current_uri = radio_uris[1], .progress_ms = 5000, .state = spt_rec_session_paused};
    CHECK(spt_last_session_edit_place(&s, true, &place));
    CHECK(!spt_last_session_edit_place(&s, true, &place)); // nothing changed
    place.current_uri = STR("spotify:track:0000000000000000000009");
    CHECK(!spt_last_session_edit_place(&s, true, &place));
    CHECK(!spt_last_session_edit_place(&(struct spt_rec_last_session){}, false, &place)); // no session yet
    // Resumed: the tracks, at the song and place recorded, paused.
    struct librespot_load_request load;
    bool then_next = true;
    CHECK(spt_last_session_resume(&s, &load, &then_next));
    CHECK(load.is_tracks && load.track_count == 2 && str_eq(load.tracks[1], radio_uris[1]));
    CHECK(str_eq(load.playing_track.text, radio_uris[1]) && load.seek_to == 5000 && !load.start_playing && !then_next);
    // What the history says of its second song: the radio, the song's place in it, the continue mode; no context.
    struct spt_history_describe d = {};
    CHECK(spt_last_session_holds(&s, radio_uris[1]));
    spt_last_session_describe(&s, radio_uris[1], &d);
    CHECK(d.has_radio && str_eq(d.radio_uri, radio.uri) && str_eq(d.radio_kind, STR("track")));
    CHECK(d.has_radio_position && d.radio_position == 1 && d.context_uri.len == 0);
    CHECK(d.has_continue_mode && str_eq(d.continue_mode, STR("song radio")));
    CHECK(str_eq(spt_last_continue_label(STR("")), STR("playlist radio")));
    // A playlist started: the radio's page goes, the mode stays.
    CHECK(spt_last_session_edit_start(&s, &(struct spt_last_start){.context_uri = STR("spotify:album:1")}));
    CHECK(s.radio == nullptr && s.has_context_uri && s.uris.len == 0 && str_eq(s.continue_mode, STR("SongRadio")));
    CHECK(spt_last_session_resume(&s, &load, &then_next) && load.playing_track.by == librespot_playing_track_none);
    CHECK(load.start_playing && !load.is_tracks); // a playback started plays
    d = (struct spt_history_describe){};
    spt_last_session_describe(&s, STR("spotify:track:0000000000000000000009"), &d);
    CHECK(str_eq(d.context_uri, STR("spotify:album:1")) && !d.has_radio);
    // Nothing to resume from an empty one.
    CHECK(!spt_last_session_resume(&(struct spt_rec_last_session){}, &load, &then_next));

    // The events that say where it is, and those that don't.
    struct librespot_player_event e = {.kind = librespot_player_seeked, .position_ms = 42};
    e.track_id.kind = librespot_uri_track;
    CHECK(spt_last_place_of(&e, spt_rec_session_playing, &a, &place));
    CHECK(place.state == spt_rec_session_playing && place.progress_ms == 42 && str_eq(place.current_uri, buf_str(&a)));
    CHECK(spt_last_place_later(&place, 1000).progress_ms == 1042); // it plays on
    place.state = spt_rec_session_paused;
    CHECK(spt_last_place_later(&place, 1000).progress_ms == 42);
    // A PC that wakes after another was given the session has no say; one handing it over, or with none yet, does.
    CHECK(spt_last_place_gone(STR("upstairspc"), STR("nelsonpc")));
    CHECK(!spt_last_place_gone(STR("nelsonpc"), STR("nelsonpc")) && !spt_last_place_gone(STR("nelsonpc"), STR("")));
    e.kind = librespot_player_loading;
    CHECK(!spt_last_place_of(&e, spt_rec_session_playing, &a, &place));
    buf_drop(&a);
}

// --- Drive and follow (follow.rs's tests, and the play-along steps)

// A remote as follow.rs's tests make it: a device that last said it plays track_uri.
static void last_remote(struct spt_remote *r, struct buf *track, const char *uri, int64_t position_ms, int64_t at_ms,
                        bool is_playing, const struct spt_follow_report *reported) {
    buf_clear(track);
    buf_put(track, str_from(uri));
    *r = (struct spt_remote){.track_uri = *track,
                             .position_ms = position_ms,
                             .at_ms = at_ms,
                             .is_playing = is_playing,
                             .reported_position_ms = reported->position_ms,
                             .reported_at = reported->at};
}

static void test_follow(void) {
    struct buf track;
    buf_init(&track, heap);
    struct spt_remote was;
    // a recent report counts from its moment
    CHECK(spt_follow_position(nullptr, STR("a"), &(struct spt_follow_report){10000, 1000, 300000}, true, 4000) == 13000);
    CHECK(spt_follow_position(nullptr, STR("a"), &(struct spt_follow_report){10000, 1000, 300000}, false, 4000) == 10000);
    // a report with a stale moment counts from its arrival: a new song, its moment minutes old
    struct spt_follow_report stale = {0, 1000, 300000};
    last_remote(&was, &track, "a", 120000, 50000, true, &stale);
    CHECK(spt_follow_position(&was, STR("b"), &stale, true, 600000) == 0);
    // a resume at 2:16 with the same stale moment
    struct spt_follow_report resumed = {136000, 1000, 300000};
    last_remote(&was, &track, "b", 136000, 50000, false, &resumed);
    CHECK(spt_follow_position(&was, STR("b"), &resumed, true, 600000) == 136000);
    // an update without a new report leaves the count running
    struct spt_follow_report reported = {30000, 1000, 300000};
    last_remote(&was, &track, "a", 30000, 50000, true, &reported);
    CHECK(spt_follow_position(&was, STR("a"), &reported, true, 60000) == 40000);
    last_remote(&was, &track, "a", 30000, 50000, false, &reported);
    CHECK(spt_follow_position(&was, STR("a"), &reported, false, 60000) == 30000);
    // a position never runs past the song's end
    struct spt_follow_report late = {290000, 1000, 300000};
    last_remote(&was, &track, "a", 295000, 50000, true, &late);
    CHECK(spt_follow_position(&was, STR("a"), &late, true, 80000) == 300000);
    // another device, even playing, doesn't dislodge the radio; `F` follows it; Spotify's leftover changes nothing
    CHECK(!spt_follows(false, spt_seen_elsewhere));
    CHECK(spt_follows(true, spt_seen_elsewhere));
    CHECK(spt_follows(false, spt_seen_other_on_our_speaker));
    CHECK(!spt_follows(true, spt_seen_radio));
    CHECK(!spt_follows(false, spt_seen_leftover_on_our_speaker));
    CHECK(spt_follows(true, spt_seen_leftover_on_our_speaker));
    buf_drop(&track);

    // The cluster as the session sees it: a phone plays elsewhere, not followed; `F`; then the phone plays inside
    // the radio's playlist, which moves the radio's place on; then the radio plays on our speaker, driving again.
    struct spt_follow f;
    spt_follow_init(&f, heap);
    struct spt_along a;
    spt_along_init(&a, heap);
    const struct spt_rec_last_session saved = {.has_context_uri = true, .context_uri = STR("spotify:playlist:radio")};
    struct librespot_cluster_view phone = {.has_device = true,
                                           .device_name = STR("Pixel 6"),
                                           .volume = 65535,
                                           .context_uri = STR("spotify:album:else"),
                                           .track_uri = STR("spotify:track:one"),
                                           .timestamp = 100000,
                                           .position_as_of_timestamp = 5000,
                                           .duration = 200000,
                                           .is_playing = true};
    struct spt_last_place place;
    struct spt_along_do d;
    CHECK(!spt_follow_handle(&f, &phone, STR("Home"), &saved, 101000, &place) && !f.following);
    CHECK(f.has_remote && f.remote.position_ms == 6000 && f.remote.volume == 100);
    spt_along_step(&a, &f, STR("Home"), 101000, &d);
    CHECK(!d.load && !d.stop && !a.active); // not following: nothing plays along
    spt_follow_start(&f);
    spt_along_step(&a, &f, STR("Home"), 102000, &d);
    CHECK(d.load && str_eq(d.track_uri, STR("spotify:track:one")) && d.position_ms == 7000 && d.play && a.active);
    spt_along_step(&a, &f, STR("Home"), 103000, &d);
    CHECK(!d.load && !d.seek && !d.play && !d.pause); // in step
    // the phone pauses: the update's new report says where; the one playing along pauses and seeks if it drifted
    phone.is_playing = false;
    phone.position_as_of_timestamp = 20000;
    phone.timestamp = 110000;
    CHECK(!spt_follow_handle(&f, &phone, STR("Home"), &saved, 110000, &place) && f.following);
    spt_along_step(&a, &f, STR("Home"), 110000, &d);
    CHECK(d.pause && d.seek && d.position_ms == 20000 && !d.load);
    // inside the radio's playlist now, still followed: the radio's place moves on with it
    phone.context_uri = STR("spotify:playlist:radio");
    phone.track_uri = STR("spotify:track:two");
    phone.position_as_of_timestamp = 0;
    phone.timestamp = 120000;
    phone.is_playing = true;
    CHECK(spt_follow_handle(&f, &phone, STR("Home"), &saved, 121000, &place));
    CHECK(str_eq(place.current_uri, STR("spotify:track:two")) && place.progress_ms == 1000 &&
          place.state == spt_rec_session_playing);
    spt_along_step(&a, &f, STR("Home"), 121000, &d);
    CHECK(d.load && str_eq(d.track_uri, STR("spotify:track:two")) && d.position_ms == 1000);
    // the radio plays on our own speaker: the session drives, and the one playing along stops
    struct librespot_cluster_view ours = phone;
    ours.device_name = STR("Home");
    CHECK(!spt_follow_handle(&f, &ours, STR("Home"), &saved, 130000, &place) && !f.following);
    spt_along_step(&a, &f, STR("Home"), 130000, &d);
    CHECK(d.stop && !a.active);
    // something else plays on our speaker (a Jam): followed, though nothing plays along with our own speaker
    ours.context_uri = STR("spotify:album:jam");
    CHECK(!spt_follow_handle(&f, &ours, STR("Home"), &saved, 131000, &place) && f.following);
    spt_along_step(&a, &f, STR("Home"), 131000, &d);
    CHECK(!d.load && !d.stop);
    spt_along_drop(&a);
    spt_follow_drop(&f);
}

// --- The Web API's token (web_session.c), made up: as rspotify keeps it, expired 10 s early, and refreshed

static void test_web_token(void) {
    struct spt_web_token t = {};
    struct error err;
    CHECK(decl_json_read(&spt_web_token_decl,
                         STR("{\"access_token\":\"made-up-old\",\"expires_in\":3600,"
                             "\"expires_at\":\"2026-12-20T10:00:00.123456Z\",\"refresh_token\":\"made-up-refresh\","
                             "\"scope\":\"user-read-playback-state user-modify-playback-state\"}"),
                         &t, heap, &err) == status_ok);
    CHECK(!spt_web_token_expired(&t, 1797760800123 - 10001));
    CHECK(spt_web_token_expired(&t, 1797760800123 - 10000));
    // Spotify's answer without a new refresh token or scopes: the old ones kept, the end counted from now
    CHECK(spt_web_token_refreshed(&t, STR("{\"access_token\":\"made-up-new\",\"token_type\":\"Bearer\",\"expires_in\":3600}"),
                                  1797760800000 - 3600000, heap, &err) == status_ok);
    CHECK(str_eq(buf_str(&t.access_token), STR("made-up-new")) && t.expires_in == 3600);
    CHECK(t.expires_at.some && str_eq(buf_str(&t.expires_at.value), STR("2026-12-20T10:00:00Z")));
    CHECK(t.refresh_token.some && str_eq(buf_str(&t.refresh_token.value), STR("made-up-refresh")));
    CHECK(str_eq(buf_str(&t.scope), STR("user-read-playback-state user-modify-playback-state")));
    // a new refresh token is kept; an answer without an access token changes nothing
    CHECK(spt_web_token_refreshed(&t, STR("{\"access_token\":\"made-up-third\",\"expires_in\":60,"
                                          "\"refresh_token\":\"made-up-refresh-2\"}"),
                                  1797760800000, heap, &err) == status_ok);
    CHECK(str_eq(buf_str(&t.refresh_token.value), STR("made-up-refresh-2")));
    // an answer that can't be read is said without what it held
    CHECK(spt_web_token_refreshed(&t, STR("{\"access_token\":\"x\",\"expires_in\":\"made-up-hunter2\"}"), 1797760800000,
                                  heap, &err) == status_failed);
    CHECK(str_find(error_text(&err), STR("hunter2")) == error_text(&err).len);
    CHECK(spt_web_token_refreshed(&t, STR("{\"error\":\"invalid_grant\"}"), 1797760800000, heap, &err) ==
          status_failed);
    CHECK(str_eq(buf_str(&t.access_token), STR("made-up-third")));
    // none kept: expired
    struct spt_web_token none = {};
    CHECK(spt_web_token_expired(&none, 0));
    decl_drop(&spt_web_token_decl, &t);
}

// --- The play report

struct sent {
    struct buf events[8];
    size_t count;
};

STATUS static enum status capture(void *ctx, str event, struct error *err) {
    (void)err;
    struct sent *s = ctx;
    if (s->count < 8) {
        buf_init(&s->events[s->count], heap);
        buf_put(&s->events[s->count], event);
        s->count++;
    }
    return status_ok;
}

static void sent_clear(struct sent *s) {
    for (size_t i = 0; i < s->count; i++) {
        buf_drop(&s->events[i]);
    }
    s->count = 0;
}

// Field i of a tab-separated event.
static str field(str event, size_t i) {
    size_t start = 0;
    for (size_t at = 0, n = 0; at <= event.len; at++) {
        if (at == event.len || event.ptr[at] == '\t') {
            if (n == i) {
                return (str){event.len == 0 ? event.ptr : &event.ptr[start], at - start};
            }
            n++;
            start = at + 1;
        }
    }
    return STR("");
}

static uint64_t clock_ms;
static uint64_t fake_now(void) {
    return clock_ms;
}
static int64_t fake_unix(void) {
    return 1766000000000 + (int64_t)clock_ms;
}

static struct librespot_player_event track_event(enum librespot_player_event_kind kind, uint8_t id) {
    struct librespot_player_event e = {.kind = kind, .track_id = {.kind = librespot_uri_track}};
    e.track_id.id[15] = id;
    return e;
}

static void test_play_report(void) {
    struct sent sent = {};
    struct spt_play_report r;
    spt_play_report_init(&r, heap, STR("dev0"), (struct spt_play_report_send){.ctx = &sent, .send = capture});
    r.now_ms = fake_now;
    r.unix_ms = fake_unix;
    clock_ms = 0;
    str context = STR("spotify:playlist:37i9dQZF1DX0XUsuxWHRQd");

    // Played out: three events, the transition's fields as librespot-java's.
    struct librespot_audio_item item = {.track_id = {.kind = librespot_uri_track}, .duration_ms = 200000};
    item.track_id.id[15] = 1;
    struct librespot_player_event e = {.kind = librespot_player_track_changed, .audio_item = &item};
    spt_play_report_handle(&r, &e, context); // not listening yet: nothing
    e = track_event(librespot_player_playing, 1);
    spt_play_report_handle(&r, &e, context);
    e = (struct librespot_player_event){.kind = librespot_player_track_changed, .audio_item = &item};
    spt_play_report_handle(&r, &e, context);
    clock_ms = 50000;
    e = track_event(librespot_player_paused, 1);
    spt_play_report_handle(&r, &e, context);
    clock_ms = 60000;
    e = track_event(librespot_player_playing, 1);
    spt_play_report_handle(&r, &e, context);
    clock_ms = 210000;
    e = track_event(librespot_player_end_of_track, 1);
    spt_play_report_handle(&r, &e, context);
    CHECK(sent.count == 3);
    str session = field(buf_str(&sent.events[0]), 2);
    CHECK(str_eq(field(buf_str(&sent.events[0]), 0), STR("557")));
    CHECK(session.len == 32);
    CHECK(str_eq(field(buf_str(&sent.events[0]), 3), context));
    CHECK(str_eq(field(buf_str(&sent.events[0]), 8), STR("context://spotify:playlist:37i9dQZF1DX0XUsuxWHRQd")));
    CHECK(str_eq(field(buf_str(&sent.events[1]), 0), STR("558")));
    CHECK(str_eq(field(buf_str(&sent.events[1]), 3), session));
    str t = buf_str(&sent.events[2]);
    CHECK(str_eq(field(t, 0), STR("12")) && str_eq(field(t, 1), STR("38")));
    CHECK(str_eq(field(t, 2), STR("1")));    // the sequence
    CHECK(str_eq(field(t, 3), STR("dev0"))); // the device
    CHECK(str_eq(field(t, 4), field(buf_str(&sent.events[1]), 2))); // the playback id
    CHECK(str_eq(field(t, 9), STR("trackdone")));
    CHECK(str_eq(field(t, 12), STR("200000")) && str_eq(field(t, 13), STR("200000"))); // played: 50 s + 150 s
    CHECK(str_eq(field(t, 14), STR("200000")));                                        // its duration
    CHECK(str_eq(field(t, 34), context));
    CHECK(str_eq(field(t, 36), STR("00000000000000000000000000000001"))); // the gid
    CHECK(str_eq(field(t, 39), STR("1766000000000")));                  // started at
    CHECK(str_eq(field(t, 45), STR("trackdone")));
    CHECK(str_eq(field(t, 47), STR("dev0")));
    CHECK(str_eq(field(t, 49), STR("none")) && str_eq(field(t, 50), STR("")));
    sent_clear(&sent);

    // Skipped after 40 s (the next one plays): reported fwdbtn. Then stopped after 10 s: not reported.
    e = track_event(librespot_player_playing, 2);
    spt_play_report_handle(&r, &e, context);
    clock_ms += 40000;
    e = track_event(librespot_player_playing, 3);
    spt_play_report_handle(&r, &e, context);
    CHECK(sent.count == 3);
    CHECK(str_eq(field(buf_str(&sent.events[2]), 9), STR("fwdbtn")));
    CHECK(str_eq(field(buf_str(&sent.events[2]), 2), STR("2")));
    sent_clear(&sent);
    clock_ms += 10000;
    e = track_event(librespot_player_stopped, 3);
    spt_play_report_handle(&r, &e, context);
    CHECK(sent.count == 0);

    // An episode played out: never reported.
    e = (struct librespot_player_event){.kind = librespot_player_playing, .track_id = {.kind = librespot_uri_episode}};
    spt_play_report_handle(&r, &e, context);
    clock_ms += 60000;
    e.kind = librespot_player_end_of_track;
    spt_play_report_handle(&r, &e, context);
    CHECK(sent.count == 0);
    spt_play_report_drop(&r);
}

// --- Not yet, while a song plays

static void busy_said(void *ctx, str what) {
    CHECK(str_eq(what, STR("a song")));
    ++*(int *)ctx;
}

static void busy_done(void *ctx) {
    --*(int *)ctx;
}

static void not_yet_event(struct spt_not_yet *n, enum librespot_player_event_kind kind, uint64_t song, uint64_t now) {
    spt_not_yet_event(n, &(struct librespot_player_event){.kind = kind, .play_request_id = song}, now);
}

static void door_post(void *ctx, struct lang_envelope *e) {
    (void)ctx;
    lang_envelope_free(e);
}

static void test_not_yet(void) {
    struct lang_door *d = lang_door_new(heap, door_post, nullptr);
    struct lang_world *w = nullptr;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(heap, d, nullptr, &w, &werr) == status_ok);
    int busy = 0;
    lang_world_on_busy(w, &(struct lang_world_busy_calls){.busy = busy_said, .done = busy_done, .ctx = &busy});
    struct spt_not_yet n;
    spt_not_yet_init(&n, w);
    CHECK(spt_not_yet_may_end(&n, 500) && spt_not_yet_tell(&n, 1000) == retry_no_limit && busy == 0);
    // A song of three minutes, from 1 s on: asked for at 60 s, not yet; nor as it seeks.
    not_yet_event(&n, librespot_player_loading, 1, 1000);
    not_yet_event(&n, librespot_player_playing, 1, 1200);
    CHECK(spt_not_yet_tell(&n, 1200) == 4000 && busy == 0); // a release may still take over
    CHECK(spt_not_yet_tell(&n, 4000) == 1000 + HOUSE_JOB_NOT_YET_MS && busy == 1);
    not_yet_event(&n, librespot_player_seeked, 1, 70000);
    CHECK(!spt_not_yet_may_end(&n, 60000) && spt_not_yet_tell(&n, 70000) != retry_no_limit && busy == 1);
    // It is over, and the next begins at once: that answers the ask, and leaves a release its moment; not a later ask.
    not_yet_event(&n, librespot_player_end_of_track, 1, 181000);
    CHECK(spt_not_yet_may_end(&n, 60000));
    not_yet_event(&n, librespot_player_playing, 2, 181010);
    CHECK(spt_not_yet_may_end(&n, 60000) && !spt_not_yet_may_end(&n, 182000));
    CHECK(spt_not_yet_tell(&n, 181010) == 184010 && busy == 0);
    (void)spt_not_yet_tell(&n, 184010);
    CHECK(busy == 1);
    // Skipped: another song's id, with no end of the one before.
    not_yet_event(&n, librespot_player_playing, 3, 200000);
    CHECK(spt_not_yet_may_end(&n, 190000) && spt_not_yet_tell(&n, 200000) == 203000 && busy == 0);
    // Paused: at once, and for as long as it is.
    (void)spt_not_yet_tell(&n, 203000);
    CHECK(busy == 1 && !spt_not_yet_may_end(&n, 201000));
    not_yet_event(&n, librespot_player_paused, 3, 210000);
    CHECK(spt_not_yet_may_end(&n, 209000) && spt_not_yet_may_end(&n, 300000));
    CHECK(spt_not_yet_tell(&n, 210000) == retry_no_limit && busy == 0);
    // Playing along with a followed device: its songs count as the session's own.
    spt_not_yet_along_loads(&n, true, 300000);
    (void)spt_not_yet_tell(&n, 303000);
    CHECK(busy == 1 && !spt_not_yet_may_end(&n, 301000));
    spt_not_yet_along_loads(&n, true, 400000);
    CHECK(spt_not_yet_may_end(&n, 301000) && spt_not_yet_tell(&n, 400000) == 403000 && busy == 0);
    spt_not_yet_along(&n, false, 401000);
    CHECK(spt_not_yet_may_end(&n, 402000));
    // An hour's mix: a restart takes it once HOUSE_JOB_NOT_YET_MS of it have played (the backend's own ask, ix/house's).
    not_yet_event(&n, librespot_player_playing, 4, 500000);
    (void)spt_not_yet_tell(&n, 503000);
    CHECK(busy == 1);
    CHECK(spt_not_yet_tell(&n, 500000 + HOUSE_JOB_NOT_YET_MS) == retry_no_limit && busy == 0);
    // The session stops in the middle of one.
    not_yet_event(&n, librespot_player_playing, 5, 2000000);
    (void)spt_not_yet_tell(&n, 2004000);
    CHECK(busy == 1);
    spt_not_yet_over(&n, 2005000);
    CHECK(spt_not_yet_tell(&n, 2005000) == retry_no_limit && busy == 0);
    lang_world_free(w);
    lang_door_free(d);
}

// --- The stored credentials, and the pause when nobody plays it aloud

static void test_credentials_and_unheard(void) {
    struct librespot_credentials c;
    librespot_credentials_init(&c, heap);
    struct error err;
    // made up: "made-up" in base64
    CHECK(spt_credentials_read(STR("{\"username\":\"someone\",\"auth_type\":1,\"auth_data\":\"bWFkZS11cA==\"}"), &c,
                               &err) == status_ok);
    CHECK(str_eq(buf_str(&c.username), STR("someone")) && c.auth_type == 1);
    CHECK(str_eq(buf_str(&c.auth_data), STR("made-up")));
    struct buf json;
    buf_init(&json, heap);
    spt_credentials_write(&c, &json);
    CHECK(str_eq(buf_str(&json), STR("{\"username\":\"someone\",\"auth_type\":1,\"auth_data\":\"bWFkZS11cA==\"}")));
    buf_drop(&json);
    CHECK(spt_credentials_read(STR("{\"username\":\"someone\",\"auth_type\":1,\"auth_data\":\"*\"}"), &c, &err) ==
          status_failed);
    CHECK(spt_credentials_read(STR("{\"username\":\"someone\"}"), &c, &err) == status_failed);
    librespot_credentials_drop(&c);

    CHECK(spt_session_unheard(true, true, 0));
    CHECK(!spt_session_unheard(true, false, 0)); // nobody has said yet
    CHECK(!spt_session_unheard(true, true, 1));
    CHECK(!spt_session_unheard(false, true, 0));
    bool quiet = true;
    struct librespot_player_event e = {.kind = librespot_player_loading};
    CHECK(spt_session_quiet_of(&e, &quiet) && !quiet);
    e.kind = librespot_player_paused;
    CHECK(spt_session_quiet_of(&e, &quiet) && quiet);
    e.kind = librespot_player_seeked;
    CHECK(!spt_session_quiet_of(&e, &quiet));

    // The song after the one playing can't be played: the one playing plays on, and he is told which.
    struct spt_shown shown = {.is_playing = true};
    buf_init(&shown.track_uri, heap);
    struct librespot_audio_item item = {.name = STR("Made Up")};
    e = (struct librespot_player_event){.kind = librespot_player_unavailable, .audio_item = &item};
    CHECK(!spt_session_quiet_of(&e, &quiet));
    CHECK(!spt_shown_told(&shown, &e, 1) && shown.is_playing);
    struct buf said;
    buf_init(&said, heap);
    spt_unplayed_text(&e, &said);
    CHECK(str_eq(buf_str(&said), STR("\"Made Up\" can't be played now, so it is skipped")));
    buf_drop(&said);
    e.track = true;
    CHECK(spt_session_quiet_of(&e, &quiet) && quiet);
    CHECK(spt_shown_told(&shown, &e, 1) && !shown.is_playing);
    buf_drop(&shown.track_uri);
}

int main(void) {
    heap = alloc_heap();
    test_credentials_and_unheard();
    test_play_report();
    test_last_session();
    test_follow();
    test_web_token();
    test_not_yet();
    return check_end("session_app_test");
}

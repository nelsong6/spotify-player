// The session app (session_app.c, play_report.c, history.c, last_session.c; SES-1020's P12 and P12b), without
// Spotify:
// - the lease on the house's own simulation, three members: the session starts where the house places it, a move
//   asked while a song plays waits for the quiet moment (a pause, then a song's end), the lease then moves and the
//   session starts on the other member, which resumes from the last session's record as the one before left it
//   (the same song and place, paused; then on to the next song, playing); a holder that loses the majority stops
//   at once;
// - the last session's edits and resume: a radio's page kept for its own tracks, a song that isn't the session's
//   not recorded, the load asked for;
// - the play report's events, field for field, for a song played out, a skip past 30 s, a skip before it (none),
//   and an episode (none);
// - the play history as records on the house's real host (a folder of its own): a play put as it starts with what
//   the item loaded said, its progress at a pause, ended finished, the next one skipped, and the one left playing
//   marked cut_off by the next session, numbered on;
// - following Spotify: follow.rs's position and follows tests, a cluster followed on purpose with a player playing
//   along, the radio's place moved on inside it, and driving again on our speaker;
// - the next radio once the playback ran out (radio_next.c), what Spotify says made up: none when the mode is Stop or
//   something plays; else seeded by a song of the playlist, or by the song that ended, recorded and loaded; and a
//   PC's window that takes it in from the record, its page moved on from the radio before;
// - the Web API's token as rspotify keeps it, expired 10 s early, and refreshed;
// - the stored credentials read and written as credentials.json, and the pause when nobody plays it aloud.
#include "check.h"
#include "client.h"
#include "follow.h"
#include "web_session.h"
#include "history.h"
#include "house.h"
#include "house_pc.h"
#include "last_session.h"
#include "platform.h"
#include "play_report.h"
#include "radio_next.h"
#include "session_app.h"

#include <string.h>

static struct allocator *heap;

// --- A house of three on the simulation

struct sim_house {
    struct house_sim *sim;
    struct house_raft_options options;
    struct house_node *nodes[3];
};

static void *sim_start(void *ctx, uint32_t id, struct house_io *io) {
    struct sim_house *h = ctx;
    struct house_raft_options o = h->options;
    o.id = id;
    h->nodes[id] = house_node_start(heap, io, &o);
    return h->nodes[id];
}

static void sim_receive(void *member, uint32_t from, str bytes) {
    house_node_receive(member, from, bytes);
}

static void sim_ring(void *member) {
    house_node_ring(member);
}

static void sim_disk_done(void *member, uint64_t ticket) {
    house_node_disk_done(member, ticket);
}

static struct sim_house *sim_of;

static void sim_stop(void *member) {
    for (size_t i = 0; i < 3; i++) {
        if (sim_of->nodes[i] == member) {
            sim_of->nodes[i] = nullptr;
        }
    }
    house_node_stop(member);
}

static const struct house_member_ops sim_ops = {
    .start = sim_start, .receive = sim_receive, .ring = sim_ring, .disk_done = sim_disk_done, .stop = sim_stop};

// What each member's session app did, as its lease was told.
struct member_app {
    struct spt_session_lease lease;
    struct house_pc_lease_watch watch;
    uint32_t starts, stops, hands, releases;
};

static struct member_app apps[3];

static void act_done(struct member_app *m, struct house_node *node, enum spt_session_act act) {
    struct error err;
    switch (act) {
    case spt_session_act_none:
        return;
    case spt_session_act_start:
        m->starts++;
        return;
    case spt_session_act_stop:
        m->stops++;
        return;
    case spt_session_act_hand:
        m->hands++;
        CHECK(house_node_release(node, STR(SPT_SESSION_SERVICE), &err) == status_ok);
        return;
    case spt_session_act_release:
        m->releases++;
        CHECK(house_node_release(node, STR(SPT_SESSION_SERVICE), &err) == status_ok);
        return;
    }
}

static void member_told(void *ctx, struct house_node *node, str service, const struct house_pc_lease *now) {
    CHECK(str_eq(service, STR(SPT_SESSION_SERVICE)));
    struct member_app *m = ctx;
    act_done(m, node, spt_session_lease_told(&m->lease, now));
}

// Runs the simulation ms on, each member's lease looked at after every event.
static void sim_run(struct sim_house *h, uint64_t ms) {
    uint64_t end = house_sim_now(h->sim) + ms;
    while (house_sim_now(h->sim) < end && house_sim_step(h->sim)) {
        for (size_t i = 0; i < 3; i++) {
            if (h->nodes[i] != nullptr) {
                house_pc_lease_look(&apps[i].watch, h->nodes[i]);
            }
        }
    }
}

static void placed(void *ctx, const struct house_outcome *outcome) {
    *(enum house_result *)ctx = outcome->result;
}

static void place(struct sim_house *h, uint32_t prefer) {
    const uint32_t prefers[] = {prefer};
    const struct house_service s = {.name = STR(SPT_SESSION_SERVICE),
                                    .app = STR("spotify-player"),
                                    .prefer = prefers,
                                    .prefer_count = 1,
                                    .quiet = true};
    enum house_result result = 0;
    struct error err;
    CHECK(house_node_place(h->nodes[2], &s, placed, &result, &err) == status_ok);
    for (uint64_t end = house_sim_now(h->sim) + 30000; result == 0 && house_sim_now(h->sim) < end;) {
        sim_run(h, 10);
    }
    CHECK(result == HOUSE_DONE);
}

static bool holds(struct sim_house *h, uint32_t id) {
    uint64_t until;
    return h->nodes[id] != nullptr && house_node_holds(h->nodes[id], STR(SPT_SESSION_SERVICE), &until);
}

// What the house decided for a change or a declaration asked on a member.
struct asked {
    bool done;
    enum house_result result;
};

static void asked_done(void *ctx, const struct house_outcome *outcome) {
    struct asked *a = ctx;
    a->done = true;
    a->result = outcome->result;
}

static void wait_asked(struct sim_house *h, const struct asked *a) {
    for (uint64_t end = house_sim_now(h->sim) + 30000; !a->done && house_sim_now(h->sim) < end;) {
        sim_run(h, 10);
    }
    CHECK(a->done && a->result == HOUSE_DONE);
}

// A member records the last session as its session app does through the real host (last_session.c's
// spt_last_session_record_*): the record read on its node, edited, and the change asked of the house and waited for.
static void record_on(struct sim_house *h, uint32_t id, const struct spt_last_start *start,
                      const struct spt_last_place *place) {
    struct spt_rec_last_session got;
    uint64_t version = 0;
    struct error err;
    CHECK(spt_rec_last_session_get_on(h->nodes[id], heap, STR(SPT_LAST_SESSION_KEY), &got, &version, &err) ==
          status_ok);
    struct spt_rec_last_session edited = got;
    const bool changed = start != nullptr ? spt_last_session_edit_start(&edited, start)
                                          : spt_last_session_edit_place(&edited, version != 0, place);
    CHECK(changed);
    struct spt_rec_records_change c;
    spt_rec_records_change_init(&c, heap);
    spt_rec_last_session_change_put(&c, STR(SPT_LAST_SESSION_KEY), &edited, version);
    struct asked a = {};
    CHECK(spt_rec_records_change_ask(h->nodes[id], &c, asked_done, &a, &err) == status_ok);
    wait_asked(h, &a);
    spt_rec_records_change_drop(&c);
    spt_rec_last_session_clear(heap, &got);
}

// The load the member that takes the lease asks Spirc for (session_app.c's app_resume), from its own node's record.
struct resumed {
    char uri[64];
    uint32_t seek_to;
    bool start_playing, then_next, is_tracks;
};

static struct resumed resume_on(struct sim_house *h, uint32_t id) {
    struct spt_rec_last_session got;
    uint64_t version = 0;
    struct error err;
    CHECK(spt_rec_last_session_get_on(h->nodes[id], heap, STR(SPT_LAST_SESSION_KEY), &got, &version, &err) ==
          status_ok);
    CHECK(version != 0);
    struct librespot_load_request load;
    struct resumed r = {};
    CHECK(spt_last_session_resume(&got, &load, &r.then_next));
    CHECK(load.playing_track.by == librespot_playing_track_uri && load.playing_track.text.len < sizeof r.uri);
    memcpy(r.uri, load.playing_track.text.ptr, load.playing_track.text.len);
    r.seek_to = load.seek_to;
    r.start_playing = load.start_playing;
    r.is_tracks = load.is_tracks;
    CHECK(!load.is_tracks && str_eq(load.context_uri, STR("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M")));
    spt_rec_last_session_clear(heap, &got);
    return r;
}

// The player's event, as the holder's events thread takes it: where it is, recorded on its node.
static void played_on(struct sim_house *h, uint32_t id, enum librespot_player_event_kind kind, uint8_t track,
                      uint32_t position_ms, enum spt_rec_session_state now) {
    struct librespot_player_event e = {.kind = kind, .position_ms = position_ms};
    e.track_id.kind = librespot_uri_track;
    e.track_id.id[0] = track;
    struct buf uri;
    buf_init(&uri, heap);
    struct spt_last_place place;
    CHECK(spt_last_place_of(&e, now, &uri, &place));
    record_on(h, id, nullptr, &place);
    buf_drop(&uri);
}

static str track_uri(uint8_t track, struct buf *out) {
    struct librespot_spotify_uri u = {.kind = librespot_uri_track};
    u.id[0] = track;
    buf_clear(out);
    librespot_spotify_uri_write(&u, out);
    return buf_str(out);
}

static void test_lease_moves_at_the_quiet_moment(void) {
    struct sim_house h = {};
    sim_of = &h;
    struct house_sim_config config;
    house_sim_config_default(&config, 7, 3);
    const uint32_t ids[] = {0, 1, 2};
    house_raft_options_default(&h.options, 0, ids, 3);
    h.options.lease_takeover = h.options.lease_stop + 1U;
    h.sim = house_sim_new(heap, &config, &sim_ops, &h);
    for (uint32_t i = 0; i < 3; i++) {
        apps[i] = (struct member_app){};
        apps[i].watch = (struct house_pc_lease_watch){.len = strlen(SPT_SESSION_SERVICE), .fn = member_told,
                                                      .ctx = &apps[i], .id = i + 1};
        memcpy(apps[i].watch.service, SPT_SESSION_SERVICE, strlen(SPT_SESSION_SERVICE));
        house_sim_start(h.sim, i);
    }
    sim_run(&h, 20000);
    // The session's record types, declared as each session app's start declares them (spt_history_declare).
    struct asked declared = {};
    struct error err;
    CHECK(spt_rec_records_declare_on(h.nodes[0], asked_done, &declared, &err) == status_ok);
    wait_asked(&h, &declared);
    struct buf want;
    buf_init(&want, heap);

    // Placed preferring member 0: its session starts there, and nowhere else.
    place(&h, 0);
    sim_run(&h, 20000);
    CHECK(holds(&h, 0));
    CHECK(apps[0].starts == 1 && apps[0].lease.running);
    CHECK(apps[1].starts == 0 && apps[2].starts == 0);

    // A playlist is started on it, and its first song plays: member 0 records both.
    record_on(&h, 0,
              &(struct spt_last_start){.context_uri = STR("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M")}, nullptr);
    played_on(&h, 0, librespot_player_playing, 1, 0, spt_rec_session_paused);
    CHECK(spt_session_lease_quiet(&apps[0].lease, false) == spt_session_act_none);

    // The house now prefers member 1: asked to hand over, member 0 plays on.
    place(&h, 1);
    sim_run(&h, 10000);
    CHECK(apps[0].lease.handing);
    CHECK(apps[0].lease.running);
    CHECK(holds(&h, 0));
    CHECK(apps[1].starts == 0);
    // A seek isn't quiet; a pause is: where it paused is recorded first, then it hands over.
    played_on(&h, 0, librespot_player_seeked, 1, 60000, spt_rec_session_playing);
    played_on(&h, 0, librespot_player_paused, 1, 61234, spt_rec_session_playing);
    struct librespot_player_event paused = {.kind = librespot_player_paused};
    bool quiet = false;
    CHECK(spt_session_quiet_of(&paused, &quiet) && quiet);
    act_done(&apps[0], h.nodes[0], spt_session_lease_quiet(&apps[0].lease, quiet));
    CHECK(apps[0].hands == 1);
    CHECK(!apps[0].lease.running);
    CHECK(!holds(&h, 0)); // stopped at once
    sim_run(&h, 20000);
    CHECK(holds(&h, 1));
    CHECK(apps[1].starts == 1 && apps[1].lease.running);
    CHECK(apps[0].starts == 1); // not started again
    // Member 1 resumes from its own copy of the record: the same song, where it paused, paused.
    struct resumed r = resume_on(&h, 1);
    CHECK(str_eq(str_from(r.uri), track_uri(1, &want)));
    CHECK(r.seek_to == 61234 && !r.start_playing && !r.then_next);

    // Played on there, then moved again preferring member 2: its song plays out, and the move waits for that.
    played_on(&h, 1, librespot_player_playing, 1, 61234, spt_rec_session_paused);
    CHECK(spt_session_lease_quiet(&apps[1].lease, false) == spt_session_act_none);
    place(&h, 2);
    sim_run(&h, 10000);
    CHECK(apps[1].lease.handing && apps[1].lease.running && holds(&h, 1));
    played_on(&h, 1, librespot_player_end_of_track, 1, 0, spt_rec_session_playing);
    struct librespot_player_event end = {.kind = librespot_player_end_of_track};
    CHECK(spt_session_quiet_of(&end, &quiet) && quiet);
    act_done(&apps[1], h.nodes[1], spt_session_lease_quiet(&apps[1].lease, quiet));
    CHECK(apps[1].hands == 1 && !apps[1].lease.running && !holds(&h, 1));
    sim_run(&h, 20000);
    CHECK(holds(&h, 2));
    // On the simulation's network (a message in a hundred dropped) the house may give member 2 the lease and take it
    // back a few times before it keeps it: each loss stops its session at once, and each start resumes from the record.
    CHECK(apps[2].starts >= 1 && apps[2].starts == apps[2].stops + 1 && apps[2].lease.running);
    const uint32_t stops = apps[2].stops;
    CHECK(apps[0].starts == 1 && apps[1].starts == 1);
    // Member 2 goes on playing: the song after the one that played out.
    r = resume_on(&h, 2);
    CHECK(str_eq(str_from(r.uri), track_uri(1, &want)));
    CHECK(r.seek_to == 0 && r.start_playing && r.then_next);

    // Member 2 loses the majority (0 and 1 gone): it stops at once, without a quiet moment.
    CHECK(spt_session_lease_quiet(&apps[2].lease, false) == spt_session_act_none);
    house_sim_crash(h.sim, 0);
    house_sim_crash(h.sim, 1);
    sim_run(&h, 20000);
    CHECK(!holds(&h, 2));
    CHECK(apps[2].stops == stops + 1 && !apps[2].lease.running);

    buf_drop(&want);
    house_sim_drop(h.sim);
    sim_of = nullptr;
}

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

// --- The play history, on the house's real host

struct one_house {
    struct buf dir;
    struct house_host *host;
};

static void one_house_start(struct one_house *h) {
    struct buf temp;
    buf_init(&temp, heap);
    platform_temp_dir(&temp);
    buf_init(&h->dir, heap);
    struct buf leaf;
    buf_init(&leaf, heap);
    buf_format(&leaf, "spt-session-history-%u", (unsigned)platform_process_id());
    platform_path_join(&h->dir, buf_str(&temp), buf_str(&leaf));
    buf_drop(&leaf);
    buf_drop(&temp);
    struct error err;
    (void)platform_dir_remove_all(buf_str(&h->dir), &err);
    struct house_host_options o = {.dir = buf_str(&h->dir)};
    static const uint32_t one[] = {0};
    house_raft_options_default(&o.raft, 0, one, 1);
    o.raft.heartbeat = 10;
    o.raft.election_min = 20;
    o.raft.election_max = 40;
    h->host = nullptr;
    CHECK(house_host_start(heap, &o, &h->host, &err) == status_ok);
}

static void one_house_end(struct one_house *h) {
    house_host_stop(h->host);
    struct error err;
    (void)platform_dir_remove_all(buf_str(&h->dir), &err);
    buf_drop(&h->dir);
}

static void get_play(struct house_host *host, str key, struct spt_rec_play *out, uint64_t *version) {
    struct error err;
    *out = (struct spt_rec_play){};
    CHECK(spt_rec_play_get(host, heap, key, out, version, &err) == status_ok);
}

static void test_history_as_records(void) {
    struct one_house h;
    one_house_start(&h);
    struct error err;
    CHECK(spt_history_declare(h.host, &err) == status_ok);

    struct spt_history hist;
    spt_history_init(&hist, heap, h.host, STR("ix 2026-12-20"));
    hist.now_ms = fake_now;
    hist.unix_ms = fake_unix;
    clock_ms = 0;
    const str heard[] = {STR("nelsonpc"), STR("upstairspc")};
    const struct spt_history_describe d = {.context_uri = STR("spotify:album:2up3OPMp9Tb4dAKM2erWXQ"),
                                           .heard_by = heard,
                                           .heard_count = 2,
                                           .has_continue_mode = true,
                                           .continue_mode = STR("playlist radio")};

    struct librespot_artist_with_role artist = {.name = STR("Ola")};
    artist.id[15] = 9;
    str album_artists[] = {STR("Ola"), STR("Kari")};
    struct librespot_audio_item item = {.track_id = {.kind = librespot_uri_track},
                                        .name = STR("Wild"),
                                        .duration_ms = 180000,
                                        .is_explicit = true,
                                        .kind = librespot_audio_item_track,
                                        .artists = &artist,
                                        .artist_count = 1,
                                        .album = STR("Rain"),
                                        .album_artists = album_artists,
                                        .album_artist_count = 2,
                                        .popularity = 61};
    item.track_id.id[15] = 1;
    struct librespot_player_event e = {.kind = librespot_player_track_changed, .audio_item = &item};
    spt_history_handle(&hist, &e, &d);
    e = track_event(librespot_player_playing, 1);
    e.position_ms = 1500;
    spt_history_handle(&hist, &e, &d);

    struct spt_rec_play p;
    uint64_t v = 0;
    get_play(h.host, STR("000000000001"), &p, &v);
    CHECK(v != 0);
    CHECK(p.started_at_ms == 1766000000000 && p.start_position_ms == 1500 && p.played_ms == 0);
    CHECK(!p.has_end_reason && !p.has_ended_at_ms);
    CHECK(str_eq(p.track_uri, STR("spotify:track:0000000000000000000001")));
    CHECK(p.has_name && str_eq(p.name, STR("Wild")));
    CHECK(p.artists.len == 1 && str_eq(p.artists.items[0].name, STR("Ola")) &&
          str_eq(p.artists.items[0].uri, STR("spotify:artist:0000000000000000000009")));
    CHECK(p.has_album && str_eq(p.album, STR("Rain")));
    CHECK(p.album_artists.len == 2 && str_eq(p.album_artists.items[1], STR("Kari")));
    CHECK(p.has_duration_ms && p.duration_ms == 180000 && p.has_explicit && p.explicit);
    CHECK(p.has_popularity && p.popularity == 61);
    CHECK(p.has_context_uri && str_eq(p.context_uri, STR("spotify:album:2up3OPMp9Tb4dAKM2erWXQ")));
    CHECK(p.has_continue_mode && str_eq(p.continue_mode, STR("playlist radio")));
    CHECK(!p.has_radio_uri && !p.following);
    CHECK(p.heard_by.len == 2 && str_eq(p.heard_by.items[1], STR("upstairspc")));
    CHECK(p.has_release && str_eq(p.release, STR("ix 2026-12-20")));
    spt_rec_play_clear(heap, &p);

    // Paused after 30 s: its progress kept. Resumed, played out at 3 minutes.
    clock_ms = 30000;
    e = track_event(librespot_player_paused, 1);
    spt_history_handle(&hist, &e, &d);
    get_play(h.host, STR("000000000001"), &p, &v);
    CHECK(p.played_ms == 30000 && !p.has_end_reason);
    spt_rec_play_clear(heap, &p);
    clock_ms = 40000;
    e = track_event(librespot_player_playing, 1);
    spt_history_handle(&hist, &e, &d);
    clock_ms = 190000;
    e = track_event(librespot_player_end_of_track, 1);
    spt_history_handle(&hist, &e, &d);
    get_play(h.host, STR("000000000001"), &p, &v);
    CHECK(p.played_ms == 180000 && p.has_end_reason && str_eq(p.end_reason, STR("finished")));
    CHECK(p.has_ended_at_ms && p.ended_at_ms == 1766000190000);
    spt_rec_play_clear(heap, &p);

    // The next song, with no item loaded for it: skipped for a third after 5 s. The third is left playing.
    e = track_event(librespot_player_playing, 2);
    spt_history_handle(&hist, &e, &d);
    clock_ms += 5000;
    e = track_event(librespot_player_playing, 3);
    spt_history_handle(&hist, &e, &d);
    get_play(h.host, STR("000000000002"), &p, &v);
    CHECK(p.has_end_reason && str_eq(p.end_reason, STR("skipped")) && p.played_ms == 5000);
    CHECK(!p.has_name && p.artists.len == 0);
    spt_rec_play_clear(heap, &p);
    spt_history_drop(&hist); // the session ends without a stop: the third is cut off

    // The next session (another PC's, say): the play left playing is marked cut_off, and its plays numbered on.
    spt_history_init(&hist, heap, h.host, STR(""));
    hist.now_ms = fake_now;
    hist.unix_ms = fake_unix;
    e = track_event(librespot_player_playing, 4);
    spt_history_handle(&hist, &e, &d);
    get_play(h.host, STR("000000000003"), &p, &v);
    CHECK(p.has_end_reason && str_eq(p.end_reason, STR("cut_off")));
    spt_rec_play_clear(heap, &p);
    get_play(h.host, STR("000000000004"), &p, &v);
    CHECK(v != 0 && !p.has_end_reason && !p.has_release);
    CHECK(str_eq(p.track_uri, STR("spotify:track:0000000000000000000004")));
    spt_rec_play_clear(heap, &p);
    spt_history_stop(&hist);
    get_play(h.host, STR("000000000004"), &p, &v);
    CHECK(p.has_end_reason && str_eq(p.end_reason, STR("stopped")));
    spt_rec_play_clear(heap, &p);
    spt_history_drop(&hist);
    one_house_end(&h);
}

// --- The next radio

static struct {
    enum spt_next_now now;
    int loads, asked;
    bool no_radio;
    struct buf loaded; // the tracks' last characters, in order
} next;

static enum spt_next_now next_now(void *ctx) {
    (void)ctx;
    return next.now;
}

STATUS static enum status next_web(void *ctx, str endpoint, struct buf *out, struct error *err) {
    (void)ctx, (void)err;
    next.asked++;
    CHECK(str_starts_with(endpoint, STR("playlists/37i9dQZF1DXcBWIGoYBM5M/items?limit=1&offset=")));
    buf_put(out, STR("{\"total\":7,\"items\":[{\"added_at\":\"2026-12-20T10:00:00Z\",\"track\":{\"type\":\"track\","
                     "\"id\":\"0000000000000000000001\",\"name\":\"Song 1\",\"duration_ms\":1000,\"explicit\":false,"
                     "\"artists\":[{\"id\":\"0000000000000000000009\",\"name\":\"Ola\"}],"
                     "\"album\":{\"id\":\"0000000000000000000008\",\"name\":\"Rain\",\"artists\":[]}}}]}"));
    return status_ok;
}

// Song n by its id's last character; the fourth is the first one's other release, and the fifth has no details.
STATUS static enum status next_song(void *ctx, const struct librespot_spotify_uri *track, struct buf *out,
                                    struct error *err) {
    (void)ctx;
    const unsigned n = track->id[15];
    if (n == 5) {
        error_set(err, "made up: no such song");
        return status_failed;
    }
    buf_format(out,
               "{\"type\":\"track\",\"id\":\"000000000000000000000%u\",\"name\":\"Song %u\",\"duration_ms\":1000,"
               "\"explicit\":true,\"artists\":[{\"id\":\"0000000000000000000009\",\"name\":\"Ola\"}],"
               "\"album\":{\"id\":\"0000000000000000000008\",\"name\":\"Rain\",\"album_type\":\"single\","
               "\"release_date\":\"2020-01-02\",\"artists\":[{\"id\":\"0000000000000000000009\","
               "\"name\":\"Ola\"}]}}",
               n, n == 4 ? 1 : n);
    return status_ok;
}

STATUS static enum status next_ids(void *ctx, str seed_uri, struct buf *out, struct error *err) {
    (void)ctx, (void)seed_uri;
    if (next.no_radio) {
        error_set(err, "made up: no station");
        return status_failed;
    }
    buf_put(out, STR("[\"0000000000000000000002\",\"0000000000000000000001\",\"0000000000000000000004\","
                     "\"0000000000000000000005\",\"0000000000000000000003\"]"));
    return status_ok;
}

STATUS static enum status next_load(void *ctx, const struct librespot_load_request *load, struct error *err) {
    (void)ctx, (void)err;
    next.loads++;
    CHECK(load->is_tracks && load->start_playing && load->seek_to == 0);
    buf_clear(&next.loaded);
    for (size_t i = 0; i < load->track_count; i++) {
        CHECK(load->tracks[i].len == 36 && str_starts_with(load->tracks[i], STR("spotify:track:")));
        buf_put_byte(&next.loaded, load->tracks[i].ptr[load->tracks[i].len - 1]);
    }
    return status_ok;
}

static struct house_host *kept_host;

STATUS static enum status kept_read(void *ctx, struct spt_saved_session *out, bool *found, struct allocator *a,
                                    struct error *err) {
    (void)ctx;
    struct spt_rec_last_session got;
    uint64_t version = 0;
    CHECK(spt_rec_last_session_get(kept_host, heap, STR(SPT_LAST_SESSION_KEY), &got, &version, err) == status_ok);
    spt_last_session_saved(&got, out, a);
    *found = version != 0;
    spt_rec_last_session_clear(heap, &got);
    return status_ok;
}

static bool page_shows(struct spt_state *s, const char *uri) {
    const struct spt_page *page = spt_ui_current_page(&s->ui);
    return page->context.some && page->context.value.context_page_type.browsing &&
           page->context.value.context_page_type.id.tracks.some &&
           str_eq(buf_str(&page->context.value.context_page_type.id.tracks.value.uri), str_from(uri));
}

static void test_next_radio(void) {
    struct one_house h;
    one_house_start(&h);
    kept_host = h.host;
    struct error err;
    CHECK(spt_history_declare(h.host, &err) == status_ok);
    buf_init(&next.loaded, heap);
    const struct spt_next_from from = {.a = heap, .host = h.host, .now = next_now, .web = next_web, .song = next_song,
                                       .radio = next_ids, .load = next_load};
    const str three = STR("spotify:track:0000000000000000000003"), playlist = STR("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M");
    CHECK(spt_last_session_record_start(h.host, heap, &(struct spt_last_start){.context_uri = playlist}, &err) ==
          status_ok);

    // something plays: nothing to do. Stop: nothing either.
    next.now = spt_next_playing;
    CHECK(spt_next_radio(&from, three, &err) == status_ok && next.loads == 0);
    next.now = spt_next_silent;
    CHECK(spt_last_session_record_mode(h.host, heap, spt_continue_stop, &err) == status_ok);
    CHECK(spt_next_radio(&from, three, &err) == status_ok && next.loads == 0 && next.asked == 0);

    // Playlist radio: a random song of the playlist it played, first and without its other release.
    CHECK(spt_last_session_record_mode(h.host, heap, spt_continue_playlist_radio, &err) == status_ok);
    CHECK(spt_next_radio(&from, three, &err) == status_ok);
    CHECK(next.loads == 1 && next.asked == 2 && str_eq(buf_str(&next.loaded), STR("123")));
    struct spt_rec_last_session got;
    uint64_t version = 0;
    CHECK(spt_rec_last_session_get(h.host, heap, STR(SPT_LAST_SESSION_KEY), &got, &version, &err) == status_ok);
    CHECK(!got.has_context_uri && got.uris.len == 3 && got.radio != nullptr && got.radio->tracks.len == 3);
    CHECK(str_eq(got.radio->uri, STR("radio:spotify:track:0000000000000000000001")));
    CHECK(str_eq(got.radio->kind, STR("Song 1 Radio")) && str_eq(got.radio->source_playlist, playlist));
    CHECK(got.radio->tracks.items[1].explicit && str_eq(got.radio->tracks.items[1].album->typ, STR("single")));
    spt_rec_last_session_clear(heap, &got);

    // A window opened now starts on its page, with its tracks.
    struct spt_configs configs;
    CHECK(spt_configs_load(&configs, nullptr, STR("spt-next-test-not-there"), heap, &err) == status_ok);
    struct spt_state state;
    spt_state_init(&state, &configs, heap);
    struct spt_client client = {.a = heap, .state = &state, .keep.read = kept_read};
    CHECK(spt_client_take_session(&client, true, &err) == status_ok);
    CHECK(page_shows(&state, "radio:spotify:track:0000000000000000000001"));
    CHECK(state.session.session.radio.value.tracks.len == 3 &&
          state.session.session.radio.value.tracks.items[1].album.value.typ.value == spt_album_type_single);

    // Song radio: the song that ended; the playlist it all came from is kept. The window moves on to its page.
    CHECK(spt_last_session_record_mode(h.host, heap, spt_continue_song_radio, &err) == status_ok);
    CHECK(spt_next_radio(&from, three, &err) == status_ok);
    CHECK(next.loads == 2 && next.asked == 2 && str_eq(buf_str(&next.loaded), STR("3214")));
    CHECK(spt_client_take_session(&client, false, &err) == status_ok);
    CHECK(page_shows(&state, "radio:spotify:track:0000000000000000000003") && state.ui.screen.history.len == 2);
    CHECK(state.session.session.continue_mode == spt_continue_song_radio);
    CHECK(str_eq(buf_str(&state.session.session.radio.value.source_playlist.value), playlist));

    // No station: it fails, saying why, and the record stays.
    next.no_radio = true;
    CHECK(spt_next_radio(&from, three, &err) != status_ok && str_eq(error_text(&err), STR("made up: no station")));
    CHECK(next.loads == 2);

    // A radio page a PC made is kept when the playback is its tracks, and only then.
    struct spt_saved_radio *radio = &state.session.session.radio.value;
    buf_clear(&radio->kind);
    buf_put(&radio->kind, STR("Renamed Radio"));
    CHECK(spt_last_session_record_radio(h.host, heap, radio, &err) == status_ok);
    CHECK(spt_client_take_session(&client, false, &err) == status_ok);
    CHECK(str_eq(buf_str(&state.session.session.radio.value.kind), STR("Renamed Radio")));
    CHECK(spt_last_session_record_start(h.host, heap, &(struct spt_last_start){.context_uri = playlist}, &err) ==
          status_ok);
    CHECK(spt_last_session_record_radio(h.host, heap, &state.session.session.radio.value, &err) == status_ok);
    CHECK(spt_client_take_session(&client, false, &err) == status_ok);
    CHECK(!state.session.session.radio.some && str_eq(buf_str(&state.session.session.context_uri.value), playlist));

    spt_state_drop(&state);
    spt_configs_drop(&configs);
    buf_drop(&next.loaded);
    one_house_end(&h);
}

// --- The stored credentials, and the pause when nobody plays it aloud

// A session that didn't start, or whose connection ended, is tried again while the lease is kept, and only then.
static void test_lease_waits(void) {
    struct spt_session_lease l = {0};
    CHECK(!spt_session_lease_waits(&l));
    CHECK(spt_session_lease_told(&l, &(struct house_pc_lease){.holds = true}) == spt_session_act_start);
    CHECK(!spt_session_lease_waits(&l));
    l.running = false; // it didn't start
    CHECK(spt_session_lease_waits(&l));
    CHECK(spt_session_lease_told(&l, &(struct house_pc_lease){.holds = true}) == spt_session_act_start);
    l.running = false;
    // asked to hand it over meanwhile: released once, and not again and again
    CHECK(spt_session_lease_told(&l, &(struct house_pc_lease){.holds = true, .handing = true}) ==
          spt_session_act_release);
    CHECK(!spt_session_lease_waits(&l));
    CHECK(spt_session_lease_told(&l, &(struct house_pc_lease){0}) == spt_session_act_none);
    CHECK(!spt_session_lease_waits(&l));
}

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
}

// --- The kept playlists (keeper.c): Spotify's answers made up, its requests that change something kept

#define KEPT_RADIO "0000000000000000000009"
#define KEPT_BIKE "0000000000000000000008"
#define KEPT_FROM "37i9dQZF1DXcBWIGoYBM5M"

static struct {
    const char *items; // the playlist's songs, each a digit
    struct buf changes; // "-12" for a removal, "+34" for an addition
    int asked;
    bool refuse, follows;
} keeps;

static void keeps_songs(struct buf *out, const char *digits, const char *before, const char *after) {
    for (size_t i = 0; digits[i] != '\0'; i++) {
        buf_format(out, "%s%s\"spotify:track:000000000000000000000%c\"%s", i == 0 ? "" : ",", before, digits[i],
                   after);
    }
}

STATUS static enum status keeps_web(void *ctx, str method, str endpoint, bool has_body, str body, struct buf *out,
                                    struct error *err) {
    (void)ctx;
    (void)has_body;
    keeps.asked++;
    buf_clear(out);
    if (!str_eq(method, STR("GET"))) {
        if (keeps.refuse) {
            error_set(err, "made up: refused");
            return status_failed;
        }
        CHECK(str_eq(endpoint, STR("playlists/" KEPT_RADIO "/items")) ||
              str_eq(endpoint, STR("playlists/" KEPT_BIKE "/items")));
        buf_put(&keeps.changes, str_eq(method, STR("DELETE")) ? STR("-") : STR("+"));
        const str song = STR("spotify:track:000000000000000000000");
        for (size_t i = 0; i + song.len < body.len; i++) {
            if (str_starts_with(str_slice(body, i, body.len - i), song)) buf_put(&keeps.changes, str_slice(body, i + song.len, 1));
        }
        return status_ok;
    }
    if (str_starts_with(endpoint, STR("me/player/recently-played"))) {
        // 1 played from the radio's playlist, 2 from somewhere else
        buf_put(out, STR("{\"items\":[{\"track\":{\"uri\":\"spotify:track:0000000000000000000001\"},\"played_at\":"
                         "\"2026-10-24T20:01:00.500Z\",\"context\":{\"uri\":\"spotify:playlist:" KEPT_RADIO "\"}},"
                         "{\"track\":{\"uri\":\"spotify:track:0000000000000000000002\"},\"played_at\":"
                         "\"2026-10-24T20:02:00Z\",\"context\":null}]}"));
        return status_ok;
    }
    if (str_starts_with(endpoint, STR("playlists/" KEPT_FROM "/"))) return next_web(nullptr, endpoint, out, err);
    buf_put(out, STR("{\"items\":["));
    keeps_songs(out, keeps.items, "{\"item\":{\"uri\":", "}}");
    buf_put(out, STR("]}"));
    return status_ok;
}

STATUS static enum status keeps_radio(void *ctx, str seed_uri, struct buf *out, struct error *err) {
    (void)ctx;
    (void)seed_uri;
    (void)err;
    buf_put(out, STR("[\"0000000000000000000004\",\"0000000000000000000005\",\"0000000000000000000006\"]"));
    return status_ok;
}

static bool keeps_followed(void *ctx, struct buf *context_uri, struct buf *song_uri) {
    (void)ctx;
    if (keeps.follows) {
        buf_put(context_uri, STR("spotify:playlist:" KEPT_BIKE));
        buf_put(song_uri, STR("spotify:track:0000000000000000000002"));
    }
    return keeps.follows;
}

static bool keeps_over(void *ctx) {
    (void)ctx;
    return false;
}

static bool keeps_plays(struct house_host *h, const char *uri) {
    struct error err;
    return spt_last_session_record_place(h, heap, &(struct spt_last_place){.current_uri = str_from(uri)}, &err) == status_ok;
}

static void test_keeper(void) {
    // keeper.rs's own: the history after the mark, and the songs before the radio's
    const str items[] = {STR("a"), STR("b"), STR("c"), STR("d"), STR("e")};
    const struct spt_keeper_play plays[] = {{1, STR("a")}, {5, STR("c")}};
    const struct {
        size_t plays;
        const int64_t *after;
        str current;
        const char *played;
    } want[] = {{2, nullptr, STR(""), "10100"},
                {2, &(const int64_t){1}, STR(""), "00100"},
                {0, nullptr, STR("d"), "11100"},
                {0, nullptr, STR("z"), "00000"},
                {2, nullptr, STR("c"), "11000"}};
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        bool played[5];
        spt_keeper_played(items, 5, plays, want[i].plays, want[i].after, want[i].current, played);
        for (size_t s = 0; s < 5; s++) CHECK(played[s] == (want[i].played[s] == '1'));
    }

    struct one_house h;
    one_house_start(&h);
    struct error err;
    CHECK(spt_history_declare(h.host, &err) == status_ok);
    buf_init(&keeps.changes, heap);
    const struct spt_kept_playlist kept[] = {
        {.id = STR(KEPT_RADIO), .radio_from = STR(KEPT_FROM), .buffer = 5}, {.id = STR(KEPT_BIKE)}};
    const struct spt_keeper_from from = {.a = heap, .host = h.host, .web = keeps_web, .radio = keeps_radio,
                                         .followed = keeps_followed, .over = keeps_over};
    keeps.items = "12345";

    // nothing plays from a kept playlist: Spotify is asked nothing
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok && keeps.asked == 0);

    // the radio at 3: a removal refused is said, and made by the next pass, history and all
    CHECK(spt_last_session_record_start(
              h.host, heap, &(struct spt_last_start){.context_uri = STR("spotify:playlist:" KEPT_RADIO)}, &err) ==
          status_ok);
    CHECK(keeps_plays(h.host, "spotify:track:0000000000000000000003"));
    keeps.refuse = true;
    CHECK(spt_keeper_pass(&from, kept, 2, &err) != status_ok);
    CHECK(str_eq(error_text(&err),
                 STR("spotify:playlist:" KEPT_RADIO " (remove played songs: made up: refused)")));
    keeps.refuse = false;
    // 1 and 2 go, 3 to 5 stay, and a radio's songs not there yet come until 5 are ahead: the seed 1, and 6
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok);
    CHECK(str_eq(buf_str(&keeps.changes), STR("-12+16")));
    struct spt_rec_kept_playlist got;
    uint64_t version = 0;
    CHECK(spt_rec_kept_playlist_get(h.host, heap, kept[0].id, &got, &version, &err) == status_ok);
    CHECK(got.has_kept_at && str_eq(got.kept_at, STR("spotify:track:0000000000000000000003")));
    CHECK(got.has_history_after_ms && got.history_after_ms == 1'792'872'060'500 && got.has_last_kept_ms);
    spt_rec_kept_playlist_clear(heap, &got);

    // still at 3: nothing asked. At 4: 3 goes, and the play of 1 already acted on doesn't take the 1 that came back
    const int asked = keeps.asked;
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok && keeps.asked == asked);
    keeps.items = "34516";
    buf_clear(&keeps.changes);
    CHECK(keeps_plays(h.host, "spotify:track:0000000000000000000004"));
    CHECK(spt_keeper_pass(&from, kept, 1, &err) == status_ok);
    CHECK(str_starts_with(buf_str(&keeps.changes), STR("-3")));

    // a phone playing Bike, followed: kept by the history alone, which shows nothing from it
    keeps.follows = true;
    buf_clear(&keeps.changes);
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok && keeps.changes.len == 0);
    CHECK(spt_rec_kept_playlist_get(h.host, heap, kept[1].id, &got, &version, &err) == status_ok);
    CHECK(got.has_kept_at && !got.has_history_after_ms);
    spt_rec_kept_playlist_clear(heap, &got);

    buf_drop(&keeps.changes);
    one_house_end(&h);
}

int main(void) {
    heap = alloc_heap();
    test_lease_waits();
    test_credentials_and_unheard();
    test_play_report();
    test_history_as_records();
    test_next_radio();
    test_keeper();
    test_last_session();
    test_follow();
    test_web_token();
    test_lease_moves_at_the_quiet_moment();
    return check_end("session_app_test");
}

// The session app (session_app.c, play_report.c, history.c; SES-1020's P12), without Spotify:
// - the lease on the house's own simulation, three members: the session starts where the house places it, a move
//   asked while a song plays waits for the quiet moment (the song's end), the lease then moves and the session
//   starts on the other member; a holder that loses the majority stops at once;
// - the play report's events, field for field, for a song played out, a skip past 30 s, a skip before it (none),
//   and an episode (none);
// - the play history as records on the house's real host (a folder of its own): a play put as it starts with what
//   the item loaded said, its progress at a pause, ended finished, the next one skipped, and the one left playing
//   marked cut_off by the next session, numbered on;
// - the stored credentials read and written as credentials.json, and the pause when nobody plays it aloud.
#include "check.h"
#include "history.h"
#include "house.h"
#include "house_pc.h"
#include "platform.h"
#include "play_report.h"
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

    // Placed preferring member 0: its session starts there, and nowhere else.
    place(&h, 0);
    sim_run(&h, 20000);
    CHECK(holds(&h, 0));
    CHECK(apps[0].starts == 1 && apps[0].lease.running);
    CHECK(apps[1].starts == 0 && apps[2].starts == 0);

    // A song plays; the house now prefers member 1: asked to hand over, member 0 plays on until the song ends.
    CHECK(spt_session_lease_quiet(&apps[0].lease, false) == spt_session_act_none);
    place(&h, 1);
    sim_run(&h, 10000);
    CHECK(apps[0].lease.handing);
    CHECK(apps[0].lease.running);
    CHECK(holds(&h, 0));
    CHECK(apps[1].starts == 0);
    // A seek or a pause that resumes isn't the end: paused is quiet, so a pause hands over as well; here the song
    // plays out, and its end is the quiet moment.
    struct librespot_player_event end = {.kind = librespot_player_end_of_track};
    bool quiet = false;
    CHECK(spt_session_quiet_of(&end, &quiet) && quiet);
    act_done(&apps[0], h.nodes[0], spt_session_lease_quiet(&apps[0].lease, quiet));
    CHECK(apps[0].hands == 1);
    CHECK(!apps[0].lease.running);
    CHECK(!holds(&h, 0)); // stopped at once
    sim_run(&h, 20000);
    CHECK(holds(&h, 1));
    CHECK(apps[1].starts == 1 && apps[1].lease.running);
    CHECK(apps[0].starts == 1); // not started again

    // Member 1 loses the majority (0 and 2 gone): it stops at once, without a quiet moment.
    CHECK(spt_session_lease_quiet(&apps[1].lease, false) == spt_session_act_none);
    house_sim_crash(h.sim, 0);
    house_sim_crash(h.sim, 2);
    sim_run(&h, 20000);
    CHECK(!holds(&h, 1));
    CHECK(apps[1].stops == 1 && !apps[1].lease.running);

    house_sim_drop(h.sim);
    sim_of = nullptr;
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
}

int main(void) {
    heap = alloc_heap();
    test_credentials_and_unheard();
    test_play_report();
    test_history_as_records();
    test_lease_moves_at_the_quiet_moment();
    return check_end("session_app_test");
}

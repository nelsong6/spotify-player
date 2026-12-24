// The play history and the last session in spotify-player's database (backend plan 5.8's records), on two PCs that hold it
// and the PC that only votes, a backend of three in this process under ix/house's simulation
// (language/test_backend.h). Every play is made up:
// - what lay on the house's log from before is brought in once, each record where there is none of its key: asked again,
//   with a play and a last session changed since, nothing is put twice and nothing changed is undone;
// - the history on the first PC: a play put as it starts with what the item loaded said, numbered on, its progress at a
//   pause, ended finished, the next one skipped, and the last left playing;
// - what a release brings of spt-session's: each play once and before ix's own, one an earlier copy had unended completed,
//   the rest only where ix has none, and again, nothing; a number that would be ix's own takes nothing more in;
// - the first PC off, as a power cut leaves it: the second resumes the last session where it was, marks the play left
//   playing cut_off, and numbers on;
// - the last session followed: another PC's change is told of, and taken; the shared screen kept;
// - the next radio once the playback ran out (radio_next.c), what Spotify says made up: none when the mode is Stop or
//   something plays; else seeded by a song of the playlist, or by the song that ended, recorded and loaded; and a
//   PC's window that takes it in from the record, its page moved on from the radio before;
// - the kept playlists (keeper.c), what Spotify says made up: what was played leaves one, and a radio's is refilled;
// - a play deleted from the app, asked first, and every play of a song;
// - the job's run, with nobody listening where Spotify would be: each ends within the second it has.
#include "../src/asks.h"
#include "../src/brought.h"
#include "../src/events.h"
#include "check.h"
#include "client.h"
#include "history.h"
#include "keeper.h"
#include "platform.h"
#include "radio_next.h"
#include "session_app.h"
#include "spotify_player.h"

#include <house.h>
#include <house_backend.h>
#include <house_backend_pc.h>
#include <language/backend.h>
#include <language/test_backend.h>
#include <platform/test_waited.h>
#include <retry.h>
#include <secrets/declare.h>
#include <string.h>
#include <wad.h>
#include <wad_born.h>

#include "history/records.h"
#include "history_old/records.h"

static struct allocator *heap;

// The number of ix's own first play (src/backend.c).
#define OWN 1000000U

static void must(enum status s, const struct error *err) {
    if (s != status_ok) {
        fault("pcs_test: %s", err->text);
    }
}

// --- A house of one PC, in a folder of the test's

struct house {
    struct buf dir;
    struct house_host *host; // nullptr once it is off
};

static void house_up(struct house *h, const char *name) {
    struct buf temp, leaf;
    buf_init(&temp, heap);
    buf_init(&leaf, heap);
    buf_init(&h->dir, heap);
    platform_temp_dir(&temp);
    buf_format(&leaf, "spt-pcs-%s-%u", name, (unsigned)platform_process_id());
    platform_path_join(&h->dir, buf_str(&temp), buf_str(&leaf));
    buf_drop(&leaf);
    buf_drop(&temp);
    struct error err;
    (void)platform_dir_remove_all(buf_str(&h->dir), &err);
    must(platform_dir_create_all(buf_str(&h->dir), &err), &err);
    struct house_host_options o = {.dir = buf_str(&h->dir)};
    static const uint32_t ids[] = {0};
    house_raft_options_default(&o.raft, 0, ids, 1);
    o.raft.heartbeat = 10;
    o.raft.election_min = 20;
    o.raft.election_max = 40;
    must(house_host_start(heap, &o, &h->host, &err), &err);
}

static void house_down(struct house *h) {
    if (h->host != nullptr) {
        house_host_stop(h->host);
        h->host = nullptr;
    }
    struct error err;
    (void)platform_dir_remove_all(buf_str(&h->dir), &err);
    buf_drop(&h->dir);
}

// --- A PC: its house's member, spotify-player's database open on its copy, and its line

struct pc {
    struct house house;
    struct lang_db *db;
    struct lang_trio *t;
};

static struct pc pcs[LANG_TRIO_COPIES];
static struct pc *on; // the PC the test is at

static void pc_up(struct pc *p, struct lang_trio *t, uint32_t at) {
    *p = (struct pc){.t = t};
    house_up(&p->house, at == 0 ? "first" : "second");
    struct error err;
    const struct lang_db_options options = {.tables = &spt_rec_records_tables, .backend = &t->of[at].kept};
    must(lang_db_open(p->house.host, &options, &p->db, &err), &err);
    must(spt_rec_records_declare(p->house.host, &err), &err);
}

static void pc_off(struct pc *p) {
    struct error err;
    must(lang_db_close(p->db, &err), &err);
    house_host_stop(p->house.host);
    p->house.host = nullptr;
}

// As ix/roles' carrier does: the bytes to this PC, then to whichever PC leads, until an answer is given.
STATUS static enum status pc_carry(void *ctx, str ask, struct retry_stop *stop, struct buf *answer, struct error *err) {
    (void)stop;
    struct pc *p = ctx;
    struct pc *to = p;
    for (uint32_t tries = 0; tries < 200; tries++) {
        struct buf why;
        buf_init(&why, heap);
        const enum lang_answer_end end = lang_answer(to->house.host, ask, answer, &why);
        buf_drop(&why);
        if (end == lang_answer_given) {
            return status_ok;
        }
        to = &pcs[lang_trio_leads(p->t)];
    }
    error_set(err, "no PC answers");
    return status_failed;
}

// The same, for a wait: at this PC, as long as it has the database.
STATUS static enum status pc_follow(void *ctx, str follow, bool lost, struct retry_stop *stop, struct buf *told,
                                    struct error *err) {
    const struct pc *p = ctx;
    return lost ? status_ok : lang_answer_follow(p->house.host, follow, stop, told, err);
}

static void pc_at(struct pc *p) {
    on = p;
    spt_line_set(lang_line_to((struct lang_carrier){.carry = pc_carry, .follow = pc_follow, .ctx = p}));
}

// Play number n, as this PC's copy has it; an empty one when it has none.
static void get_play(uint32_t n, struct spt_rec_play *out) {
    char key[16];
    (void)snprintf(key, sizeof key, "%012u", n);
    uint64_t version = 0;
    struct error err;
    *out = (struct spt_rec_play){};
    CHECK(spt_rec_play_get(on->house.host, heap, str_from(key), out, &version, &err) == status_ok);
}

static bool count_one(void *ctx, str key, uint64_t version, const struct spt_rec_play *play) {
    (void)key, (void)version, (void)play;
    ++*(size_t *)ctx;
    return true;
}

static size_t plays_there(void) {
    size_t n = 0;
    struct error err;
    CHECK(spt_rec_play_list(on->house.host, heap, STR(""), count_one, &n, &err) == status_ok);
    return n;
}

// --- Rows from before

#define PLAYLIST "spotify:playlist:made-up"

static void old_play(struct house *old, const char *key, const struct spt_old_play *p) {
    uint64_t version = 0;
    bool stale = false;
    struct error err;
    CHECK(spt_old_play_put(old->host, str_from(key), p, &version, &stale, &err) == status_ok && !stale);
}

static void test_brought(void) {
    struct house old = {};
    house_up(&old, "log");
    struct error err;
    CHECK(spt_old_records_declare(old.host, &err) == status_ok);
    struct spt_old_artist artist = {.uri = STR("spotify:artist:made-up"), .name = STR("Nobody")};
    struct spt_old_play p = {.started_at_ms = 1765000000000,
                             .has_ended_at_ms = true,
                             .ended_at_ms = 1765000180000,
                             .has_end_reason = true,
                             .end_reason = STR("finished"),
                             .played_ms = 180000,
                             .track_uri = STR("spotify:track:made-up-1"),
                             .has_name = true,
                             .name = STR("First"),
                             .has_radio_position = true}; // the first in its list: 0, and there
    p.artists.items = &artist;
    p.artists.len = 1;
    old_play(&old, "000000000001", &p);
    p.started_at_ms += 200000;
    p.track_uri = STR("spotify:track:made-up-2");
    old_play(&old, "000000000002", &p);
    old_play(&old, "000000000003",
             &(struct spt_old_play){.started_at_ms = 1765000400000, .track_uri = STR("spotify:track:made-up-3")});
    struct spt_old_last_session last = {.has_context_uri = true,
                                        .context_uri = STR(PLAYLIST),
                                        .continue_mode = STR("SongRadio"),
                                        .state = spt_old_session_ended};
    uint64_t version = 0;
    bool stale = false;
    CHECK(spt_old_last_session_put(old.host, STR("last"), &last, &version, &stale, &err) == status_ok && !stale);

    CHECK(!spt_brought_is());
    spt_brought_from(old.host);
    CHECK(spt_bring_before(&err) == status_ok);
    CHECK(spt_brought_is() && plays_there() == 3);
    struct spt_rec_play got;
    get_play(1, &got);
    CHECK(got.started_at_ms == 1765000000000 && got.ended_at_ms == 1765000180000 && got.played_ms == 180000);
    CHECK(str_eq(got.end_reason, STR("finished")) && str_eq(got.name, STR("First")));
    CHECK(got.artists.len == 1 && str_eq(got.artists.items[0].name, STR("Nobody")));
    CHECK(got.has_radio_position && got.radio_position == 0 && !got.has_album);
    spt_rec_play_clear(heap, &got);
    struct spt_rec_last_session is;
    bool found = false;
    CHECK(spt_last_session_read(heap, &is, &found, nullptr, &err) == status_ok && found);
    CHECK(str_eq(is.context_uri, STR(PLAYLIST)) && str_eq(is.continue_mode, STR("SongRadio")));
    CHECK(is.state == spt_rec_session_ended);
    spt_rec_last_session_clear(heap, &is);

    // The next run of ix, a play and the last session changed since: nothing more is put.
    struct spt_last_place place = {
        .current_uri = STR("spotify:track:made-up-9"), .progress_ms = 61234, .state = spt_rec_session_paused};
    CHECK(spt_last_session_record_place(&place, nullptr, &err) == status_ok);
    struct buf key;
    buf_init(&key, heap);
    buf_put(&key, STR("000000000002"));
    CHECK(spt_play_keep(&key,
                        &(struct spt_rec_play){.started_at_ms = 1765000200000,
                                               .track_uri = STR("spotify:track:made-up-2"),
                                               .has_name = true,
                                               .name = STR("Renamed")},
                        nullptr, &err) == status_ok);
    // A play is only itself: another under its number is refused.
    CHECK(spt_play_keep(&key, &(struct spt_rec_play){.track_uri = STR("spotify:track:made-up-8")}, nullptr, &err) !=
          status_ok);
    buf_drop(&key);
    spt_brought_from(old.host);
    CHECK(spt_bring_before(&err) == status_ok && plays_there() == 3);
    get_play(2, &got);
    CHECK(str_eq(got.name, STR("Renamed")));
    spt_rec_play_clear(heap, &got);
    CHECK(spt_last_session_read(heap, &is, &found, nullptr, &err) == status_ok && found);
    CHECK(str_eq(is.current_uri, place.current_uri) && is.progress_ms == 61234);
    CHECK(is.state == spt_rec_session_paused);
    spt_rec_last_session_clear(heap, &is);
    house_down(&old);
}

// --- The play history

static uint64_t clock_ms;
static uint64_t fake_now(void) { return clock_ms; }
static int64_t fake_unix(void) { return 1766000000000 + (int64_t)clock_ms; }

static struct librespot_player_event track_event(enum librespot_player_event_kind kind, uint8_t id) {
    struct librespot_player_event e = {.kind = kind, .track_id = {.kind = librespot_uri_track}};
    e.track_id.id[15] = id;
    return e;
}

// The history on the first PC, after the three plays from before: the third had been left playing. The song it leaves
// playing is ix's third.
static void test_history(void) {
    struct spt_history hist;
    spt_history_init(&hist, heap, nullptr, STR("ix 2026-12-20"));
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
    get_play(OWN + 0, &p);
    CHECK(p.track_uri.len > 0);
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

    get_play(3, &p); // from before, left playing as the house's log was last written
    CHECK(p.has_end_reason && str_eq(p.end_reason, STR("cut_off")));
    spt_rec_play_clear(heap, &p);

    // Paused after 30 s: its progress kept. Resumed, played out at 3 minutes.
    clock_ms = 30000;
    e = track_event(librespot_player_paused, 1);
    spt_history_handle(&hist, &e, &d);
    get_play(OWN + 0, &p);
    CHECK(p.played_ms == 30000 && !p.has_end_reason);
    spt_rec_play_clear(heap, &p);
    clock_ms = 40000;
    e = track_event(librespot_player_playing, 1);
    spt_history_handle(&hist, &e, &d);
    clock_ms = 190000;
    e = track_event(librespot_player_end_of_track, 1);
    spt_history_handle(&hist, &e, &d);
    get_play(OWN + 0, &p);
    CHECK(p.played_ms == 180000 && p.has_end_reason && str_eq(p.end_reason, STR("finished")));
    CHECK(p.has_ended_at_ms && p.ended_at_ms == 1766000190000);
    spt_rec_play_clear(heap, &p);

    // The next song, with no item loaded for it: skipped for a third after 5 s. The third is left playing.
    e = track_event(librespot_player_playing, 2);
    spt_history_handle(&hist, &e, &d);
    clock_ms += 5000;
    e = track_event(librespot_player_playing, 3);
    spt_history_handle(&hist, &e, &d);
    get_play(OWN + 1, &p);
    CHECK(p.has_end_reason && str_eq(p.end_reason, STR("skipped")) && p.played_ms == 5000);
    CHECK(!p.has_name && p.artists.len == 0);
    spt_rec_play_clear(heap, &p);
    spt_history_drop(&hist); // the session ends without a stop
}

// --- What a release brings, in a born file a type, as ix/wad lays it

static void born_add(struct buf *part, const char *key, const struct lang_desc *desc, const void *record) {
    struct buf bytes;
    buf_init(&bytes, heap);
    lang_encode(desc, record, &bytes);
    if (part->len == 0) {
        wad_records_write(STR("spotify-player"), 1, STR(""), part);
    }
    wad_record_write(str_from(key), 0, buf_str(&bytes), part);
    buf_drop(&bytes);
}

static void born_lay(str born, const char *type, struct buf *part) {
    struct buf path;
    buf_init(&path, heap);
    platform_path_join(&path, born, str_from(type));
    struct error err;
    CHECK(platform_file_write(buf_str(&path), buf_str(part), &err) == status_ok);
    buf_drop(&path);
    buf_drop(part);
}

static void outside_lay(str born) {
    struct buf plays, last, screen, kept;
    buf_init(&plays, heap);
    buf_init(&last, heap);
    buf_init(&screen, heap);
    buf_init(&kept, heap);
    struct spt_rec_play p = {.started_at_ms = 1765000400000, // the third, which ix had as it played
                             .has_ended_at_ms = true,
                             .ended_at_ms = 1765000500000,
                             .has_end_reason = true,
                             .end_reason = STR("finished"),
                             .played_ms = 100000,
                             .track_uri = STR("spotify:track:made-up-3")};
    born_add(&plays, "000000000003", &spt_rec_play_desc, &p);
    p.started_at_ms = 1765000600000;
    p.track_uri = STR("spotify:track:made-up-4");
    born_add(&plays, "000000000004", &spt_rec_play_desc, &p);
    born_add(&plays, "000000000007", &spt_rec_play_desc, // still playing as it was copied; two before it are gone
             &(struct spt_rec_play){.started_at_ms = 1765000700000, .track_uri = STR("spotify:track:made-up-5")});
    born_add(&last, "last", &spt_rec_last_session_desc,
             &(struct spt_rec_last_session){.has_context_uri = true, .context_uri = STR("spotify:album:made-up")});
    born_add(&screen, "shared", &spt_rec_screen_desc, &(struct spt_rec_screen){.screen_json = STR("{\"page\":\"made up\"}")});
    born_add(&kept, "made-up-list-1", &spt_rec_kept_playlist_desc,
             &(struct spt_rec_kept_playlist){.has_history_after_ms = true, .history_after_ms = 1765000500000});
    born_add(&kept, "made-up-list-2", &spt_rec_kept_playlist_desc, &(struct spt_rec_kept_playlist){});
    born_lay(born, WAD_BORN_SPT_PLAY, &plays);
    born_lay(born, WAD_BORN_SPT_LAST_SESSION, &last);
    born_lay(born, WAD_BORN_SPT_SCREEN, &screen);
    born_lay(born, WAD_BORN_SPT_KEPT_PLAYLIST, &kept);
}

static void outside_comes(str born, size_t put, size_t same) {
    outside_lay(born);
    struct error err = {};
    struct wad_born_came came;
    wad_born_came_init(&came);
    CHECK(spt_session_born(born, &came, &err) == status_ok);
    CHECK(came.records == 7 && came.put == put && came.same == same && came.kept == 1);
    CHECK(str_eq(buf_str(&came.said), STR("kept ix's own: the last session, the outside one differs\n")));
    wad_born_came_drop(&came);
}

static void test_outside(void) {
    struct error err = {};
    struct buf born;
    buf_init(&born, heap);
    platform_path_join(&born, buf_str(&pcs[0].house.dir), STR("born"));
    CHECK(platform_dir_create_all(buf_str(&born), &err) == status_ok);
    outside_comes(buf_str(&born), 6, 0);
    CHECK(plays_there() == 8);
    struct spt_rec_play p;
    get_play(3, &p);
    CHECK(p.played_ms == 100000 && str_eq(p.end_reason, STR("finished")));
    spt_rec_play_clear(heap, &p);
    get_play(7, &p);
    CHECK(str_eq(p.track_uri, STR("spotify:track:made-up-5")) && str_eq(p.end_reason, STR("cut_off")));
    spt_rec_play_clear(heap, &p);
    outside_comes(buf_str(&born), 0, 6);

    struct buf plays, path;
    buf_init(&plays, heap);
    buf_init(&path, heap);
    born_add(&plays, "000001000000", &spt_rec_play_desc, &(struct spt_rec_play){.track_uri = STR("spotify:track:made-up-6")});
    born_lay(buf_str(&born), WAD_BORN_SPT_PLAY, &plays);
    struct wad_born_came came;
    wad_born_came_init(&came);
    CHECK(spt_session_born(buf_str(&born), &came, &err) != status_ok && came.records == 0 && plays_there() == 8);
    wad_born_came_drop(&came);
    platform_path_join(&path, buf_str(&born), STR(WAD_BORN_SPT_PLAY));
    CHECK(platform_file_exists(buf_str(&path))); // nothing of it is lost
    buf_drop(&path);
    buf_drop(&born);
}

// --- A play deleted for good

static void typed(struct spt_events *e, const char *text, enum tui_key then) {
    const str keys = str_from(text);
    for (size_t i = 0; i <= keys.len; i++) {
        struct tui_event ev = {.kind = tui_event_key, .key = {.kind = tui_key_press}};
        ev.key.code = i < keys.len ? (struct tui_key_code){.key = tui_key_char, .ch = (uint32_t)keys.ptr[i]}
                                   : (struct tui_key_code){.key = then};
        spt_events_handle(e, &ev, 0);
    }
    spt_events_plays_settle(e);
}

static bool shown(const struct spt_state *s, const char *text) {
    const str frame = buf_str(&s->ui.local_said).len > 0 ? buf_str(&s->ui.local_said) : buf_str(&s->ui.local_frame);
    return s->ui.local_popup == spt_popup_plays && str_find(frame, str_from(text)) < frame.len;
}

// From the palette: the play picked, asked, kept on "No", deleted on "Yes", and every play of a song. One
// deleted as it plays isn't kept again, and the song after it is put as any.
static void test_deleted(void) {
    struct spt_configs configs;
    struct spt_state state;
    struct error err;
    CHECK(spt_configs_load(&configs, nullptr, STR("spt-pcs-test-not-there"), heap, &err) == status_ok);
    spt_state_init(&state, &configs, heap);
    struct spt_events e = {.state = &state};
    const size_t before = plays_there();
    struct buf keys[3];
    for (int i = 0; i < 3; i++) {
        buf_init(&keys[i], heap);
        const struct spt_rec_play p = {.started_at_ms = 1770000000000 + i,
                                       .track_uri = i == 1 ? STR("spotify:track:other") : STR("spotify:track:same"),
                                       .has_name = true,
                                       .name = i == 1 ? STR("Zebra Crossing") : STR("Quiet Harbour")};
        CHECK(spt_play_keep(&keys[i], &p, nullptr, &err) == status_ok);
    }
    CHECK(plays_there() == before + 3);

    typed(&e, "/delete a play", tui_key_enter);
    CHECK(shown(&state, "Quiet Harbour") && shown(&state, "Zebra Crossing"));
    typed(&e, "Zebra", tui_key_enter);
    CHECK(shown(&state, "No, keep it") && !shown(&state, "plays of this song"));
    typed(&e, "No, keep", tui_key_enter);
    CHECK(state.ui.local_popup == spt_popup_shared && plays_there() == before + 3);

    typed(&e, "/delete a play", tui_key_enter);
    typed(&e, "Quiet", tui_key_enter);
    CHECK(shown(&state, "Yes, delete all 2 plays of this song"));
    typed(&e, "delete all", tui_key_enter);
    CHECK(shown(&state, "Deleted for good: 2 plays.") && plays_there() == before + 1);
    typed(&e, "", tui_key_esc);
    CHECK(state.ui.local_popup == spt_popup_shared);

    // The last of the three was playing: its end keeps nothing.
    const struct spt_rec_play ended = {.started_at_ms = 1770000000002,
                                       .has_end_reason = true,
                                       .end_reason = STR("finished"),
                                       .track_uri = STR("spotify:track:same")};
    CHECK(spt_play_keep(&keys[2], &ended, nullptr, &err) == status_ok && plays_there() == before + 1);

    size_t gone = 0;
    CHECK(spt_play_forget(buf_str(&keys[1]), false, &gone, nullptr, &err) == status_ok && gone == 1);
    CHECK(spt_play_forget(buf_str(&keys[1]), true, &gone, nullptr, &err) == status_ok && gone == 0);
    CHECK(plays_there() == before);

    // One a release brought: its files bring it no more.
    CHECK(spt_play_forget(STR("000000000004"), false, &gone, nullptr, &err) == status_ok && gone == 1);
    struct buf born;
    buf_init(&born, heap);
    platform_path_join(&born, buf_str(&pcs[0].house.dir), STR("born"));
    outside_comes(buf_str(&born), 0, 6);
    CHECK(plays_there() == before - 1);
    buf_drop(&born);
    for (int i = 0; i < 3; i++) {
        buf_drop(&keys[i]);
    }
    spt_events_drop(&e);
    spt_state_drop(&state);
    spt_configs_drop(&configs);
}

// The second PC, the first one off: its next song's play is numbered on, and the one the first left playing is cut off.
static void test_history_goes_on(void) {
    struct spt_history hist;
    spt_history_init(&hist, heap, nullptr, STR(""));
    hist.now_ms = fake_now;
    hist.unix_ms = fake_unix;
    clock_ms += 5000;
    const struct spt_history_describe d = {};
    struct librespot_player_event e = track_event(librespot_player_playing, 4);
    spt_history_handle(&hist, &e, &d);
    struct spt_rec_play p;
    get_play(OWN + 2, &p);
    CHECK(p.has_end_reason && str_eq(p.end_reason, STR("cut_off")));
    spt_rec_play_clear(heap, &p);
    get_play(OWN + 3, &p);
    CHECK(!p.has_end_reason && !p.has_release);
    CHECK(str_eq(p.track_uri, STR("spotify:track:0000000000000000000004")));
    spt_rec_play_clear(heap, &p);
    spt_history_stop(&hist);
    get_play(OWN + 3, &p);
    CHECK(p.has_end_reason && str_eq(p.end_reason, STR("stopped")));
    spt_rec_play_clear(heap, &p);
    spt_history_drop(&hist);
}

// --- The last session, from one PC to the other

static void last_started(void) {
    struct error err;
    const str uris[] = {STR("spotify:track:made-up-1"), STR("spotify:track:made-up-2")};
    CHECK(spt_last_session_record_start(&(struct spt_last_start){.is_tracks = true, .uris = uris, .uri_count = 2},
                                        nullptr, &err) == status_ok);
    struct spt_last_place place = {.current_uri = uris[1], .progress_ms = 42000, .state = spt_rec_session_playing};
    CHECK(spt_last_session_record_place(&place, nullptr, &err) == status_ok);
    place.current_uri = STR("spotify:track:made-up-9"); // none of the session's: nothing is changed
    CHECK(spt_last_session_record_place(&place, nullptr, &err) == status_ok);
}

static void last_resumed(void) {
    struct error err;
    struct spt_rec_last_session is;
    bool found = false;
    CHECK(spt_last_session_read(heap, &is, &found, nullptr, &err) == status_ok && found);
    struct librespot_load_request load;
    bool then_next = true;
    CHECK(spt_last_session_resume(&is, &load, &then_next));
    CHECK(load.is_tracks && load.track_count == 2 && str_eq(load.playing_track.text, STR("spotify:track:made-up-2")));
    CHECK(load.seek_to == 42000 && load.start_playing && !then_next);
    CHECK(str_eq(is.continue_mode, STR("SongRadio"))); // as it was before the playback
    spt_rec_last_session_clear(heap, &is);
}

// --- The last session followed, and what else every PC shares

struct followed {
    struct spt_last_follow *f;
    struct retry_ready *news;
    enum spt_continue_mode want;
};

static void followed_told(void *ctx) {
    retry_ready_tell(((struct followed *)ctx)->news);
}

// What a window takes as it is told: until it has the mode wanted.
static bool followed_shows(void *ctx) {
    const struct followed *w = ctx;
    struct spt_rec_last_session is;
    bool found = false;
    struct error err;
    CHECK(spt_last_session_take(w->f, heap, &is, &found, nullptr, &err) == status_ok && found);
    const bool shows = spt_last_continue_mode(is.continue_mode) == w->want;
    spt_rec_last_session_clear(heap, &is);
    return shows;
}

// Another PC sets what plays once the playback runs out, and this one's window is told.
static void test_followed(void) {
    struct error err;
    struct followed w = {.news = retry_ready_new(), .want = spt_continue_song_radio};
    CHECK(spt_last_session_follow(followed_told, &w, &w.f, &err) == status_ok);
    CHECK(retry_ready_wait(w.news, STR("the last session"), 10000, nullptr, followed_shows, &w, &err) == status_ok);
    w.want = spt_continue_stop;
    CHECK(spt_last_session_record_mode(spt_continue_stop, nullptr, &err) == status_ok);
    CHECK(retry_ready_wait(w.news, STR("the mode set"), 10000, nullptr, followed_shows, &w, &err) == status_ok);
    CHECK(spt_last_session_record_mode(spt_continue_song_radio, nullptr, &err) == status_ok); // as it was
    spt_last_session_follow_end(w.f);
    retry_ready_free(w.news);
}

static void test_screen_kept(void) {
    struct error err;
    struct buf screen;
    buf_init(&screen, heap);
    CHECK(spt_screen_read(&screen, nullptr, &err) == status_ok);
    CHECK(str_eq(buf_str(&screen), STR("{\"page\":\"made up\"}"))); // spt-session's, as a release's files brought it
    buf_clear(&screen);
    CHECK(spt_screen_record(STR("{\"made\":\"up\"}"), nullptr, &err) == status_ok);
    CHECK(spt_screen_read(&screen, nullptr, &err) == status_ok);
    CHECK(str_eq(buf_str(&screen), STR("{\"made\":\"up\"}")));
    // no backend gives anything out here: no PC has the session, and it is no failure
    buf_clear(&screen);
    CHECK(spt_where_plays_ask(&screen, nullptr, &err) == status_ok && screen.len == 0);
    buf_drop(&screen);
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

STATUS static enum status kept_read(void *ctx, struct spt_saved_session *out, bool *found, struct allocator *a,
                                    struct error *err) {
    (void)ctx;
    struct spt_rec_last_session got;
    CHECK(spt_last_session_read(heap, &got, found, nullptr, err) == status_ok);
    spt_last_session_saved(&got, out, a);
    spt_rec_last_session_clear(heap, &got);
    return status_ok;
}

static bool page_shows(struct spt_state *s, const char *uri) {
    const struct spt_page *page = spt_ui_current_page(&s->ui);
    return page->context.some && page->context.value.context_page_type.browsing &&
           page->context.value.context_page_type.id.tracks.some &&
           str_eq(buf_str(&page->context.value.context_page_type.id.tracks.value.uri), str_from(uri));
}

// With the last session as it is, whatever it is.
static void test_next_radio(void) {
    struct error err;
    buf_init(&next.loaded, heap);
    const struct spt_next_from from = {.a = heap, .now = next_now, .web = next_web, .song = next_song,
                                       .radio = next_ids, .load = next_load};
    const str three = STR("spotify:track:0000000000000000000003"), playlist = STR("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M");
    CHECK(spt_last_session_record_start(&(struct spt_last_start){.context_uri = playlist}, nullptr, &err) ==
          status_ok);

    // something plays: nothing to do. Stop: nothing either.
    next.now = spt_next_playing;
    CHECK(spt_next_radio(&from, three, &err) == status_ok && next.loads == 0);
    next.now = spt_next_silent;
    CHECK(spt_last_session_record_mode(spt_continue_stop, nullptr, &err) == status_ok);
    CHECK(spt_next_radio(&from, three, &err) == status_ok && next.loads == 0 && next.asked == 0);

    // Playlist radio: a random song of the playlist it played, first and without its other release.
    CHECK(spt_last_session_record_mode(spt_continue_playlist_radio, nullptr, &err) == status_ok);
    CHECK(spt_next_radio(&from, three, &err) == status_ok);
    CHECK(next.loads == 1 && next.asked == 2 && str_eq(buf_str(&next.loaded), STR("123")));
    struct spt_rec_last_session got;
    bool found = false;
    CHECK(spt_last_session_read(heap, &got, &found, nullptr, &err) == status_ok && found);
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
    CHECK(spt_last_session_record_mode(spt_continue_song_radio, nullptr, &err) == status_ok);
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
    CHECK(spt_last_session_record_radio(radio, nullptr, &err) == status_ok);
    CHECK(spt_client_take_session(&client, false, &err) == status_ok);
    CHECK(str_eq(buf_str(&state.session.session.radio.value.kind), STR("Renamed Radio")));
    CHECK(spt_last_session_record_start(&(struct spt_last_start){.context_uri = playlist}, nullptr, &err) ==
          status_ok);
    CHECK(spt_last_session_record_radio(&state.session.session.radio.value, nullptr, &err) == status_ok);
    CHECK(spt_client_take_session(&client, false, &err) == status_ok);
    CHECK(!state.session.session.radio.some && str_eq(buf_str(&state.session.session.context_uri.value), playlist));

    spt_state_drop(&state);
    spt_configs_drop(&configs);
    buf_drop(&next.loaded);
}

// --- The stored credentials, and the pause when nobody plays it aloud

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

static bool keeps_plays(const char *uri) {
    struct error err;
    return spt_last_session_record_place(&(struct spt_last_place){.current_uri = str_from(uri)}, nullptr, &err) == status_ok;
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

    struct error err;
    buf_init(&keeps.changes, heap);
    const struct spt_kept_playlist kept[] = {
        {.id = STR(KEPT_RADIO), .radio_from = STR(KEPT_FROM), .buffer = 5}, {.id = STR(KEPT_BIKE)}};
    const struct spt_keeper_from from = {.a = heap, .web = keeps_web, .radio = keeps_radio,
                                         .followed = keeps_followed, .over = keeps_over};
    keeps.items = "12345";

    // nothing plays from a kept playlist: Spotify is asked nothing
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok && keeps.asked == 0);

    // the radio at 3: a removal refused is said, and made by the next pass, history and all
    CHECK(spt_last_session_record_start(
              &(struct spt_last_start){.context_uri = STR("spotify:playlist:" KEPT_RADIO)}, nullptr, &err) ==
          status_ok);
    CHECK(keeps_plays("spotify:track:0000000000000000000003"));
    keeps.refuse = true;
    CHECK(spt_keeper_pass(&from, kept, 2, &err) != status_ok);
    CHECK(str_eq(error_text(&err),
                 STR("spotify:playlist:" KEPT_RADIO " (remove played songs: made up: refused)")));
    keeps.refuse = false;
    // 1 and 2 go, 3 to 5 stay, and a radio's songs not there yet come until 5 are ahead: the seed 1, and 6
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok);
    CHECK(str_eq(buf_str(&keeps.changes), STR("-12+16")));
    struct spt_rec_kept_playlist got;
    CHECK(spt_playlist_read(heap, kept[0].id, &got, nullptr, &err) == status_ok);
    CHECK(got.has_kept_at && str_eq(got.kept_at, STR("spotify:track:0000000000000000000003")));
    CHECK(got.has_history_after_ms && got.history_after_ms == 1'792'872'060'500 && got.has_last_kept_ms);
    spt_rec_kept_playlist_clear(heap, &got);

    // still at 3: nothing asked. At 4: 3 goes, and the play of 1 already acted on doesn't take the 1 that came back
    const int asked = keeps.asked;
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok && keeps.asked == asked);
    keeps.items = "34516";
    buf_clear(&keeps.changes);
    CHECK(keeps_plays("spotify:track:0000000000000000000004"));
    CHECK(spt_keeper_pass(&from, kept, 1, &err) == status_ok);
    CHECK(str_starts_with(buf_str(&keeps.changes), STR("-3")));

    // a phone playing Bike, followed: kept by the history alone, which shows nothing from it
    keeps.follows = true;
    buf_clear(&keeps.changes);
    CHECK(spt_keeper_pass(&from, kept, 2, &err) == status_ok && keeps.changes.len == 0);
    CHECK(spt_playlist_read(heap, kept[1].id, &got, nullptr, &err) == status_ok);
    CHECK(got.has_kept_at && !got.has_history_after_ms);
    spt_rec_kept_playlist_clear(heap, &got);

    buf_drop(&keeps.changes);
}

// --- The job's run

#define TEST_SECRETS(ONE, EACH) ONE(credentials, "spotify-player/credentials")
SECRETS_DECLARE(test, "spotify-player", TEST_SECRETS);

struct job {
    struct spt_session_app *app;
    struct retry_stop *stop;
};

static void job_run(void *arg) {
    const struct job *j = arg;
    spt_session_app_run(j->app, j->stop);
}

// Spotify's list of its access points (here, on loopback), answered to each that asks: with nobody there a start would ask
// for a minute, three times, before its login.
static void places_serve(void *arg) {
    struct platform_tcp_listener *l = arg;
    struct platform_stream s;
    struct error err;
    while (platform_tcp_accept(l, &s, &err) == status_ok) {
        char asked[2048];
        size_t got = 0;
        enum platform_stream_failure why;
        const str answer = STR("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 160\r\n"
                               "Connection: close\r\n\r\n"
                               "{\"accesspoint\":[\"ap-a.spotify.com:4070\",\"ap-b.spotify.com:443\",\"ap-c.spotify.com:80\"],"
                               "\"dealer\":[\"dealer-a.spotify.com:443\"],\"spclient\":[\"sp-a.spotify.com:443\"]}");
        if (platform_stream_read_within(s, asked, sizeof asked, 5000, &got, &why, &err) == status_ok) {
            (void)platform_stream_write_all(s, answer, &err);
        }
        platform_stream_close(&s);
    }
}

// Whether the other end lets the connection go within ms.
static bool let_go(struct platform_stream s, uint64_t ms) {
    const uint64_t until = platform_timer_ms() + ms;
    for (uint64_t now = platform_timer_ms(); now < until; now = platform_timer_ms()) {
        char bytes[512];
        size_t got = 0;
        enum platform_stream_failure why;
        struct error err;
        if (platform_stream_read_within(s, bytes, sizeof bytes, until - now, &got, &why, &err) != status_ok) {
            return why != platform_stream_timed_out;
        }
        if (got == 0) {
            return true;
        }
    }
    return false;
}

// The backend gives this PC the job and takes it back as it signs in, where the access point (here, on loopback) answers
// nothing, three times: no run waits for the login, and the login ends then, not at its handshake's 5 s, so the next has
// its turn. A busy PC can hold any one of them up, so the quickest is looked at. The sign-in is made up, and nothing else
// of Spotify's is asked.
static void test_job_ends_in_time(void) {
    platform_saves_dir_for_test();
    secrets_for_test();
    struct error err;
    CHECK(secrets_write(test_secret_credentials,
                        STR("{\"username\":\"someone\",\"auth_type\":1,\"auth_data\":\"bWFkZS11cA==\"}"), 0, &err) ==
          status_ok);
    bool in_use = false;
    struct platform_tcp_listener places;
    uint16_t places_port = 0;
    CHECK(platform_tcp_listen(0, &places, &places_port, &in_use, &err) == status_ok);
    struct platform_thread *places_thread = nullptr;
    CHECK(platform_thread_start(places_serve, &places, 0, "places", &places_thread, &err) == status_ok);
    struct platform_tcp_listener silent;
    uint16_t silent_port = 0;
    CHECK(platform_tcp_listen(0, &silent, &silent_port, &in_use, &err) == status_ok);
    const struct librespot_stand_in access = {.port = silent_port};
    const struct librespot_http_stand_in http = {.port = places_port};
    const struct librespot_dealer_stand_in dealer = {.port = places_port};
    struct authclient_link *link = authclient_link_new(&(struct authclient_link_config){.self = STR("one")});
    const struct spt_session_app_config config = {.a = alloc_process(),
                                                  .device_name = STR("Home"),
                                                  .initial_volume = 1000,
                                                  .link = link,
                                                  .ap_stand_in = &access,
                                                  .http_stand_in = &http,
                                                  .dealer_stand_in = &dealer};
    struct job j = {};
    CHECK(spt_session_app_new(&config, &j.app, &err) == status_ok);
    uint64_t quickest = UINT64_MAX;
    int cut = 0;
    for (int turn = 0; turn < 3; turn++) {
        j.stop = retry_stop_new();
        struct platform_thread *t = nullptr;
        CHECK(platform_thread_start(job_run, &j, 0, "the job", &t, &err) == status_ok);
        struct platform_stream login;
        CHECK(platform_tcp_accept(&silent, &login, &err) == status_ok); // the login is under way
        struct platform_waited waited;
        platform_waited_begin(&waited);
        retry_stop_now(j.stop);
        platform_thread_join(t);
        const uint64_t took = platform_waited_end(&waited);
        quickest = took < quickest ? took : quickest;
        cut += let_go(login, 2500) ? 1 : 0;
        platform_stream_close(&login);
        retry_stop_free(j.stop);
    }
    CHECK(quickest < HOUSE_BACKEND_JOB_END_MS / 2);
    CHECK(cut > 0);
    platform_tcp_listener_stop(&silent);
    platform_tcp_listener_close(&silent);
    spt_session_app_end(j.app);
    platform_tcp_listener_stop(&places);
    platform_thread_join(places_thread);
    platform_tcp_listener_close(&places);
    j.stop = retry_stop_new(); // given to it again as ix ends: it starts nothing, and returns
    job_run(&j);
    retry_stop_free(j.stop);
    authclient_link_free(link);
    secrets_for_test(); // its save closed
}

int main(void) {
    heap = alloc_heap();
    struct lang_trio *b = lang_trio_new(59, &spt_rec_records_tables, true);
    for (uint32_t i = 0; i < LANG_TRIO_COPIES; i++) {
        pc_up(&pcs[i], b, i);
    }
    lang_trio_lead(b, 0); // the first leads, so its end is felt
    pc_at(&pcs[0]);
    test_brought();
    test_history();
    test_outside();
    last_started();

    // The first PC off: its member says nothing to the others.
    pc_off(&pcs[0]);
    lang_trio_off(b, 0);
    CHECK(lang_trio_leads(b) == 1U);
    pc_at(&pcs[1]);
    last_resumed();
    test_history_goes_on();
    CHECK(plays_there() == 9);
    test_deleted(); // it brings the outside files again: before the screen is another
    test_followed();
    test_screen_kept();
    test_next_radio();
    test_keeper();

    pc_off(&pcs[1]);
    spt_line_set((struct lang_line){});
    for (uint32_t i = 0; i < LANG_TRIO_COPIES; i++) {
        house_down(&pcs[i].house);
    }
    lang_test_end(b);

    // The app is the process's, and a login to nobody it is still at as the test ends isn't cut short: no leaks.
    alloc_heap_set_default(alloc_process());
    test_job_ends_in_time();
    return check_end("pcs_test");
}

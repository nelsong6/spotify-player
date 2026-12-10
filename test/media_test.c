// The OS's media controls (media.c): each event asks for media_control.rs's request, and the panel
// is given what plays as update_control_metadata gave it. platform's own tests run the controls
// against a bus; here only a bus that isn't there is opened.
#include "../src/media.h"

#include "check.h"

static struct spt_player_request asked(struct platform_media_event e, bool *sent) {
    struct spt_client_request r = {0};
    *sent = spt_media_request(&e, &r, alloc_heap());
    struct spt_player_request p = {0};
    if (*sent) {
        CHECK(r.kind == spt_request_player && r.player.some);
        p = r.player.value;
        r.player.some = false;
    }
    decl_drop(&spt_client_request_decl, &r);
    return p;
}

static enum spt_player_request_kind asked_kind(enum platform_media_action action) {
    bool sent = false;
    struct spt_player_request p = asked((struct platform_media_event){.action = action}, &sent);
    CHECK(sent);
    enum spt_player_request_kind kind = p.kind;
    decl_drop(&spt_player_request_decl, &p);
    return kind;
}

static struct platform_media_event open_uri(const char *uri) {
    return (struct platform_media_event){.action = platform_media_open_uri, .uri = str_from(uri)};
}

static bool ignored(struct platform_media_event e) {
    bool sent = true;
    struct spt_player_request p = asked(e, &sent);
    decl_drop(&spt_player_request_decl, &p);
    return !sent;
}

static void keys_ask_for_the_player(void) {
    CHECK(asked_kind(platform_media_play) == spt_player_resume);
    CHECK(asked_kind(platform_media_pause) == spt_player_pause);
    CHECK(asked_kind(platform_media_toggle) == spt_player_resume_pause);
    CHECK(asked_kind(platform_media_next) == spt_player_next);
    CHECK(asked_kind(platform_media_previous) == spt_player_previous);
    bool sent = false;
    struct spt_player_request p =
        asked((struct platform_media_event){.action = platform_media_set_position, .position_ms = 61500}, &sent);
    CHECK(sent && p.kind == spt_player_seek && p.seek_ms == 61500);
    decl_drop(&spt_player_request_decl, &p);
    // (volume * 100.0) as u8, which saturates
    p = asked((struct platform_media_event){.action = platform_media_set_volume, .volume = 0.426}, &sent);
    CHECK(sent && p.kind == spt_player_volume && p.volume == 42);
    p = asked((struct platform_media_event){.action = platform_media_set_volume, .volume = 3.0}, &sent);
    CHECK(sent && p.volume == 255);
    p = asked((struct platform_media_event){.action = platform_media_set_volume, .volume = -0.5}, &sent);
    CHECK(sent && p.volume == 0);
    // the rest the Rust let pass
    CHECK(ignored((struct platform_media_event){.action = platform_media_stop}));
    CHECK(ignored((struct platform_media_event){.action = platform_media_seek_by, .offset_ms = 10000}));
    CHECK(ignored((struct platform_media_event){.action = platform_media_raise}));
    CHECK(ignored((struct platform_media_event){.action = platform_media_quit}));
}

static void a_uri_starts_its_playback(void) {
    bool sent = false;
    struct spt_player_request p = asked(open_uri("spotify:album:0sNOF9WDwhWunNAHPD3Baj"), &sent);
    CHECK(sent && p.kind == spt_player_start_playback && p.start.some && !p.start.value.is_uris);
    CHECK(spt_context_id_kind(&p.start.value.context) == spt_context_album);
    CHECK(str_eq(spt_context_id_id(&p.start.value.context), STR("0sNOF9WDwhWunNAHPD3Baj")));
    CHECK(!p.shuffle.some);
    decl_drop(&spt_player_request_decl, &p);
    p = asked(open_uri("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M"), &sent);
    CHECK(sent && spt_context_id_kind(&p.start.value.context) == spt_context_playlist);
    decl_drop(&spt_player_request_decl, &p);
    p = asked(open_uri("spotify:show:5CfCWKI5pZ28U0uOzXkDHe"), &sent);
    CHECK(sent && spt_context_id_kind(&p.start.value.context) == spt_context_show);
    decl_drop(&spt_player_request_decl, &p);
    // one track, and anything after its id left out, as split(':') did
    p = asked(open_uri("spotify:track:4iV5W9uYEdYUVa79Axb7Rh:more"), &sent);
    CHECK(sent && p.start.value.is_uris && p.start.value.uris.len == 1);
    CHECK(str_eq(buf_str(&p.start.value.uris.items[0]), STR("spotify:track:4iV5W9uYEdYUVa79Axb7Rh")));
    decl_drop(&spt_player_request_decl, &p);
    p = asked(open_uri("spotify:episode:512ojhOuo1ktJprKbVcKyQ"), &sent);
    CHECK(sent && str_eq(buf_str(&p.start.value.uris.items[0]), STR("spotify:episode:512ojhOuo1ktJprKbVcKyQ")));
    decl_drop(&spt_player_request_decl, &p);
    // what it can't play
    CHECK(ignored(open_uri("spotify:artist:0OdUWJ0sBjDrqHygGUXeCF")));
    CHECK(ignored(open_uri("spotify:track:not-an-id")));
    CHECK(ignored(open_uri("https:track:abc")));
    CHECK(ignored(open_uri("spotify:track")));
}

#define ARTIST(id, name) "{\"id\":\"" id "\",\"name\":\"" name "\"}"

static void the_panel_shows_the_track(void) {
    const char *json =
        "{\"device\":{\"id\":\"d1\",\"is_active\":true,\"name\":\"Den\",\"type\":\"Computer\",\"volume_percent\":40},"
        "\"repeat_state\":\"off\",\"shuffle_state\":false,\"timestamp\":1700000000000,\"progress_ms\":1000,"
        "\"is_playing\":true,\"item\":{\"album\":{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"name\":\"Record\","
        "\"release_date\":\"2001\",\"artists\":[],\"images\":[{\"url\":\"https://i.scdn.co/image/big\"},"
        "{\"url\":\"https://i.scdn.co/image/small\"}]},\"artists\":[" ARTIST("0OdUWJ0sBjDrqHygGUXeCF", "Band") ","
        ARTIST("1OdUWJ0sBjDrqHygGUXeCF", "Guest") "],\"duration_ms\":215000,\"explicit\":false,"
        "\"id\":\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"Song\",\"type\":\"track\"}}";
    struct spt_playback pb;
    struct error err;
    CHECK(spt_playback_read(str_from(json), &pb, alloc_heap(), &err) == status_ok);
    struct buf info, artist, cover;
    buf_init(&info, alloc_heap());
    buf_init(&artist, alloc_heap());
    buf_init(&cover, alloc_heap());
    struct platform_media_metadata md;
    CHECK(spt_media_metadata(&pb, &info, &artist, &cover, &md));
    CHECK(str_eq(buf_str(&info), STR("Song/Record")));
    CHECK(str_eq(md.title, STR("Song")) && str_eq(md.album, STR("Record")));
    CHECK(str_eq(md.artist, STR("Band, Guest")));
    CHECK(md.has_duration && md.duration_ms == 215000);
    CHECK(str_eq(md.cover_url, STR("https://i.scdn.co/image/big")));
    buf_drop(&cover);
    buf_drop(&artist);
    buf_drop(&info);
    spt_playback_drop(&pb);

    // nothing playing shows nothing
    CHECK(spt_playback_read(STR("{\"device\":{\"id\":\"d1\",\"is_active\":true,\"name\":\"Den\",\"type\":"
                                "\"Computer\",\"volume_percent\":40},\"repeat_state\":\"off\",\"shuffle_state\":"
                                "false,\"timestamp\":1,\"progress_ms\":null,\"is_playing\":false,\"item\":null}"),
                            &pb, alloc_heap(), &err) == status_ok);
    buf_init(&info, alloc_heap());
    buf_init(&artist, alloc_heap());
    buf_init(&cover, alloc_heap());
    CHECK(!spt_media_metadata(&pb, &info, &artist, &cover, &md));
    buf_drop(&cover);
    buf_drop(&artist);
    buf_drop(&info);
    spt_playback_drop(&pb);
}

// Controls the OS can't give fail the open, leaving the media closed.
static void no_bus_fails(void) {
    struct spt_media m;
    struct error err;
    CHECK(spt_media_open(&m, nullptr, STR("unix:path=/nowhere/ix-spt-no-bus"), alloc_heap(), &err) != status_ok);
    CHECK(err.text[0] != 0);
    CHECK(m.controls == nullptr);
    spt_media_close(&m);
}

int main(void) {
    keys_ask_for_the_player();
    a_uri_starts_its_playback();
    the_panel_shows_the_track();
    no_bus_fails();
    return check_end("media_test");
}

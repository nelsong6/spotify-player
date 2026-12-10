// The UI state, the playback and the shared screen's wire, in the Rust's serde forms.
#include "../src/player.h"
#include "../src/screen_wire.h"
#include "../src/ui_state.h"

#include "check.h"

#define LIST0 "{\"offset\":0,\"selected\":null}"
#define TABLE0 "{\"offset\":0,\"selected\":null,\"selected_column\":null}"
#define ARTIST "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}"
#define TRACK                                                                                                          \
    "{\"id\":\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"Song\",\"artists\":[" ARTIST "],\"album\":null,\"duration\":"     \
    "{\"secs\":215,\"nanos\":0},\"explicit\":false}"

// A screen with a page of every kind, written as the Rust's serde_json writes it.
static const char *const screen_json =
    "{\"history\":["
    "{\"Library\":{\"state\":{\"playlist_list\":{\"offset\":0,\"selected\":0},\"saved_album_list\":" LIST0
    ",\"followed_artist_list\":" LIST0 ",\"focus\":\"Playlists\",\"playlist_folder_id\":0}}},"
    "{\"Context\":{\"id\":{\"Album\":\"0sNOF9WDwhWunNAHPD3Baj\"},\"context_page_type\":{\"Browsing\":{\"Album\":"
    "\"0sNOF9WDwhWunNAHPD3Baj\"}},\"state\":{\"Album\":{\"track_table\":{\"offset\":0,\"selected\":2,"
    "\"selected_column\":null}}}}},"
    "{\"Context\":{\"id\":null,\"context_page_type\":\"CurrentPlaying\",\"state\":null}},"
    "{\"Context\":{\"id\":null,\"context_page_type\":{\"Browsing\":{\"Tracks\":{\"uri\":\"radio:x\",\"kind\":"
    "\"Song Radio\"}}},\"state\":{\"Artist\":{\"top_track_table\":" TABLE0 ",\"album_table\":" TABLE0
    ",\"related_artist_list\":" LIST0 ",\"liked_track_table\":" TABLE0 ",\"focus\":\"TopTracks\"}}}},"
    "{\"Search\":{\"line_input\":{\"line\":[\"a\",\"\xC3\xA9\"],\"cursor\":2},\"current_query\":\"a\xC3\xA9\","
    "\"state\":{\"track_list\":" LIST0 ",\"album_list\":" LIST0 ",\"artist_list\":" LIST0 ",\"playlist_list\":" LIST0
    ",\"show_list\":" LIST0 ",\"episode_list\":" LIST0 ",\"focus\":\"Tracks\"}}},"
    "{\"Lyrics\":{\"track_uri\":\"spotify:track:4iV5W9uYEdYUVa79Axb7Rh\",\"track\":\"Song\",\"artists\":\"Band\"}},"
    "{\"Browse\":{\"state\":{\"CategoryPlaylistList\":{\"category\":{\"id\":\"pop\",\"name\":\"Pop\"},\"state\":"
    "{\"offset\":0,\"selected\":0}}}}},"
    "{\"Queue\":{\"scroll_offset\":3}},{\"CommandHelp\":{\"scroll_offset\":0}},{\"Logs\":{\"scroll_offset\":0}}],"
    "\"popup\":{\"ArtistList\":[\"Browse\",[" ARTIST "],{\"offset\":0,\"selected\":0}]},"
    "\"visualization\":true,\"ascii_cover\":\"Pulse\"}";

static const char *const popups[] = {
    "{\"Search\":{\"query\":\"abba\"}}",
    "{\"UserPlaylistList\":[{\"AddTrack\":{\"folder_id\":1,\"track_id\":\"4iV5W9uYEdYUVa79Axb7Rh\","
    "\"search_query\":\"\"}}," LIST0 "]}",
    "{\"UserFollowedArtistList\":" LIST0 "}",
    "{\"PcList\":{\"offset\":0,\"selected\":1}}",
    "{\"ActionList\":[{\"Track\":[" TRACK ",[\"AddToQueue\",\"GoToArtist\"]]},{\"offset\":0,\"selected\":0}]}",
    "{\"PlaylistCreate\":{\"name\":{\"line\":[],\"cursor\":0},\"desc\":{\"line\":[\"x\"],\"cursor\":1},"
    "\"current_field\":\"Desc\"}}",
    "{\"ConfirmAction\":{\"message\":\"Delete?\",\"action\":{\"DeleteFromLibrary\":{\"Playlist\":"
    "\"37i9dQZF1DXcBWIGoYBM5M\"}}}}",
    "{\"ConfirmAction\":{\"message\":\"Delete?\",\"action\":{\"DeleteTrackFromPlaylist\":{\"playlist_id\":"
    "\"37i9dQZF1DXcBWIGoYBM5M\",\"track_id\":\"4iV5W9uYEdYUVa79Axb7Rh\"}}}}",
    "{\"CommandPalette\":{\"Failed\":\"fzt.dll is missing\"}}",
    "{\"CommandPalette\":{\"Shown\":{\"rows\":[],\"prompt\":{\"query\":\"\"},\"ui\":{}}}}",
};

static bool text_is(struct buf *b, const char *expected) {
    bool same = str_eq(buf_str(b), str_from(expected));
    if (!same) (void)fprintf(stderr, "  got  %.*s\n  want %s\n", (int)b->len, b->ptr, expected);
    buf_clear(b);
    return same;
}

static bool round_trips(const struct decl_type *type, void *value, const char *json) {
    struct error err;
    if (decl_json_read(type, str_from(json), value, alloc_heap(), &err) != status_ok) {
        (void)fprintf(stderr, "  %s\n", err.text);
        return false;
    }
    struct buf out;
    buf_init(&out, alloc_heap());
    decl_json_write(type, value, decl_json_compact, &out);
    bool same = text_is(&out, json);
    buf_drop(&out);
    return same;
}

static void screen(void) {
    struct spt_screen s = {0};
    CHECK(round_trips(&spt_screen_decl, &s, screen_json));
    CHECK(s.history.len == 10);
    if (s.history.len == 10) {
        CHECK(spt_page_type(&s.history.items[0]) == spt_page_library);
        CHECK(spt_page_type(&s.history.items[5]) == spt_page_lyrics);
        CHECK(spt_page_type(&s.history.items[9]) == spt_page_logs);
        struct buf title;
        buf_init(&title, alloc_heap());
        spt_context_page_title(&s.history.items[1].context.value.context_page_type, &title);
        CHECK(text_is(&title, "Album"));
        spt_context_page_title(&s.history.items[2].context.value.context_page_type, &title);
        CHECK(text_is(&title, "Current Playing"));
        spt_context_page_title(&s.history.items[3].context.value.context_page_type, &title);
        CHECK(text_is(&title, "Radio"));
        buf_drop(&title);

        // the album page's table is focused, at its third row
        size_t id = 0;
        CHECK(spt_page_selected(&s.history.items[1], &id) && id == 2);
        // the search page's focus moves on through its lists, and back to the input
        struct spt_page *search = &s.history.items[4];
        spt_page_focus_next(search);
        CHECK(search->search.value.state.focus == spt_search_focus_albums);
        CHECK(spt_page_selected(search, &id) && id == 0);
        spt_page_focus_previous(search);
        spt_page_focus_previous(search);
        CHECK(search->search.value.state.focus == spt_search_focus_input);
        CHECK(!spt_page_selected(search, &id));
        // the artist page's focus goes to its liked songs after its top tracks
        spt_page_focus_next(&s.history.items[3]);
        CHECK(s.history.items[3].context.value.state.value.artist.value.focus == spt_artist_focus_liked_songs);
        // a scroll page's selection is its offset
        spt_page_select(&s.history.items[7], 7);
        CHECK(s.history.items[7].queue.value.scroll_offset == 7);
        CHECK(!spt_page_eq(&s.history.items[8], &s.history.items[9]));
    }
    CHECK(s.popup.some && s.popup.value.artist_list.some);
    if (s.popup.some) {
        CHECK(spt_popup_list(&s.popup.value) == &s.popup.value.artist_list.value.t.list);
    }
    decl_drop(&spt_screen_decl, &s);

    for (size_t i = 0; i < sizeof popups / sizeof popups[0]; i++) {
        struct spt_popup p = {0};
        CHECK(round_trips(&spt_popup_decl, &p, popups[i]));
        CHECK(spt_popup_is_set(&p));
        decl_drop(&spt_popup_decl, &p);
    }
    struct spt_popup p = {0};
    struct error err;
    CHECK(decl_json_read(&spt_popup_decl, str_from(popups[4]), &p, alloc_heap(), &err) == status_ok);
    if (p.action_list.some) {
        size_t n = 0;
        const enum spt_action *actions = spt_action_item_actions(&p.action_list.value.t.item, &n);
        CHECK(n == 2 && actions[1] == spt_action_go_to_artist);
        CHECK(str_eq(spt_action_item_name(&p.action_list.value.t.item), STR("Song")));
    }
    decl_drop(&spt_popup_decl, &p);
    // a tuple of the wrong length is refused
    CHECK(decl_json_read(&spt_popup_decl, STR("{\"ArtistList\":[\"Browse\"]}"), &p, alloc_heap(), &err) !=
          status_ok);
}

static void ui(void) {
    struct spt_ui_state ui;
    spt_ui_state_init(&ui, alloc_heap());
    CHECK(spt_page_type(spt_ui_current_page(&ui)) == spt_page_library);
    CHECK(!spt_ui_has_focused_popup(&ui));
    spt_ui_new_search_popup(&ui);
    CHECK(!spt_ui_has_focused_popup(&ui));
    CHECK(spt_ui_search_query(&ui).len == 0);
    // the search popup selected the library's first playlist, so a new library page differs
    struct spt_page page;
    spt_page_new_library(&page);
    spt_ui_new_page(&ui, &page);
    CHECK(ui.screen.history.len == 2 && !ui.screen.popup.some);
    // the page shown isn't opened again
    spt_page_new_library(&page);
    spt_ui_new_page(&ui, &page);
    CHECK(ui.screen.history.len == 2);
    struct spt_context_id id;
    spt_context_id_set(&id, spt_context_playlist, STR("37i9dQZF1DXcBWIGoYBM5M"), alloc_heap());
    spt_page_new_context(&page, true, &id, alloc_heap());
    spt_ui_new_page(&ui, &page);
    CHECK(ui.screen.history.len == 3);
    spt_page_new_scroll(&page, spt_page_queue);
    spt_ui_new_page(&ui, &page);
    CHECK(ui.screen.history.len == 4);
    ui.local_popup = spt_popup_info;
    CHECK(spt_ui_has_focused_popup(&ui) && !spt_ui_takes_mouse(&ui));
    spt_ui_close_popup(&ui);
    CHECK(spt_ui_takes_mouse(&ui));
    CHECK(spt_orientation_from_size(200, 50) == spt_orientation_horizontal);
    CHECK(spt_orientation_from_size(100, 50) == spt_orientation_vertical);
    decl_drop(&spt_context_id_decl, &id);
    spt_ui_state_drop(&ui);
}

static void line_input(void) {
    struct spt_line_input in = {0};
    struct buf text;
    buf_init(&text, alloc_heap());
    CHECK(spt_line_input_key(&in, spt_input_backspace, STR(""), alloc_heap()) == spt_input_ack);
    CHECK(spt_line_input_key(&in, spt_input_char, STR("b"), alloc_heap()) == spt_input_text_changed);
    CHECK(spt_line_input_key(&in, spt_input_left, STR(""), alloc_heap()) == spt_input_cursor_moved);
    CHECK(spt_line_input_key(&in, spt_input_char, STR("\xC3\xA9"), alloc_heap()) == spt_input_text_changed);
    CHECK(spt_line_input_key(&in, spt_input_right, STR(""), alloc_heap()) == spt_input_cursor_moved);
    CHECK(spt_line_input_key(&in, spt_input_right, STR(""), alloc_heap()) == spt_input_ack);
    spt_line_input_text(&in, &text);
    CHECK(text_is(&text, "\xC3\xA9" "b"));
    CHECK(spt_line_input_key(&in, spt_input_backspace, STR(""), alloc_heap()) == spt_input_text_changed);
    spt_line_input_text(&in, &text);
    CHECK(text_is(&text, "\xC3\xA9"));
    spt_line_input_set(&in, STR("h\xC3\xA9llo"), alloc_heap());
    CHECK(in.line.len == 5 && in.cursor == 0);
    decl_drop(&spt_line_input_decl, &in);
    buf_drop(&text);
}

static void playback(void) {
    const char *json = "{\"device\":{\"id\":\"d1\",\"is_active\":true,\"is_private_session\":false,\"is_restricted\":"
                       "false,\"name\":\"Den\",\"type\":\"Computer\",\"volume_percent\":40},\"repeat_state\":"
                       "\"context\",\"shuffle_state\":true,\"context\":{\"uri\":\"spotify:user:someone:playlist:"
                       "37i9dQZF1DXcBWIGoYBM5M\",\"href\":\"\",\"external_urls\":{},\"type\":\"playlist\"},"
                       "\"timestamp\":1700000000000,\"progress_ms\":1000,\"is_playing\":true,\"item\":{\"album\":"
                       "{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"name\":\"Record\",\"release_date\":\"2001\",\"artists\":"
                       "[]},\"artists\":[" ARTIST "],\"duration_ms\":215000,\"explicit\":false,\"id\":"
                       "\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"Song\",\"type\":\"track\"},"
                       "\"currently_playing_type\":\"track\",\"actions\":{\"disallows\":{}}}";
    struct spt_player_state p;
    spt_player_state_init(&p, alloc_heap());
    struct spt_playback pb;
    struct error err;
    CHECK(spt_playback_read(str_from(json), &pb, alloc_heap(), &err) == status_ok);
    spt_player_set_playback(&p, true, &pb, 5000);
    CHECK(spt_player_is_playing(&p));
    int64_t ms = 0;
    CHECK(spt_player_progress_ms(&p, 7500, &ms) && ms == 3500);
    const struct spt_playable *item = spt_player_currently_playing(&p);
    CHECK(item != nullptr && item->kind == spt_playable_track);
    if (item != nullptr) CHECK(str_eq(buf_str(&item->uri), STR("spotify:track:4iV5W9uYEdYUVa79Axb7Rh")));
    struct spt_context_id id;
    CHECK(spt_player_playing_context(&p, &id, alloc_heap()));
    CHECK(spt_context_id_kind(&id) == spt_context_playlist);
    decl_drop(&spt_context_id_decl, &id);
    // the buffered metadata wins
    struct spt_playback_metadata m;
    CHECK(spt_player_metadata(&p, &m, alloc_heap()) && m.repeat_state == spt_repeat_context && m.volume == 40);
    p.has_buffered = true;
    p.buffered = m;
    p.buffered.is_playing = false;
    CHECK(!spt_player_is_playing(&p));
    CHECK(spt_playback_read(STR("{\"device\":{}}"), &pb, alloc_heap(), &err) != status_ok);

    struct spt_queue q;
    CHECK(spt_queue_read(STR("{\"currently_playing\":null,\"queue\":[{\"type\":\"episode\",\"name\":\"Ep\"},"
                             "{\"type\":\"track\",\"name\":\"Local\",\"id\":null}]}"),
                         &q, alloc_heap(), &err) == status_ok);
    CHECK(q.len == 2 && q.items[1].kind == spt_playable_unknown && str_eq(buf_str(&q.items[1].name), STR("Local")));
    spt_player_set_queue(&p, true, &q);
    spt_player_state_drop(&p);
}

static void wire(void) {
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_to_session_take(&out, STR("den"));
    CHECK(text_is(&out, "{\"take\":{\"pc\":\"den\"}}\n"));
    spt_to_session_screen(&out, STR("den"), STR("{\"visualization\":true}"));
    CHECK(text_is(&out, "{\"screen\":{\"pc\":\"den\",\"screen\":{\"visualization\":true}}}\n"));
    spt_to_session_follow(&out);
    CHECK(text_is(&out, "\"follow\"\n"));
    buf_drop(&out);

    struct spt_from_session m = {0};
    struct error err;
    CHECK(decl_json_read(&spt_from_session_decl,
                         STR("{\"controller\":\"den\",\"screen\":null,\"pcs\":[{\"id\":\"den\",\"name\":\"Den\","
                             "\"muted\":false}],\"playback\":{\"playback\":null,\"queue\":null,\"at_ms\":5},"
                             "\"problems\":[{\"kind\":\"no_player\",\"text\":\"x\",\"since_ms\":1,"
                             "\"until_ms\":null}]}"),
                         &m, alloc_heap(), &err) == status_ok);
    CHECK(m.controller.some && !m.screen.some && m.pcs.len == 1 && m.playback.some && m.problems.len == 1);
    struct spt_session_playback sp = {0};
    CHECK(decl_json_read(&spt_session_playback_decl, buf_str(&m.playback.value), &sp, alloc_heap(), &err) ==
          status_ok);
    CHECK(sp.at_ms == 5 && !sp.left_off && !sp.playback.some);
    decl_drop(&spt_session_playback_decl, &sp);
    decl_drop(&spt_from_session_decl, &m);
    // a session that has never seen a PC sends only its defaults
    CHECK(decl_json_read(&spt_from_session_decl, STR("{\"controller\":null,\"screen\":null}"), &m, alloc_heap(),
                         &err) == status_ok);
    decl_drop(&spt_from_session_decl, &m);
}

int main(void) {
    screen();
    ui();
    line_input();
    playback();
    wire();
    return check_end("ui_state_test");
}

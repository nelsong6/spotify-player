// The model: ids, the cache files' serde forms, the Web API's conversions and the displays.
#include "../src/model.h"

#include "check.h"
#include "yyjson.h"

static bool text_is(struct buf *b, const char *expected) {
    bool same = str_eq(buf_str(b), str_from(expected));
    if (!same) (void)fprintf(stderr, "  got \"%.*s\", want \"%s\"\n", (int)b->len, b->ptr, expected);
    buf_clear(b);
    return same;
}

// A value read from JSON and written back is the same JSON.
static bool round_trips(const struct decl_type *type, const char *json) {
    void *value = alloc_grab_zeroed(alloc_heap(), 1, type->size, type->align, ALLOC_SITE);
    struct error err;
    bool ok = decl_json_read(type, str_from(json), value, alloc_heap(), &err) == status_ok;
    if (!ok) (void)fprintf(stderr, "  %s\n", err.text);
    struct buf out;
    buf_init(&out, alloc_heap());
    if (ok) {
        decl_json_write(type, value, decl_json_compact, &out);
        ok = text_is(&out, json);
        decl_drop(type, value);
    }
    buf_drop(&out);
    alloc_drop(alloc_heap(), value, 1, type->size, type->align, ALLOC_SITE);
    return ok;
}

static bool fails_with(const struct decl_type *type, const char *json, const char *words) {
    void *value = alloc_grab_zeroed(alloc_heap(), 1, type->size, type->align, ALLOC_SITE);
    struct error err;
    bool failed = decl_json_read(type, str_from(json), value, alloc_heap(), &err) != status_ok;
    if (!failed) decl_drop(type, value);
    alloc_drop(alloc_heap(), value, 1, type->size, type->align, ALLOC_SITE);
    if (failed && str_find(error_text(&err), str_from(words)) >= error_text(&err).len) {
        (void)fprintf(stderr, "  error \"%s\" lacks \"%s\"\n", err.text, words);
        return false;
    }
    return failed;
}

static void ids(void) {
    struct buf b;
    buf_init(&b, alloc_heap());
    spt_id_uri(&b, spt_id_track, STR("4iV5W9uYEdYUVa79Axb7Rh"));
    CHECK(text_is(&b, "spotify:track:4iV5W9uYEdYUVa79Axb7Rh"));
    str id = {0};
    CHECK(spt_id_parse(spt_id_album, STR("spotify:album:0sNOF9WDwhWunNAHPD3Baj"), &id));
    CHECK(str_eq(id, STR("0sNOF9WDwhWunNAHPD3Baj")));
    CHECK(spt_id_parse(spt_id_album, STR("0sNOF9WDwhWunNAHPD3Baj"), &id));
    CHECK(!spt_id_parse(spt_id_album, STR("spotify:track:0sNOF9WDwhWunNAHPD3Baj"), &id));
    // a user id may hold any characters but a colon
    CHECK(spt_id_is_valid(spt_id_user, STR("some.one_42")));
    CHECK(!spt_id_is_valid(spt_id_track, STR("not-base62")));
    // an id in a cache file is the bare id, and a URI of the wrong type is refused
    CHECK(round_trips(&spt_artist_decl, "{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}"));
    CHECK(fails_with(&spt_artist_decl, "{\"id\":\"spotify:album:0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"B\"}",
                     "InvalidType"));
    buf_drop(&b);
}

static void serde_forms(void) {
    // Duration is {secs, nanos}, added_at isn't written, and the album type is snake_case
    CHECK(round_trips(&spt_track_decl,
                      "{\"id\":\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"Song\",\"artists\":[{\"id\":"
                      "\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"Band\"}],\"album\":{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\","
                      "\"release_date\":\"2001-02-03\",\"name\":\"Record\",\"artists\":[],\"typ\":\"compilation\","
                      "\"added_at\":0},\"duration\":{\"secs\":215,\"nanos\":500000000},\"explicit\":true}"));
    // the owner is a tuple, and the folder id defaults
    CHECK(round_trips(&spt_playlist_decl,
                      "{\"id\":\"37i9dQZF1DXcBWIGoYBM5M\",\"collaborative\":false,\"name\":\"Mix\",\"owner\":"
                      "[\"Some One\",\"someone\"],\"desc\":\"\",\"current_folder_id\":0,\"snapshot_id\":\"abc\"}"));
    // a folder item is externally tagged
    CHECK(round_trips(&spt_playlist_folder_item_decl,
                      "{\"Folder\":{\"name\":\"Rock\",\"current_id\":0,\"target_id\":1}}"));
    struct spt_duration d = spt_duration_from_ms(61500);
    CHECK(d.secs == 61 && d.nanos == 500000000);
    CHECK(spt_duration_ms(d) == 61500);
}

static void displays(void) {
    struct buf b;
    buf_init(&b, alloc_heap());
    struct spt_track t = {0};
    struct error err;
    CHECK(decl_json_read(&spt_track_decl,
                         STR("{\"id\":\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"Song\",\"artists\":[{\"id\":"
                             "\"0OdUWJ0sBjDrqHygGUXeCF\",\"name\":\"A\"},{\"id\":\"1OdUWJ0sBjDrqHygGUXeCF\",\"name\":"
                             "\"B\"}],\"album\":{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"release_date\":\"2001-02-03\","
                             "\"name\":\"Record\",\"artists\":[],\"typ\":null,\"added_at\":0},\"duration\":{\"secs\":"
                             "215,\"nanos\":0},\"explicit\":true}"),
                         &t, alloc_heap(), &err) == status_ok);
    spt_track_artists_info(&b, &t);
    CHECK(text_is(&b, "A, B"));
    spt_track_display_name(&b, &t, STR("(E)"));
    CHECK(text_is(&b, "Song (E)"));
    spt_play_time(&b, 3723);
    CHECK(text_is(&b, "1h 2m 3s"));
    decl_drop(&spt_track_decl, &t);
    buf_drop(&b);
}

static void web_api(void) {
    // a playlist item whose track was relinked plays under the linked id
    const char *json = "{\"added_at\":\"2024-05-06T07:08:09Z\",\"track\":{\"type\":\"track\",\"id\":"
                       "\"4iV5W9uYEdYUVa79Axb7Rh\",\"name\":\"Song\",\"artists\":[{\"id\":\"0OdUWJ0sBjDrqHygGUXeCF\","
                       "\"name\":\"Band\"}],\"album\":{\"id\":\"0sNOF9WDwhWunNAHPD3Baj\",\"name\":\"Record\","
                       "\"release_date\":\"2001\",\"artists\":[],\"album_type\":\"ALBUM\"},\"duration_ms\":1500,"
                       "\"explicit\":false,\"linked_from\":{\"id\":\"5iV5W9uYEdYUVa79Axb7Rh\"}}}";
    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    CHECK(doc != nullptr);
    struct spt_track t = {0};
    CHECK(spt_track_from_item(yyjson_doc_get_root(doc), &t, alloc_heap()));
    CHECK(str_eq(buf_str(&t.id.id), STR("5iV5W9uYEdYUVa79Axb7Rh")));
    CHECK(t.duration.secs == 1 && t.duration.nanos == 500000000);
    CHECK(t.added_at == 1714979289);
    CHECK(t.album.some && t.album.value.typ.some && t.album.value.typ.value == spt_album_type_album);
    decl_drop(&spt_track_decl, &t);
    yyjson_doc_free(doc);

    int64_t secs = 0;
    CHECK(spt_rfc3339_seconds(STR("1970-01-02T00:00:00+01:00"), &secs) && secs == 82800);
    CHECK(spt_rfc3339_seconds(STR("2024-02-29 12:00:00.5Z"), &secs) && secs == 1709208000);
    CHECK(!spt_rfc3339_seconds(STR("yesterday"), &secs));

    struct buf b;
    buf_init(&b, alloc_heap());
    spt_strip_html(&b, STR("<a href=\"x\">Rock &amp; roll</a> &#39;n&#x27; more"));
    CHECK(text_is(&b, "Rock & roll 'n' more"));
    buf_drop(&b);
}

int main(void) {
    ids();
    serde_forms();
    displays();
    web_api();
    return check_end("model_test");
}

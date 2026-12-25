// What spt-session kept outside ix, from the files a release brought (ix/wad's wad_born.h), put in spotify-player's
// database (spotify_player.h's spt_session_born): history.db's plays, the oldest first, then the last session, the shared
// screen and the kept playlists' marks. Each piece is asked again once it is put, so that what is said to be there was
// read back and compared, record by record. Last its two sign-ins, which no release brings: they start it.
#include "asks.h"
#include "spotify_player.h"
#include "utils.h"

#include <platform.h>
#include <secrets/declare.h>
#include <wad_born.h>

#include "history/calls.h"

enum born_type : uint8_t { born_plays, born_last, born_screen, born_kept };

struct born_loading {
    enum born_type type;
    struct wad_born_came *came;
};

// The records of a piece, each decoded into its place in ask. count is at least 1.
STATUS static enum status born_ask_of(struct allocator *a, enum born_type type, const struct wad_born_record *records,
                                      size_t count, struct spt_rec_bring_outside_ask *ask, struct error *err) {
    enum status s = status_ok;
    switch (type) {
    case born_plays:
        ask->plays.items = ALLOC(a, struct spt_rec_play_at, count);
        for (; ask->plays.len < count && s == status_ok; ask->plays.len++) {
            const struct wad_born_record *r = &records[ask->plays.len];
            struct spt_rec_play *play = lang_new(a, &spt_rec_play_desc);
            ask->plays.items[ask->plays.len] = (struct spt_rec_play_at){.key = r->key, .play = play};
            s = lang_decode(a, &spt_rec_play_desc, r->bytes, play, err);
        }
        break;
    case born_last:
        ask->last.items = ALLOC(a, struct spt_rec_last_session, count);
        for (; ask->last.len < count && s == status_ok; ask->last.len++) {
            ask->last.items[ask->last.len] = (struct spt_rec_last_session){};
            s = lang_decode(a, &spt_rec_last_session_desc, records[ask->last.len].bytes, &ask->last.items[ask->last.len], err);
        }
        break;
    case born_screen:
        ask->screen.items = ALLOC(a, struct spt_rec_screen, count);
        for (; ask->screen.len < count && s == status_ok; ask->screen.len++) {
            ask->screen.items[ask->screen.len] = (struct spt_rec_screen){};
            s = lang_decode(a, &spt_rec_screen_desc, records[ask->screen.len].bytes, &ask->screen.items[ask->screen.len], err);
        }
        break;
    case born_kept:
        ask->kept.items = ALLOC(a, struct spt_rec_kept_at, count);
        for (; ask->kept.len < count && s == status_ok; ask->kept.len++) {
            const struct wad_born_record *r = &records[ask->kept.len];
            struct spt_rec_kept_playlist *kept = lang_new(a, &spt_rec_kept_playlist_desc);
            ask->kept.items[ask->kept.len] = (struct spt_rec_kept_at){.id = r->key, .kept = kept};
            s = lang_decode(a, &spt_rec_kept_playlist_desc, r->bytes, kept, err);
        }
        break;
    }
    return s;
}

// What a record of a piece is called, where ix's own is kept.
static void born_named(enum born_type type, str key, struct buf *out) {
    switch (type) {
    case born_plays: buf_format(out, "play %.*s", (int)key.len, key.ptr); break;
    case born_last: buf_put(out, STR("the last session")); break;
    case born_screen: buf_put(out, STR("the shared screen")); break;
    case born_kept: buf_format(out, "the kept playlist %.*s", (int)key.len, key.ptr); break;
    }
}

STATUS static enum status born_put(void *ctx, const struct wad_born_record *records, size_t count, struct error *err) {
    const struct born_loading *b = ctx;
    struct alloc_arena arena;
    alloc_arena_init(&arena, alloc_heap());
    struct spt_rec_bring_outside_ask ask = {};
    enum status s = born_ask_of(&arena.allocator, b->type, records, count, &ask, err);
    if (s == status_ok) {
        struct spt_rec_brought_outside in = {}, back = {};
        s = spt_outside_ask(&ask, &in, err);
        s = s == status_ok ? spt_outside_ask(&ask, &back, err) : s;
        if (s == status_ok && (back.put != 0 || back.same + back.kept.len != count)) {
            error_set(err, "%zu records were put, and read back %llu of them aren't there", count,
                      (unsigned long long)back.put);
            s = status_failed;
        }
        if (s == status_ok) {
            b->came->records += count;
            b->came->put += (size_t)in.put;
            b->came->same += (size_t)in.same;
            for (size_t i = 0; i < in.kept.len; i++) {
                struct buf named; // a piece is of one type: a place in the ask is one in records
                buf_init(&named, &arena.allocator);
                born_named(b->type, records[in.kept.items[i]].key, &named);
                wad_born_kept(b->came, buf_str(&named), STR("differs"));
            }
        }
        lang_clear(alloc_heap(), &spt_rec_brought_outside_desc, &in);
        lang_clear(alloc_heap(), &spt_rec_brought_outside_desc, &back);
    }
    alloc_arena_finish(&arena);
    return s;
}

#define BORN_SECRETS(ONE, EACH)                                                                                        \
    ONE(credentials, "spotify-player/credentials")                                                                     \
    ONE(token, "spotify-player/web-api-token")
SECRETS_DECLARE(born, "spotify-player", BORN_SECRETS);

// The sign-ins, which whoever moves the session into ix lays in this PC's memory (ix/secrets' secrets_laid_take). It isn't
// done before ix has both: ix/wad then asks again each minute, so they, and the records before them, may be laid while ix
// runs.
STATUS static enum status born_sign_ins(struct error *err) {
    size_t laid = 0;
    struct secrets_version version;
    if (secrets_laid_take(STR("spotify-player/"), &laid, err) != status_ok) return status_failed;
    if (!secrets_has(born_secret_credentials, &version) || !secrets_has(born_secret_token, &version)) {
        error_set(err, "the Spotify session's sign-in isn't here yet");
        return status_failed;
    }
    return status_ok;
}

enum status spt_born_records(str born, struct wad_born_came *came, struct error *err) {
    static const struct {
        const char *name;
        enum born_type type;
    } types[] = {{WAD_BORN_SPT_PLAY, born_plays},
                 {WAD_BORN_SPT_LAST_SESSION, born_last},
                 {WAD_BORN_SPT_SCREEN, born_screen},
                 {WAD_BORN_SPT_KEPT_PLAYLIST, born_kept}};
    enum status s = status_ok;
    for (size_t t = 0; t < sizeof types / sizeof types[0] && s == status_ok; t++) {
        struct born_loading b = {.type = types[t].type, .came = came};
        struct buf path;
        buf_init(&path, alloc_heap());
        platform_path_join(&path, born, str_from(types[t].name));
        s = wad_born_load(buf_str(&path), born_put, &b, err);
        buf_drop(&path);
    }
    return s;
}

enum status spt_session_born(str born, struct wad_born_came *came, struct error *err) {
    const enum status s = spt_born_records(born, came, err);
    if (!SPT_OWN_SESSION || s != status_ok) return s;
    if (came->records > 0) { // ix/wad says it only once the sign-ins are in too
        spt_log(spt_log_info, "What spt-session kept is in ix: %zu records, %zu put, %zu the same, %zu of ix's own kept",
                came->records, came->put, came->same, came->kept);
    }
    return born_sign_ins(err);
}

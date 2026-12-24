// The relay over the PCs' link (src/relay.c and src/relay_serve.c, SES-1020's P13): one link in this process, which
// answers its own PC, stands for the PC holding the session and the PC asking it. What Spotify says is made up.
//
// - each request reaches the session's part for it, and its answer the PC: Spotify's own refusals with their status,
//   the session's failures with their reason, a cover's bytes as they are;
// - while no PC holds the session, or its PC runs it no more, a request waits for the next holder, and gives up in
//   time; one the session may have done isn't sent twice;
// - a refusal for the rate limit says how long, and the PC asks again after it;
// - what the session makes of Spotify's lyrics and stations, and which covers it fetches.
#include "check.h"
#include "library.h"
#include "platform/core.h"
#include "platform/test_waited.h"
#include "problem.h"
#include "relay.h"
#include "relay_serve.h"
#include "relay_spotify.h"
#include "web_api.h"

#include <stdatomic.h>

static bool has(str in, const char *text) {
    return str_find(in, str_from(text)) < in.len;
}

// Whether a call went through, saying why not when it didn't.
static bool said(enum status s, const struct error *err) {
    if (s != status_ok) (void)fprintf(stderr, "failed: %s\n", err->text);
    return s == status_ok;
}

// --- The session, made up

static struct {
    struct authclient_link *link;
    _Atomic int unheld;    // how many more times no PC holds the session
    _Atomic int gone;      // how many more calls find it no longer here
    _Atomic int web_calls; // the Web API calls that reached it
    _Atomic int busy;      // how many more of them Spotify's rate limit refuses, for a second
    _Atomic int refreshes;
    struct buf asked;      // the last one: "PUT me/player/volume {...}"
} session;

static str where(void *ctx, struct retry_stop *stop) {
    (void)stop;
    (void)ctx;
    if (atomic_load(&session.unheld) > 0) {
        atomic_fetch_sub(&session.unheld, 1);
        return STR("");
    }
    return STR("one");
}

static bool hook_live(void *ctx) {
    (void)ctx;
    if (atomic_load(&session.gone) == 0) return true;
    atomic_fetch_sub(&session.gone, 1);
    return false;
}

STATUS static enum status hook_web(void *ctx, str method, str endpoint, const str *json, struct buf *out,
                                 struct librespot_web_refusal *refusal, struct error *err) {
    (void)ctx;
    atomic_fetch_add(&session.web_calls, 1);
    if (atomic_load(&session.busy) > 0) {
        atomic_fetch_sub(&session.busy, 1);
        *refusal = (struct librespot_web_refusal){.status = 429, .has_retry_after = true, .retry_after_s = 1};
        error_set(err, "Response status code: 429 Too Many Requests: made up");
        return status_failed;
    }
    buf_clear(&session.asked);
    buf_format(&session.asked, "%.*s %.*s %.*s", (int)method.len, method.ptr, (int)endpoint.len, endpoint.ptr,
               json != nullptr ? (int)json->len : 0, json != nullptr ? json->ptr : "");
    if (str_eq(endpoint, STR("playlists/none"))) {
        error_set(err, "Response status code: 404 Not Found");
        return status_failed;
    }
    if (str_eq(endpoint, STR("broken"))) {
        error_set(err, "the Web API's token has no refresh token");
        return status_failed;
    }
    buf_put(out, STR("{\"id\":\"someone\",\n\"product\":\"premium\"}"));
    return status_ok;
}

static void hook_refresh(void *ctx) {
    (void)ctx;
    atomic_fetch_add(&session.refreshes, 1);
}

static bool hook_mute(void *ctx, str pc, bool muted) {
    (void)ctx;
    return muted && str_eq(pc, STR("two"));
}

STATUS static enum status hook_resume(void *ctx, struct error *err) {
    (void)ctx;
    error_set(err, "nothing to resume");
    return status_failed;
}

STATUS static enum status hook_lyrics(void *ctx, str track_id, struct buf *out, struct error *err) {
    (void)ctx, (void)err;
    buf_put(out, str_eq(track_id, STR("sung")) ? STR("[[0,\"\"],[1500,\"a line\"]]") : STR("null"));
    return status_ok;
}

STATUS static enum status hook_radio(void *ctx, str seed_uri, struct buf *out, struct error *err) {
    (void)ctx, (void)err;
    if (str_eq(seed_uri, STR("spotify:track:seed"))) buf_put(out, STR("[\"a\",\"b\"]"));
    return status_ok;
}

STATUS static enum status hook_image(void *ctx, str query, struct buf *out, struct error *err) {
    (void)ctx, (void)err;
    if (str_eq(query, STR("url=https%3A%2F%2Fi.scdn.co%2Fimage%2Fab"))) buf_put(out, STR("\xFF\xD8\n\0\n"));
    return status_ok;
}

static struct spt_relay relay_to_session(void) {
    struct spt_relay r;
    spt_relay_init_own(&r, (struct spt_cast_session){.link = session.link, .where = where}, alloc_heap());
    r.reconnect_ms = 2000;
    r.reconnect_interval_ms = 50;
    return r;
}

// --- The requests

static void the_web_api(struct spt_relay *r) {
    struct spt_relay_answer answer;
    struct error err;
    if (said(spt_relay_send(r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err), &err)) {
        CHECK(answer.status == 200 && str_eq(buf_str(&answer.status_line), STR("200 OK")));
        CHECK(str_eq(buf_str(&answer.body), STR("{\"id\":\"someone\",\n\"product\":\"premium\"}")));
        spt_relay_answer_drop(&answer);
    }
    CHECK(str_eq(buf_str(&session.asked), STR("GET me/ ")));
    const str json = STR("{\"uris\":[\"spotify:track:a\"]}");
    if (said(spt_relay_send(r, STR("PUT"), STR("/v1/me/player/play?device_id=d"), &json, &answer, &err), &err)) {
        spt_relay_answer_drop(&answer);
    }
    CHECK(str_eq(buf_str(&session.asked), STR("PUT me/player/play?device_id=d {\"uris\":[\"spotify:track:a\"]}")));
    // Spotify's own refusal, and a failure of the session's own
    if (said(spt_relay_send(r, STR("GET"), STR("/v1/playlists/none"), nullptr, &answer, &err), &err)) {
        CHECK(answer.status == 404 && str_eq(buf_str(&answer.status_line), STR("404 Not Found")));
        spt_relay_answer_drop(&answer);
    }
    if (said(spt_relay_send(r, STR("GET"), STR("/v1/broken"), nullptr, &answer, &err), &err)) {
        CHECK(answer.status == 502 && has(buf_str(&answer.body), "no refresh token"));
        spt_relay_answer_drop(&answer);
    }
    if (said(spt_relay_send(r, STR("GET"), STR("/elsewhere"), nullptr, &answer, &err), &err)) {
        CHECK(answer.status == 404);
        spt_relay_answer_drop(&answer);
    }
}

// Refused for the rate limit: the PC is told how long, waits that out and asks again; a PC that ends doesn't wait.
static void a_rate_limit(struct spt_relay *r) {
    struct spt_relay_answer answer;
    struct error err;
    atomic_store(&session.busy, 1);
    if (said(spt_relay_send(r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err), &err)) {
        CHECK(answer.status == 429 && str_eq(buf_str(&answer.status_line), STR("429 Too Many Requests")));
        CHECK(answer.has_retry_after && answer.retry_after_s == 1);
        spt_relay_answer_drop(&answer);
    }
    struct spt_web web = {.relay = r, .a = alloc_heap()};
    struct buf out;
    buf_init(&out, alloc_heap());
    atomic_store(&session.busy, 1);
    const int before = atomic_load(&session.web_calls);
    const uint64_t start = platform_timer_ms();
    CHECK(said(spt_web_get(&web, STR("me/"), &out, &err), &err));
    CHECK(out.len > 0 && platform_timer_ms() - start >= 1900 && atomic_load(&session.web_calls) == before + 2);
    atomic_store(&session.busy, 1);
    retry_stop_now(r->stop);
    CHECK(spt_web_get(&web, STR("me/"), &out, &err) != status_ok && has(error_text(&err), "rate limit"));
    buf_drop(&out);
}

static void the_sessions_own(struct spt_relay *r) {
    struct error err;
    CHECK(said(spt_relay_mute(r, STR("two"), true, &err), &err));
    CHECK(spt_relay_mute(r, STR("three"), true, &err) != status_ok);
    CHECK(str_eq(error_text(&err), STR("three isn't playing the session")));
    CHECK(spt_relay_resume(r, &err) != status_ok);
    CHECK(str_eq(error_text(&err), STR("nothing to resume")));
    CHECK(said(spt_relay_refresh(r, &err), &err));
    CHECK(atomic_load(&session.refreshes) == 1);

    struct spt_lyrics lyrics;
    if (said(spt_relay_lyrics(r, STR("sung"), &lyrics, &err), &err)) {
        CHECK(!lyrics.none && lyrics.lines.len == 2 && lyrics.lines.items[1].start_ms == 1500);
        decl_drop(&spt_lyrics_decl, &lyrics);
    }
    if (said(spt_relay_lyrics(r, STR("wordless"), &lyrics, &err), &err)) {
        CHECK(lyrics.none);
        decl_drop(&spt_lyrics_decl, &lyrics);
    }
    struct spt_radio_ids ids;
    if (said(spt_relay_radio(r, STR("spotify:track:seed"), &ids, &err), &err)) {
        CHECK(ids.ids.len == 2 && str_eq(buf_str(&ids.ids.items[1]), STR("b")));
        decl_drop(&spt_radio_ids_decl, &ids);
    }
    struct buf image;
    buf_init(&image, alloc_heap());
    if (said(spt_relay_image(r, STR("https://i.scdn.co/image/ab"), &image, &err), &err)) {
        CHECK(str_eq(buf_str(&image), STR("\xFF\xD8\n\0\n")));
    }
    buf_drop(&image);
}

// The session moving: no holder for a moment, then a PC it has just left, then the next holder.
static void a_handover(struct spt_relay *r) {
    atomic_store(&session.unheld, 2);
    atomic_store(&session.gone, 2);
    const int before = atomic_load(&session.web_calls);
    struct spt_relay_answer answer;
    struct error err;
    const str json = STR("{}");
    if (said(spt_relay_send(r, STR("POST"), STR("/v1/me/player/next"), &json, &answer, &err), &err)) {
        CHECK(answer.status == 200);
        spt_relay_answer_drop(&answer);
    }
    CHECK(atomic_load(&session.web_calls) == before + 1); // once, by the holder that has it
}

static void out_of_reach(struct spt_relay *r) {
    r->reconnect_ms = 300;
    atomic_store(&session.unheld, 1'000'000);
    struct spt_relay_answer answer;
    struct error err;
    struct platform_waited waited;
    const uint64_t start = platform_timer_ms();
    platform_waited_begin(&waited);
    CHECK(spt_relay_send(r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err) != status_ok);
    const uint64_t waited_ms = platform_waited_end(&waited);
    CHECK(has(error_text(&err), "gave up on the session") && has(error_text(&err), "no PC holds the session"));
    // At least by the clock, which a busy PC only lengthens; at most by what it waited.
    CHECK(platform_timer_ms() - start >= 200 && waited_ms < 5000);
    atomic_store(&session.unheld, 0);

    // nothing answers there: a GET is asked again, what may have been done isn't
    spt_relay_unserve(session.link);
    CHECK(spt_relay_send(r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err) != status_ok);
    CHECK(has(error_text(&err), "gave up on the session"));
    CHECK(spt_relay_send(r, STR("POST"), STR("/v1/me/player/next"), nullptr, &answer, &err) != status_ok);
    CHECK(!has(error_text(&err), "gave up on the session"));

    struct spt_relay none;
    spt_relay_init_own(&none, (struct spt_cast_session){.where = where}, alloc_heap());
    CHECK(spt_relay_send(&none, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err) != status_ok);
    CHECK(has(error_text(&err), "no link to the PCs"));
    spt_relay_drop(&none);
}

// --- What the session makes of Spotify's answers

static void spotifys_answers(void) {
    struct buf out;
    buf_init(&out, alloc_heap());
    struct error err;
    struct librespot_lyrics lyrics = {0};
    const char *starts[] = {"2000", "0", "2000"};
    const char *words[] = {"second", "first", "third"};
    for (size_t i = 0; i < 3; i++) {
        struct librespot_lyrics_line *line = DECL_PUSH(lyrics.lyrics.lines, alloc_heap());
        buf_init(&line->start_time_ms, alloc_heap());
        buf_put(&line->start_time_ms, str_from(starts[i]));
        buf_init(&line->words, alloc_heap());
        buf_put(&line->words, str_from(words[i]));
    }
    CHECK(said(spt_relay_lyrics_json(&lyrics, &out, &err), &err));
    CHECK(str_eq(buf_str(&out), STR("[[0,\"first\"],[2000,\"second\"],[2000,\"third\"]]")));
    decl_drop(&librespot_lyrics_decl, &lyrics);

    buf_clear(&out);
    CHECK(said(spt_relay_station_json(STR("{\"title\":\"x\",\"tracks\":[{\"original_gid\":\"4iV5W9\"},"
                                          "{\"original_gid\":\"not an id\"},{\"original_gid\":\"7ouMYW\"}]}"),
                                      &out, alloc_heap(), &err),
               &err));
    CHECK(str_eq(buf_str(&out), STR("[\"4iV5W9\",\"7ouMYW\"]")));
    CHECK(spt_relay_station_json(STR("{}"), &out, alloc_heap(), &err) != status_ok);

    buf_clear(&out);
    CHECK(spt_relay_image_url(STR("url=https%3A%2F%2Fi.scdn.co%2Fimage%2Fab%2B1"), &out));
    CHECK(str_eq(buf_str(&out), STR("https://i.scdn.co/image/ab+1")));
    buf_clear(&out);
    CHECK(!spt_relay_image_url(STR("url=http%3A%2F%2Fi.scdn.co%2Fimage%2Fab"), &out));
    CHECK(!spt_relay_image_url(STR("url=https%3A%2F%2Fexample.com%2F.scdn.co"), &out));
    CHECK(!spt_relay_image_url(STR("size=2"), &out) && out.len == 0);
    // the query's form encoding: a space as +, any other byte but the plain ones as %XX
    spt_form_encode(&out, STR("a b/\xC3\xBC*-._"));
    CHECK(str_eq(buf_str(&out), STR("a+b%2F%C3%BC*-._")));
    buf_drop(&out);
}

int main(void) {
    buf_init(&session.asked, alloc_heap());
    session.link = authclient_link_new(&(struct authclient_link_config){.self = STR("one")});
    struct spt_relay_hooks hooks = {.a = alloc_heap(),
                                    .live = hook_live,
                                    .web = hook_web,
                                    .refresh = hook_refresh,
                                    .mute = hook_mute,
                                    .resume = hook_resume,
                                    .lyrics = hook_lyrics,
                                    .radio = hook_radio,
                                    .image = hook_image};
    spt_relay_serve(session.link, &hooks);
    struct spt_relay r = relay_to_session();
    the_web_api(&r);
    the_sessions_own(&r);
    a_handover(&r);
    out_of_reach(&r);
    spotifys_answers();
    spt_relay_drop(&r);
    spt_relay_serve(session.link, &hooks);
    r = relay_to_session();
    a_rate_limit(&r);
    spt_relay_drop(&r);
    authclient_link_free(session.link);
    buf_drop(&session.asked);
    spt_problems_finish();
    return check_end("relay_test");
}

// The relay's key from ix/secrets (spotify-player/relay-key, the wad's), and its requests tried again
// while the session is out of reach (ix/retry), against the recorded relay on loopback. The key is
// made up, the saves are the test's own, and the PC's chip is left alone.
#include "check.h"
#include "fake_relay.h"
#include "platform/system.h"
#include "problem.h"
#include "relay.h"

static bool has(str in, const char *text) {
    return str_find(in, str_from(text)) < in.len;
}

static struct buf base;

// Whether a call went through, saying why not when it didn't.
static bool said(enum status s, const struct error *err) {
    if (s != status_ok) (void)fprintf(stderr, "failed: %s\n", err->text);
    return s == status_ok;
}

static void the_declaration_holds(void) {
    struct error err;
    if (secrets_check(spt_relay_secrets(), &err) != status_ok) {
        (void)fprintf(stderr, "the declaration: %s\n", err.text);
        CHECK(false);
    }
}

// A request with no key in ix fails before it is sent, saying where one comes from.
static void no_key_no_request(void) {
    struct spt_relay r;
    spt_relay_init(&r, buf_str(&base), alloc_heap());
    struct spt_relay_answer answer;
    struct error err;
    CHECK(spt_relay_send(&r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err) != status_ok);
    CHECK(has(error_text(&err), "read the relay's key"));
    CHECK(has(error_text(&err), "spotify-player/relay-key"));
    spt_relay_drop(&r);
}

// The key is ix/secrets', trimmed as relay.key's text was; a key the session no longer takes is
// read again once, and the request sent with the new one.
static void the_key_is_the_secret(void) {
    ROUTES({"GET /v1/me/", 200, "{\"id\":\"someone\"}"});
    struct error err;
    CHECK(said(secrets_write(spt_relay_key_secret(), STR("key-one\r\n"), 0, &err), &err));
    fake.key = "key-one";
    struct spt_relay r;
    spt_relay_init(&r, buf_str(&base), alloc_heap());
    struct spt_relay_answer answer;
    if (said(spt_relay_send(&r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err), &err)) {
        CHECK(answer.status == 200 && has(buf_str(&answer.body), "someone"));
        spt_relay_answer_drop(&answer);
    }

    // the session made a new key, and the wad brought it
    CHECK(said(secrets_write(spt_relay_key_secret(), STR("key-two"), 0, &err), &err));
    fake.key = "key-two";
    if (said(spt_relay_send(&r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err), &err)) {
        CHECK(answer.status == 200);
        spt_relay_answer_drop(&answer);
    }
    spt_relay_drop(&r);
}

// While nothing answers at the session's port, a request goes again at the relay's pace until its
// time is up, and then says it gave up.
static void out_of_reach(void) {
    struct spt_relay r;
    spt_relay_init(&r, buf_str(&base), alloc_heap());
    r.reconnect_ms = 400;
    r.reconnect_interval_ms = 100;
    struct spt_relay_answer answer;
    struct error err;
    uint64_t start = platform_timer_ms();
    CHECK(spt_relay_send(&r, STR("GET"), STR("/v1/me/"), nullptr, &answer, &err) != status_ok);
    uint64_t took = platform_timer_ms() - start;
    CHECK(has(error_text(&err), "gave up on the session"));
    CHECK(took >= 300 && took < 5000);
    spt_relay_drop(&r);
}

// The query's form encoding: a space as +, any other byte but the plain ones as %XX.
static void form_encoding(void) {
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_form_encode(&out, STR("a b/\xC3\xBC*-._"));
    CHECK(str_eq(buf_str(&out), STR("a+b%2F%C3%BC*-._")));
    buf_drop(&out);
}

int main(void) {
    platform_saves_dir_for_test();
    secrets_for_test();
    // the relay's door is the session's port, so the recorded relay is on loopback's
    buf_init(&base, alloc_heap());
    buf_format(&base, "http://127.0.0.1:%u", (unsigned)SPT_RELAY_PORT);

    the_declaration_holds();
    no_key_no_request();
    form_encoding();
    if (fake_start_at(SPT_RELAY_PORT)) {
        the_key_is_the_secret();
        fake_stop();
        out_of_reach();
    } else {
        (void)fprintf(stderr, "relay_test: port %u is taken here, so the key's requests and the retry aren't tried\n",
                      (unsigned)SPT_RELAY_PORT);
    }

    struct error err;
    (void)secrets_remove(spt_relay_key_secret(), &err);
    secrets_for_test();
    buf_drop(&base);
    spt_problems_finish();
    return check_end("relay_test");
}

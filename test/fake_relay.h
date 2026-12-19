// The recorded relay the tests talk to, on a loopback port: each request the client sends is
// written down and answered from a table of synthetic answers. Nothing calls Spotify.
#ifndef SPT_TEST_FAKE_RELAY_H
#define SPT_TEST_FAKE_RELAY_H

#include "base.h"
#include "check.h"
#include "platform/core.h"
#include "platform/ipc.h"
#include "platform/thread.h"

#include <stdio.h>
#include <string.h>

struct route {
    const char *request; // "GET /v1/me/"
    int status;          // 0 for none: the answer is 404
    const char *body;
};

#define MAX_ROUTES 32

struct fake {
    struct platform_tcp_listener listener;
    uint16_t port;
    struct platform_thread *thread;
    struct platform_mutex lock;
    struct route routes[MAX_ROUTES];
    size_t route_count;
    const char *key; // the key the relay takes; another is answered 401
    // What came, a line a request: "METHOD target [key] <content-length> body\n".
    struct buf log;
};

static struct fake fake;

static const char *reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    default: return "Unknown";
    }
}

static bool same_word(str a, const char *b) {
    size_t n = strlen(b);
    if (a.len != n) return false;
    for (size_t i = 0; i < n; i++) {
        char x = a.ptr[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

// A header's value in the request's head.
static str header_of(str head, const char *name) {
    size_t at = str_find(head, STR("\r\n"));
    while (at < head.len) {
        str rest = str_slice(head, at + 2, head.len - at - 2);
        size_t end = str_find(rest, STR("\r\n"));
        str line = str_slice(rest, 0, end);
        size_t colon = str_find(line, STR(":"));
        if (colon < line.len && same_word(str_slice(line, 0, colon), name)) {
            str value = str_slice(line, colon + 1, line.len - colon - 1);
            while (value.len > 0 && value.ptr[0] == ' ') value = str_slice(value, 1, value.len - 1);
            return value;
        }
        at = at + 2 + end;
    }
    return (str){0};
}

// One request on a connection, answered.
static void fake_serve(struct platform_stream s) {
    struct buf in;
    buf_init(&in, alloc_heap());
    char chunk[4096];
    size_t head_end = 0;
    enum platform_stream_failure why;
    struct error err;
    for (;;) {
        head_end = str_find(buf_str(&in), STR("\r\n\r\n"));
        if (head_end < in.len) break;
        size_t got = 0;
        if (platform_stream_read_within(s, chunk, sizeof chunk, 5000, &got, &why, &err) != status_ok || got == 0) {
            buf_drop(&in);
            return;
        }
        buf_put(&in, (str){chunk, got});
    }
    str head = str_slice(buf_str(&in), 0, head_end);
    str length_text = header_of(head, "content-length");
    size_t length = 0;
    for (size_t i = 0; i < length_text.len; i++) length = length * 10 + (size_t)(length_text.ptr[i] - '0');
    while (in.len < head_end + 4 + length) {
        size_t got = 0;
        if (platform_stream_read_within(s, chunk, sizeof chunk, 5000, &got, &why, &err) != status_ok || got == 0) {
            buf_drop(&in);
            return;
        }
        buf_put(&in, (str){chunk, got});
    }
    head = str_slice(buf_str(&in), 0, head_end);
    str body = str_slice(buf_str(&in), head_end + 4, length);
    str request_line = str_slice(head, 0, str_find(head, STR("\r\n")));
    // "GET /v1/me/ HTTP/1.1" without its version
    size_t last_space = request_line.len;
    while (last_space > 0 && request_line.ptr[last_space - 1] != ' ') last_space--;
    str request = str_slice(request_line, 0, last_space > 0 ? last_space - 1 : 0);
    str key = header_of(head, "x-spt-key");

    platform_mutex_lock(&fake.lock);
    buf_format(&fake.log, "%.*s [%.*s] %.*s %.*s\n", (int)request.len, request.ptr, (int)key.len, key.ptr,
               (int)(length_text.len > 0 ? length_text.len : 1), length_text.len > 0 ? length_text.ptr : "-",
               (int)body.len, body.ptr);
    int status = 404;
    const char *answer = "";
    if (fake.key != nullptr && !str_eq(key, str_from(fake.key))) {
        status = 401;
        answer = "a key the relay doesn't know";
    } else {
        for (size_t i = 0; i < fake.route_count; i++) {
            if (!str_eq(request, str_from(fake.routes[i].request))) continue;
            status = fake.routes[i].status;
            answer = fake.routes[i].body;
            break;
        }
    }
    platform_mutex_unlock(&fake.lock);

    struct buf out;
    buf_init(&out, alloc_heap());
    buf_format(&out, "HTTP/1.1 %d %s\r\nContent-Length: %zu\r\nConnection: close\r\n", status, reason(status),
               strlen(answer));
    if (status == 429) buf_put(&out, STR("Retry-After: 7\r\n"));
    buf_put(&out, STR("\r\n"));
    buf_put(&out, str_from(answer));
    size_t sent = 0;
    (void)platform_stream_write_within(s, buf_str(&out), 5000, &sent, &why, &err);
    buf_drop(&out);
    buf_drop(&in);
}

static void fake_run(void *arg) {
    (void)arg;
    for (;;) {
        struct platform_stream s;
        struct error err;
        if (platform_tcp_accept(&fake.listener, &s, &err) != status_ok) return;
        fake_serve(s);
        platform_stream_close(&s);
    }
}

// The relay on port (0 for any free one): false, with nothing started, when port is in use.
static bool fake_start_at(uint16_t port) {
    fake = (struct fake){0};
    bool in_use = false;
    struct error err;
    if (platform_tcp_listen(port, &fake.listener, &fake.port, &in_use, &err) != status_ok) {
        CHECK(in_use);
        return false;
    }
    platform_mutex_init(&fake.lock);
    buf_init(&fake.log, alloc_heap());
    CHECK(platform_thread_start(fake_run, nullptr, 0, "fake relay", &fake.thread, &err) == status_ok);
    return true;
}

[[maybe_unused]] static void fake_start(void) {
    CHECK(fake_start_at(0));
}

static void fake_stop(void) {
    platform_tcp_listener_stop(&fake.listener);
    platform_thread_join(fake.thread);
    platform_tcp_listener_close(&fake.listener);
    buf_drop(&fake.log);
}

// The answers, from now on.
static void fake_routes(const struct route *routes, size_t count) {
    platform_mutex_lock(&fake.lock);
    for (size_t i = 0; i < count; i++) fake.routes[i] = routes[i];
    fake.route_count = count;
    buf_clear(&fake.log);
    platform_mutex_unlock(&fake.lock);
}

// What came since the last fake_routes or fake_log, as one text.
[[maybe_unused]] static bool fake_log_is(const char *expected) {
    platform_mutex_lock(&fake.lock);
    bool same = str_eq(buf_str(&fake.log), str_from(expected));
    if (!same) (void)fprintf(stderr, "requests:\n%.*s---- expected:\n%s----\n", (int)fake.log.len, fake.log.ptr,
                             expected);
    buf_clear(&fake.log);
    platform_mutex_unlock(&fake.lock);
    return same;
}

#define ROUTES(...)                                                                                                    \
    do {                                                                                                               \
        static const struct route routes_[] = {__VA_ARGS__};                                                           \
        fake_routes(routes_, sizeof routes_ / sizeof routes_[0]);                                                      \
    } while (0)

#endif

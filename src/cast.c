// The home cast, on a PC (cast/mod.rs).
#include "cast.h"

#include "cast_os.h"
#include "cast_serve.h"
#include "cli.h"
#include "drawn.h"
#include "spt_doors.h"
#include "platform/core.h"
#include "platform/environment.h"
#include "platform/file.h"
#include "platform/system.h"
#include "problem.h"
#include "spotify_player.h"
#include "utils.h"
#include "yyjson.h"

#include <string.h>

#define CAST_RECONNECT_MS ((uint64_t)2000)
// ix's own session is away for a second or two as it goes to another PC or an update: it is called again sooner for so
// long after it was there.
#define CAST_MOVES_MS ((uint64_t)15000)
#define CAST_MOVES_RECONNECT_MS ((uint64_t)100)
#define CAST_TIME_SYNC_MS ((uint64_t)1000)
// Time requests sent back to back after connecting, so the clock is right before the first chunk.
#define CAST_QUICK_SYNCS ((uint32_t)50)
// How long to wait for a time response before asking again.
#define CAST_TIME_TIMEOUT_MS ((uint64_t)2000)
// No audio for this long means nothing is playing.
#define CAST_SILENCE_MS ((uint64_t)300)
// How long a write to the cast server may take.
#define CAST_WRITE_MS ((uint64_t)5000)
#define CAST_CONNECT_MS ((uint64_t)5000)
#define CAST_READ_SIZE ((size_t)65536)
// The outputs chosen on this PC to play besides the default (spt_cli_state_folder).
#define CAST_CHOSEN_OUTPUTS_FILE "outputs.json"
// Whether play here is off on this PC, kept across restarts (spt_cli_state_folder).
#define CAST_PLAY_HERE_FILE "play_here_off.json"

// Why a connection ended: what it was doing (empty for nothing to add) and the root of it.
struct cast_failure {
    struct buf context;
    struct error root;
    bool unreached; // it couldn't be connected to, or the connection dropped
};

static void cast_fail(struct cast_failure *f, const char *context) {
    buf_clear(&f->context);
    buf_put(&f->context, (str){context, strlen(context)});
}

// --- The files of what was chosen ------------------------------------------------------------------------------------

static void cast_state_path(struct spt_cast *c, struct buf *out, const char *name) {
    platform_path_join(out, buf_str(&c->state_folder), (str){name, strlen(name)});
}

// The file's JSON, or nullptr when it isn't there or won't read (logged).
static yyjson_doc *cast_load(struct spt_cast *c, const char *name) {
    struct buf path;
    buf_init(&path, c->a);
    cast_state_path(c, &path, name);
    yyjson_doc *doc = nullptr;
    if (platform_file_exists(buf_str(&path))) {
        struct buf json;
        buf_init(&json, c->a);
        struct error err = {0};
        if (platform_file_read(buf_str(&path), &json, &err) != status_ok) {
            spt_log(spt_log_warn, "Failed to read %.*s: %s", (int)path.len, path.ptr, err.text);
        } else {
            yyjson_read_err why = {0};
            doc = yyjson_read_opts(json.ptr, json.len, 0, nullptr, &why);
            if (doc == nullptr) {
                spt_log(spt_log_warn, "Failed to read %.*s: %s at byte %zu", (int)path.len, path.ptr, why.msg,
                        why.pos);
            }
        }
        buf_drop(&json);
    }
    buf_drop(&path);
    return doc;
}

static void cast_load_muted(struct spt_cast *c) {
    yyjson_doc *doc = cast_load(c, CAST_PLAY_HERE_FILE);
    if (doc == nullptr) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_bool(root)) {
        atomic_store(&c->muted, yyjson_get_bool(root));
    } else {
        struct buf path;
        buf_init(&path, c->a);
        cast_state_path(c, &path, CAST_PLAY_HERE_FILE);
        spt_log(spt_log_warn, "Failed to read %.*s: expected a boolean", (int)path.len, path.ptr);
        buf_drop(&path);
    }
    yyjson_doc_free(doc);
}

static void cast_load_chosen(struct spt_cast *c) {
    yyjson_doc *doc = cast_load(c, CAST_CHOSEN_OUTPUTS_FILE);
    if (doc == nullptr) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    bool strings = yyjson_is_arr(root);
    size_t i = 0;
    size_t n = 0;
    yyjson_val *item = nullptr;
    yyjson_arr_foreach(root, i, n, item) { strings = strings && yyjson_is_str(item); }
    if (strings) {
        yyjson_arr_foreach(root, i, n, item) {
            platform_buf_list_push(&c->chosen, (str){yyjson_get_str(item), yyjson_get_len(item)});
        }
    } else {
        struct buf path;
        buf_init(&path, c->a);
        cast_state_path(c, &path, CAST_CHOSEN_OUTPUTS_FILE);
        spt_log(spt_log_warn, "Failed to read %.*s: expected a sequence of strings", (int)path.len, path.ptr);
        buf_drop(&path);
    }
    yyjson_doc_free(doc);
}

static void cast_save(struct spt_cast *c, const char *name, str json) {
    struct buf path;
    buf_init(&path, c->a);
    cast_state_path(c, &path, name);
    struct error err = {0};
    if (platform_file_write(buf_str(&path), json, &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to save %.*s: %s", (int)path.len, path.ptr, err.text);
    }
    buf_drop(&path);
}

static void cast_save_muted(struct spt_cast *c, bool muted) {
    cast_save(c, CAST_PLAY_HERE_FILE, muted ? STR("true") : STR("false"));
}

// With the chosen lock held.
static void cast_save_chosen(struct spt_cast *c) {
    struct buf json;
    buf_init(&json, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &json, decl_json_compact);
    decl_json_array_begin(&w);
    for (size_t i = 0; i < c->chosen.len; i++) decl_json_string(&w, buf_str(&c->chosen.items[i]));
    decl_json_array_end(&w);
    cast_save(c, CAST_CHOSEN_OUTPUTS_FILE, buf_str(&json));
    buf_drop(&json);
}

// --- Setting up and ending ------------------------------------------------------------------------------

void spt_cast_init_at(struct spt_cast *c, str server, str state_folder, str host, str version,
                      struct spt_cast_devices devices, struct spt_cast_hooks hooks, struct allocator *a) {
    *c = (struct spt_cast){.a = a, .devices = devices, .hooks = hooks};
    buf_init(&c->server, a);
    buf_put(&c->server, server);
    buf_init(&c->state_folder, a);
    buf_put(&c->state_folder, state_folder);
    buf_init(&c->host, a);
    buf_put(&c->host, host);
    buf_init(&c->version, a);
    buf_put(&c->version, version);
    atomic_init(&c->muted, false);
    atomic_init(&c->next_id, 1);
    spt_cast_clock_init(&c->clock);
    c->changes = platform_queue_new(a, sizeof(struct spt_cast_event));
    if (hooks.vis_push != nullptr) c->played = platform_queue_new(a, sizeof(struct spt_cast_played));
    spt_cast_feed_init(&c->feed, c->changes, a);
    platform_mutex_init(&c->writer_lock);
    platform_mutex_init(&c->chosen_lock);
    platform_buf_list_init(&c->chosen, a);
    platform_mutex_init(&c->default_lock);
    buf_init(&c->default_output, a);
    platform_mutex_init(&c->stop_lock);
    c->stopped = retry_ready_new();
    buf_init(&c->holder, a);
    c->asks = retry_stop_new();
    cast_load_muted(c);
    cast_load_chosen(c);
    c->outputs = (struct spt_cast_outputs){
        .a = a,
        .devices = devices,
        .feed = &c->feed,
        .clock = &c->clock,
        .muted = &c->muted,
        .now_us = spt_cast_now_us,
        .played = c->played,
        .changes = c->changes,
        .default_lock = &c->default_lock,
        .default_output = &c->default_output,
        .has_default_output = &c->has_default_output,
    };
    platform_buf_list_init(&c->outputs.chosen, a);
}

// The folder of what was chosen, made here.
static void cast_state_folder(struct buf *out, str cache) {
    struct error err = {0};
    if (spt_cli_state_folder(out, cache, &err) != status_ok || platform_dir_create_all(buf_str(out), &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to make the folder of what was chosen on this PC: %s", err.text);
    }
}

void spt_cast_init_own(struct spt_cast *c, struct spt_cast_session session, str state_folder, str host, str version,
                       struct spt_cast_devices devices, struct spt_cast_hooks hooks, struct allocator *a) {
    spt_cast_init_at(c, STR(""), state_folder, host, version, devices, hooks, a);
    c->own = true;
    c->session = session;
}

void spt_cast_init(struct spt_cast *c, const struct spt_configs *configs, str version, struct spt_cast_hooks hooks,
                   struct allocator *a) {
    struct buf host;
    buf_init(&host, a);
    platform_hostname(&host);
    struct buf state;
    buf_init(&state, a);
    cast_state_folder(&state, buf_str(&configs->cache_folder));
    if (SPT_OWN_SESSION) {
        spt_cast_init_own(c, spt_cast_session_ix(), buf_str(&state), buf_str(&host), version, spt_cast_os_devices(a),
                          hooks, a);
    } else {
        spt_cast_init_at(c, configs->app.cast_server, buf_str(&state), buf_str(&host), version,
                         spt_cast_os_devices(a), hooks, a);
    }
    buf_drop(&state);
    buf_drop(&host);
}

static bool cast_stopping(struct spt_cast *c) {
    platform_mutex_lock(&c->stop_lock);
    bool stopping = c->stopping;
    platform_mutex_unlock(&c->stop_lock);
    return stopping;
}

// What a pause waits for: the cast ending, or with for_connection the connection.
struct cast_pause_for {
    struct spt_cast *c;
    bool for_connection;
};

static bool cast_pause_over(void *context) {
    const struct cast_pause_for *p = context;
    platform_mutex_lock(&p->c->stop_lock);
    bool over = p->c->stopping || (p->for_connection && p->c->connection_ended);
    platform_mutex_unlock(&p->c->stop_lock);
    return over;
}

// Waits ms, or less when the cast ends (or, with for_connection, the connection does); whether it
// waited it all.
static bool cast_pause(struct spt_cast *c, uint64_t ms, bool for_connection) {
    struct cast_pause_for p = {.c = c, .for_connection = for_connection};
    struct error err;
    // the wait's time running out is the pause done
    return retry_ready_wait(c->stopped, STR("the cast's end"), ms, nullptr, cast_pause_over, &p, &err) != status_ok;
}

void spt_cast_drop(struct spt_cast *c) {
    if (c == nullptr) return;
    platform_mutex_lock(&c->stop_lock);
    c->stopping = true;
    platform_mutex_unlock(&c->stop_lock);
    retry_ready_tell(c->stopped);
    retry_stop_now(c->asks);
    platform_mutex_lock(&c->writer_lock);
    if (c->has_writer) platform_stream_shutdown(c->writer);
    if (c->call != nullptr) authclient_link_leave(c->session.link, c->call);
    platform_mutex_unlock(&c->writer_lock);
    if (c->connection_thread != nullptr) platform_thread_join(c->connection_thread);
    platform_queue_close(c->changes);
    if (c->output_thread != nullptr) platform_thread_join(c->output_thread);
    if (c->played != nullptr) {
        platform_queue_close(c->played);
        if (c->vis_thread != nullptr) platform_thread_join(c->vis_thread);
        struct spt_cast_played p;
        while (platform_queue_try_recv(c->played, &p)) alloc_c_free(c->a, p.samples, ALLOC_SITE);
        platform_queue_unref(c->played);
    }
    struct spt_cast_event e;
    while (platform_queue_try_recv(c->changes, &e)) spt_cast_event_drop(&e);
    spt_cast_feed_drop(&c->feed);
    platform_queue_unref(c->changes);
    spt_cast_clock_finish(&c->clock);
    platform_buf_list_drop(&c->outputs.chosen);
    platform_buf_list_drop(&c->chosen);
    buf_drop(&c->default_output);
    platform_mutex_finish(&c->default_lock);
    platform_mutex_finish(&c->chosen_lock);
    platform_mutex_finish(&c->writer_lock);
    retry_ready_free(c->stopped);
    retry_stop_free(c->asks);
    buf_drop(&c->holder);
    platform_mutex_finish(&c->stop_lock);
    buf_drop(&c->server);
    buf_drop(&c->state_folder);
    buf_drop(&c->host);
    buf_drop(&c->version);
}

// --- Writing to the cast server -------------------------------------------------------------------------

// With the writer lock held.
STATUS static enum status cast_write_locked(struct spt_cast *c, str bytes, struct error *err) {
    if (!c->has_writer) {
        error_set(err, "not connected");
        return status_failed;
    }
    size_t sent = 0;
    enum platform_stream_failure why = platform_stream_other;
    return platform_stream_write_within(c->writer, bytes, CAST_WRITE_MS, &sent, &why, err);
}

STATUS static enum status cast_write(struct spt_cast *c, str bytes, struct error *err) {
    platform_mutex_lock(&c->writer_lock);
    enum status st = cast_write_locked(c, bytes, err);
    platform_mutex_unlock(&c->writer_lock);
    return st;
}

// A message the session takes alone (a time request, a client info), as a call of its kind to the PC the stream
// went to; the answer's bytes into answer (nullptr: none wanted).
STATUS static enum status cast_ask(struct spt_cast *c, const char *kind, str message, struct buf *answer,
                                   struct error *err) {
    struct buf holder;
    buf_init(&holder, c->a);
    platform_mutex_lock(&c->writer_lock);
    const bool connected = c->call != nullptr;
    buf_put(&holder, buf_str(&c->holder));
    platform_mutex_unlock(&c->writer_lock);
    enum status st = status_failed;
    if (!connected) {
        error_set(err, "not connected");
    } else {
        struct authclient_link_call call = {
            .pc = buf_str(&holder),
            .kind = (str){kind, strlen(kind)},
            .body = message,
            .answer = answer,
            .timeout_ms = CAST_WRITE_MS,
        };
        st = authclient_link_ask(c->session.link, &call, err);
    }
    buf_drop(&holder);
    return st;
}

static void cast_own_client_info(struct spt_cast *c, bool muted) {
    platform_mutex_lock(&c->writer_lock);
    const bool connected = c->call != nullptr;
    platform_mutex_unlock(&c->writer_lock);
    if (!connected) return;
    struct buf msg;
    buf_init(&msg, c->a);
    spt_cast_client_info(&msg, muted, spt_cast_now_us());
    struct error err = {0};
    if (cast_ask(c, SPT_CAST_INFO_KIND, buf_str(&msg), nullptr, &err) != status_ok) {
        spt_log(spt_log_warn, "Failed to tell the session about muting: %s", err.text);
    }
    buf_drop(&msg);
}

static void cast_send_client_info(struct spt_cast *c, bool muted) {
    if (c->own) {
        cast_own_client_info(c, muted);
        return;
    }
    platform_mutex_lock(&c->writer_lock);
    if (c->has_writer) {
        struct buf msg;
        buf_init(&msg, c->a);
        spt_cast_client_info(&msg, muted, spt_cast_now_us());
        struct error err = {0};
        if (cast_write_locked(c, buf_str(&msg), &err) != status_ok) {
            spt_log(spt_log_warn, "Failed to tell the cast server about muting: %s", err.text);
        }
        buf_drop(&msg);
    }
    platform_mutex_unlock(&c->writer_lock);
}

// --- The connection -------------------------------------------------------------------------------------

struct cast_sync {
    struct spt_cast *c;
    struct platform_queue *answers; // of uint8_t, at most one waiting
};

// Sends time requests for as long as the connection lasts. Like snapclient, each one waits for the
// answer to the one before, and the first for the server to answer the hello: a request that waits
// in a queue on the server measures the queue, not the clocks.
static void cast_sync_time(void *arg) {
    struct cast_sync *s = arg;
    uint8_t answer = 0;
    if (!platform_queue_recv(s->answers, &answer)) return;
    struct buf msg;
    buf_init(&msg, s->c->a);
    uint32_t sent = 0;
    for (;;) {
        uint16_t id = atomic_fetch_add(&s->c->next_id, 1);
        buf_clear(&msg);
        spt_cast_time_request(&msg, id, spt_cast_now_us());
        struct error err = {0};
        if (cast_write(s->c, buf_str(&msg), &err) != status_ok) break;
        sent++;
        if (platform_queue_recv_ms(s->answers, &answer, CAST_TIME_TIMEOUT_MS) == platform_recv_closed) break;
        if (sent >= CAST_QUICK_SYNCS && !cast_pause(s->c, CAST_TIME_SYNC_MS, true)) break;
    }
    buf_drop(&msg);
}

static void cast_answered(struct platform_queue *answers) {
    uint8_t answer = 1;
    if (platform_queue_len(answers) == 0) (void)platform_queue_send(answers, &answer);
}

// What a session sends that this PC has just called: more of what it has already, which has played on meanwhile. Or
// else that is over, and so is the clock it was timed by, which may be another PC's.
static void cast_stream_is(struct spt_cast *c, int64_t stream) {
    if (stream != 0 && stream == c->stream) return;
    c->stream = stream;
    spt_cast_clock_reset(&c->clock);
    spt_cast_feed_clear(&c->feed);
}

// Handles one message; false ends the connection with f saying why.
static bool cast_handle(struct spt_cast *c, const struct spt_cast_header *header, const struct spt_cast_message *m,
                        bool *hello_answered, struct platform_queue *answers, struct cast_failure *f) {
    switch (m->kind) {
    case spt_cast_server_settings: {
        const struct spt_cast_settings *s = &m->settings;
        spt_log(spt_log_info,
                "Cast server settings: ServerSettings { buffer_ms: %lld, latency: %lld, muted: %s, volume: %u }",
                (long long)s->buffer_ms, (long long)s->latency, s->muted ? "true" : "false", (unsigned)s->volume);
        // The server's answer to the hello carries the muting it stored, which this PC's own choice
        // replaces; any later settings come from another PC muting or unmuting this one.
        if (*hello_answered) {
            atomic_store(&c->muted, s->muted);
            spt_drawn_changed();
            cast_save_muted(c, s->muted);
        }
        if (c->own && !*hello_answered) {
            spt_problem_clear(spt_problem_audio);
            cast_stream_is(c, s->stream);
        }
        *hello_answered = true;
        spt_cast_feed_set_buffer(&c->feed, (s->buffer_ms - s->latency) * 1000);
        cast_answered(answers);
        break;
    }
    case spt_cast_codec_header: {
        const struct spt_cast_format *fmt = &m->format;
        spt_log(spt_log_info, "Cast stream format: Format { rate: %u, channels: %u, bits: %u }", (unsigned)fmt->rate,
                (unsigned)fmt->channels, (unsigned)fmt->bits);
        if (fmt->bits != 16 || (size_t)fmt->channels != SPT_CAST_CHANNELS) {
            cast_fail(f, "");
            error_set(&f->root,
                      "the cast server must stream 16-bit stereo, not Format { rate: %u, channels: %u, bits: %u }",
                      (unsigned)fmt->rate, (unsigned)fmt->channels, (unsigned)fmt->bits);
            return false;
        }
        spt_cast_feed_set_input(&c->feed, *fmt);
        break;
    }
    case spt_cast_wire_chunk:
        if (platform_desktop_away()) { // the session counts it out 30 s later, and pauses if nobody else listens
            cast_fail(f, "");
            error_set(&f->root, "nobody is signed in to this PC");
            return false;
        }
        if (m->payload.len == 0 && c->stream != 0) c->stream++; // a cut
        if (spt_cast_clock_is_synced(&c->clock)) {
            int64_t now = spt_cast_clock_server_now(&c->clock, spt_cast_now_us());
            spt_cast_feed_push_chunk(&c->feed, m->timestamp, m->payload, now, platform_timer_ms());
        } else {
            spt_cast_feed_comes(&c->feed, platform_timer_ms());
        }
        break;
    case spt_cast_time:
        spt_cast_clock_add(&c->clock, m->latency, header->received - header->sent, spt_cast_now_us());
        cast_answered(answers);
        break;
    case spt_cast_volume:
        spt_cast_feed_set_volume(&c->feed, (float)librespot_volume_to_mapped(m->volume));
        break;
    case spt_cast_error:
        cast_fail(f, "");
        error_set(&f->root, "the cast server refused: %.*s", (int)m->error.len, m->error.ptr);
        return false;
    case spt_cast_other:
        break;
    }
    return true;
}

// Reads and handles messages until the connection ends, which f says why.
static void cast_receive(struct spt_cast *c, struct platform_stream s, struct platform_queue *answers,
                         struct cast_failure *f) {
    struct buf pending;
    buf_init(&pending, c->a);
    char *chunk = (char *)alloc_c_malloc(c->a, CAST_READ_SIZE, ALLOC_SITE);
    struct spt_cast_message m;
    spt_cast_message_init(&m, c->a);
    bool hello_answered = false;
    // when the header of the message at the front arrived, which the Rust stamps it with
    bool stamped = false;
    int64_t received = 0;
    for (bool going = true; going;) {
        size_t used = 0;
        struct spt_cast_header header;
        str body;
        size_t took = 0;
        while (going &&
               spt_cast_split(str_slice(buf_str(&pending), used, pending.len - used), &header, &body, &took)) {
            used += took;
            header.received = stamped ? received : spt_cast_now_us();
            stamped = false;
            struct error err = {0};
            if (spt_cast_parse_body(header.kind, body, &m, &err) != status_ok) {
                buf_clear(&f->context);
                buf_format(&f->context, "parse a message of type %u", (unsigned)header.kind);
                f->root = err;
                going = false;
            } else {
                going = cast_handle(c, &header, &m, &hello_answered, answers, f);
            }
        }
        if (!going) break;
        if (used > 0) {
            memmove(pending.ptr, &pending.ptr[used], pending.len - used);
            pending.len -= used;
        }
        size_t got = 0;
        struct error err = {0};
        enum platform_stream_failure why = platform_stream_other;
        if (platform_stream_read_within(s, chunk, CAST_READ_SIZE, 0, &got, &why, &err) != status_ok) {
            cast_fail(f, "");
            f->root = err;
            f->unreached = true;
            break;
        }
        if (got == 0) {
            cast_fail(f, "");
            error_set(&f->root, "the session closed the connection");
            f->unreached = true;
            break;
        }
        buf_put(&pending, (str){chunk, got});
        if (!stamped && pending.len >= SPT_CAST_HEADER_SIZE) {
            stamped = true;
            received = spt_cast_now_us();
        }
    }
    spt_cast_message_drop(&m);
    alloc_c_free(c->a, chunk, ALLOC_SITE);
    buf_drop(&pending);
}

// Rust's words for a port that won't parse as a u16.
static bool cast_parse_port(str text, uint16_t *port, struct error *err) {
    str digits = text;
    if (digits.len > 0 && digits.ptr[0] == '+') digits = str_slice(digits, 1, digits.len - 1);
    if (text.len == 0) {
        error_set(err, "cannot parse integer from empty string");
        return false;
    }
    uint32_t value = 0;
    bool large = false;
    for (size_t i = 0; i < digits.len; i++) {
        char d = digits.ptr[i];
        if (d < '0' || d > '9') {
            error_set(err, "invalid digit found in string");
            return false;
        }
        value = (value * 10) + (uint32_t)(d - '0');
        large = large || value > UINT16_MAX;
        if (large) value = UINT16_MAX + 1U;
    }
    if (digits.len == 0) {
        error_set(err, "invalid digit found in string");
        return false;
    }
    if (large) {
        error_set(err, "number too large to fit in target type");
        return false;
    }
    *port = (uint16_t)value;
    return true;
}

// Connects to the cast server and plays its audio until the connection ends, which f says why.
static void cast_connect(struct spt_cast *c, struct cast_failure *f) {
    str server = buf_str(&c->server);
    str host = server;
    uint16_t port = SPT_CAST_STREAM_PORT;
    size_t colon = server.len;
    for (size_t i = 0; i < server.len; i++) {
        if (server.ptr[i] == ':') colon = i;
    }
    if (colon < server.len) {
        host = str_slice(server, 0, colon);
        if (!cast_parse_port(str_slice(server, colon + 1, server.len - colon - 1), &port, &f->root)) {
            cast_fail(f, "cast_server's port");
            return;
        }
    }
    struct buf addr;
    buf_init(&addr, c->a);
    buf_format(&addr, "%.*s:%u", (int)host.len, host.ptr, (unsigned)port);
    struct platform_stream s = {0};
    // Its door (doors.h): the name looked up, and each of its addresses tried.
    enum platform_stream_failure why;
    struct decl_door_test test; // a test's cast server, on loopback
    struct buf url;
    buf_init(&url, c->a);
    buf_format(&url, "tcp://%.*s", (int)addr.len, addr.ptr);
    const struct decl_door_test *stand_in = decl_door_stand_in(buf_str(&url), &test) ? &test : nullptr;
    enum status dialed = spt_door_cast_dial(stand_in, host, port, CAST_CONNECT_MS, 0, &s, &why, &f->root);
    buf_drop(&url);
    if (dialed != status_ok) {
        buf_clear(&f->context);
        buf_format(&f->context, "connect to %.*s", (int)addr.len, addr.ptr);
        f->unreached = true;
        buf_drop(&addr);
        return;
    }
    spt_cast_nodelay(s);
    spt_log(spt_log_info, "Connected to the cast server at %.*s", (int)addr.len, addr.ptr);
    buf_drop(&addr);

    // hello and this PC's muting go first, before anything else may write
    platform_mutex_lock(&c->writer_lock);
    bool stopping = cast_stopping(c);
    enum status said = status_failed;
    if (stopping) {
        error_set(&f->root, "stopping");
    } else {
        c->writer = s;
        c->has_writer = true;
        struct buf msg;
        buf_init(&msg, c->a);
        spt_cast_hello(&msg, buf_str(&c->host), buf_str(&c->host), buf_str(&c->version), spt_cast_now_us());
        said = cast_write_locked(c, buf_str(&msg), &f->root);
        if (said == status_ok) {
            // this PC's choice to play aloud or not outlasts reconnects; the server's stored one doesn't
            buf_clear(&msg);
            spt_cast_client_info(&msg, atomic_load(&c->muted), spt_cast_now_us());
            said = cast_write_locked(c, buf_str(&msg), &f->root);
        }
        buf_drop(&msg);
        if (said != status_ok) c->has_writer = false;
    }
    platform_mutex_unlock(&c->writer_lock);
    if (said != status_ok) {
        cast_fail(f, "");
        f->unreached = true;
        platform_stream_close(&s);
        return;
    }
    spt_cast_clock_reset(&c->clock);
    spt_cast_feed_clear(&c->feed);
    spt_problem_clear(spt_problem_audio);

    platform_mutex_lock(&c->stop_lock);
    c->connection_ended = false;
    platform_mutex_unlock(&c->stop_lock);
    struct cast_sync sync = {.c = c, .answers = platform_queue_new(c->a, sizeof(uint8_t))};
    struct platform_thread *sync_thread = nullptr;
    if (platform_thread_start(cast_sync_time, &sync, 0, "cast-time-sync", &sync_thread, &f->root) == status_ok) {
        cast_receive(c, s, sync.answers, f);
    } else {
        cast_fail(f, "");
        sync_thread = nullptr;
    }
    // the time sync stops with the connection
    platform_mutex_lock(&c->stop_lock);
    c->connection_ended = true;
    platform_mutex_unlock(&c->stop_lock);
    retry_ready_tell(c->stopped);
    platform_queue_close(sync.answers);
    if (sync_thread != nullptr) platform_thread_join(sync_thread);
    platform_queue_unref(sync.answers);
    platform_mutex_lock(&c->writer_lock);
    c->has_writer = false;
    platform_mutex_unlock(&c->writer_lock);
    platform_stream_close(&s);
}

// --- ix's own session: the stream a call to the PC it is on (cast_serve.h) -------------------------------

// The session's answer to one time request: the clock's sample taken.
static bool cast_time_answered(struct spt_cast *c, str answer) {
    const int64_t received = spt_cast_now_us();
    struct spt_cast_header header;
    str body;
    size_t used = 0;
    if (!spt_cast_split(answer, &header, &body, &used) || header.kind != SPT_CAST_TIME) return false;
    struct spt_cast_message m;
    spt_cast_message_init(&m, c->a);
    struct error err = {0};
    const bool read = spt_cast_parse_body(header.kind, body, &m, &err) == status_ok;
    if (read) spt_cast_clock_add(&c->clock, m.latency, received - header.sent, received);
    spt_cast_message_drop(&m);
    return read;
}

// Sends time requests for as long as the connection lasts. Like snapclient, each one waits for the
// answer to the one before, and the first for the session to answer the hello: a request that waits
// in a queue on the session measures the queue, not the clocks.
static void cast_own_sync_time(void *arg) {
    struct cast_sync *s = arg;
    uint8_t answer = 0;
    if (!platform_queue_recv(s->answers, &answer)) return;
    struct buf msg;
    buf_init(&msg, s->c->a);
    struct buf got;
    buf_init(&got, s->c->a);
    uint32_t sent = 0;
    for (;;) {
        uint16_t id = atomic_fetch_add(&s->c->next_id, 1);
        buf_clear(&msg);
        buf_clear(&got);
        spt_cast_time_request(&msg, id, spt_cast_now_us());
        struct error err = {0};
        // One that has no answer is asked again: without them this PC's clock drifts from the session's for as long as the
        // connection lasts, and its sound from the other PCs'.
        const bool answered = cast_ask(s->c, SPT_CAST_TIME_KIND, buf_str(&msg), &got, &err) == status_ok &&
                              cast_time_answered(s->c, buf_str(&got));
        if (answered) sent++;
        if (!cast_pause(s->c, answered && sent < CAST_QUICK_SYNCS ? 0 : CAST_TIME_SYNC_MS, true)) break;
    }
    buf_drop(&got);
    buf_drop(&msg);
}

// The stream's parts as they come, on the connection's thread: whole messages handled as they complete.
struct cast_own_receive {
    struct spt_cast *c;
    struct platform_queue *answers;
    struct cast_failure *f;
    struct buf pending;
    struct spt_cast_message m;
    bool hello_answered;
    bool failed;
};

static bool cast_part(void *ctx, str bytes) {
    struct cast_own_receive *r = ctx;
    buf_put(&r->pending, bytes);
    size_t used = 0;
    struct spt_cast_header header;
    str body;
    size_t took = 0;
    bool going = true;
    while (going && spt_cast_split(str_slice(buf_str(&r->pending), used, r->pending.len - used), &header, &body,
                                   &took)) {
        used += took;
        struct error err = {0};
        if (spt_cast_parse_body(header.kind, body, &r->m, &err) != status_ok) {
            buf_clear(&r->f->context);
            buf_format(&r->f->context, "parse a message of type %u", (unsigned)header.kind);
            r->f->root = err;
            going = false;
        } else {
            going = cast_handle(r->c, &header, &r->m, &r->hello_answered, r->answers, r->f);
        }
    }
    if (used > 0) {
        memmove(r->pending.ptr, &r->pending.ptr[used], r->pending.len - used);
        r->pending.len -= used;
    }
    if (!going) r->failed = true;
    return going && !cast_stopping(r->c);
}

// Calls the session for its stream and plays its audio until the stream ends, which f says why.
static void cast_own_connect(struct spt_cast *c, struct cast_failure *f) {
    if (c->session.link == nullptr) {
        cast_fail(f, "");
        f->unreached = true;
        error_set(&f->root, "this ix has no link to the PCs");
        return;
    }
    str where = c->session.where(c->session.ctx, c->asks);
    if (where.len == 0) {
        cast_fail(f, "");
        f->unreached = true;
        error_set(&f->root, "no PC holds the session");
        return;
    }
    struct buf hello;
    buf_init(&hello, c->a);
    // the hello and this PC's own muting, which outlasts reconnects; the session's stored one doesn't
    spt_cast_hello(&hello, buf_str(&c->host), buf_str(&c->host), buf_str(&c->version), spt_cast_now_us());
    spt_cast_client_info(&hello, atomic_load(&c->muted), spt_cast_now_us());

    struct cast_sync sync = {.c = c, .answers = platform_queue_new(c->a, sizeof(uint8_t))};
    struct cast_own_receive r = {.c = c, .answers = sync.answers, .f = f};
    buf_init(&r.pending, c->a);
    spt_cast_message_init(&r.m, c->a);
    struct authclient_link_call call = {
        .kind = STR(SPT_CAST_KIND),
        .body = buf_str(&hello),
        .part = cast_part,
        .ctx = &r,
    };

    platform_mutex_lock(&c->writer_lock);
    bool stopping = cast_stopping(c);
    const bool same = str_eq(buf_str(&c->holder), where); // said already: while a PC is away it is called every 2 s
    if (!stopping) {
        buf_clear(&c->holder);
        buf_put(&c->holder, where);
        call.pc = buf_str(&c->holder);
        c->call = &call;
    }
    platform_mutex_unlock(&c->writer_lock);
    if (stopping) {
        error_set(&f->root, "stopping");
    } else {
        if (!same) spt_log(spt_log_info, "Calling the session on %.*s for its audio", (int)where.len, where.ptr);
        platform_mutex_lock(&c->stop_lock);
        c->connection_ended = false;
        platform_mutex_unlock(&c->stop_lock);
        struct platform_thread *sync_thread = nullptr;
        if (platform_thread_start(cast_own_sync_time, &sync, 0, "cast-time-sync", &sync_thread, &f->root) == status_ok) {
            struct error err = {0};
            const enum status asked = authclient_link_ask(c->session.link, &call, &err);
            if (!r.failed) {
                cast_fail(f, "");
                f->unreached = true;
                if (asked != status_ok) {
                    f->root = err;
                } else {
                    error_set(&f->root, "the session ended the stream");
                }
            }
        } else {
            cast_fail(f, "");
            sync_thread = nullptr;
        }
        // the time sync stops with the connection
        platform_mutex_lock(&c->stop_lock);
        c->connection_ended = true;
        platform_mutex_unlock(&c->stop_lock);
        retry_ready_tell(c->stopped);
        platform_queue_close(sync.answers);
        if (sync_thread != nullptr) platform_thread_join(sync_thread);
        platform_mutex_lock(&c->writer_lock);
        c->call = nullptr;
        platform_mutex_unlock(&c->writer_lock);
    }
    platform_queue_unref(sync.answers);
    spt_cast_message_drop(&r.m);
    buf_drop(&r.pending);
    buf_drop(&hello);
}

// Whether this PC still plays what a session sent that has stopped since.
static bool cast_plays_on(struct spt_cast *c) {
    return spt_cast_clock_is_synced(&c->clock) &&
           spt_cast_feed_plays(&c->feed, spt_cast_clock_server_now(&c->clock, spt_cast_now_us()));
}

static void cast_connection_run(void *arg) {
    struct spt_cast *c = arg;
    struct cast_failure f;
    buf_init(&f.context, c->a);
    struct buf text;
    buf_init(&text, c->a);
    str server = buf_str(&c->server);
    uint64_t there = platform_timer_ms(); // when the session was there last, or this began
    bool said = false;                    // that it isn't, since then
    struct spt_tries tries;               // why it isn't, each reason said once
    spt_tries_init(&tries, c->a);
    while (!cast_stopping(c)) {
        if (platform_desktop_away()) { // no speaker, and nobody to hear one, until somebody signs in
            spt_problem_clear(spt_problem_audio);
            (void)cast_pause(c, CAST_RECONNECT_MS, false);
            there = platform_timer_ms();
            said = false;
            continue;
        }
        const uint64_t from = platform_timer_ms();
        buf_clear(&f.context);
        f.root = (struct error){0};
        f.unreached = false;
        if (c->own) cast_own_connect(c, &f);
        else cast_connect(c, &f);
        const uint64_t now = platform_timer_ms();
        if (now - from >= CAST_RECONNECT_MS) {
            there = now;
            said = false;
            // a machine that is off takes as long to be found out as a short connection
            if (!spt_problem_get(spt_problem_audio, nullptr)) spt_tries_worked(&tries);
        }
        const bool moves = c->own && now - there < CAST_MOVES_MS;
        if (!cast_stopping(c) && !(moves && (said || cast_plays_on(c)))) {
            said = true;
            buf_clear(&text);
            if (f.context.len > 0) buf_format(&text, "%.*s: ", (int)f.context.len, f.context.ptr);
            buf_format(&text, "%s", f.root.text);
            if (c->own) {
                if (spt_tries_new(&tries, buf_str(&text))) {
                    spt_log(spt_log_warn, "The cast from the session ended: %.*s", (int)text.len, text.ptr);
                }
                buf_clear(&text);
                buf_format(&text,
                           f.unreached ? "No sound from the music session: %s; still trying"
                                       : "No sound: the music session sends none this PC can play: %s",
                           f.root.text);
            } else {
                if (spt_tries_new(&tries, buf_str(&text))) {
                    spt_log(spt_log_warn, "The cast connection to %.*s ended: %.*s", (int)server.len, server.ptr,
                            (int)text.len, text.ptr);
                }
                buf_clear(&text);
                // the screen says it in plain words: the log above has the error itself
                if (f.unreached) {
                    buf_put(&text, STR("No sound: the house's music session doesn't answer"));
                } else {
                    buf_format(&text, "No sound: the music session on %.*s sends none this PC can play: %s",
                               (int)server.len, server.ptr, f.root.text);
                }
            }
            spt_problem_set(spt_problem_audio, buf_str(&text));
        }
        const uint64_t pause = moves    ? CAST_MOVES_RECONNECT_MS
                               : c->own ? CAST_RECONNECT_MS
                                        : spt_tries_pause(&tries);
        (void)cast_pause(c, pause, false);
    }
    spt_tries_drop(&tries);
    buf_drop(&text);
    buf_drop(&f.context);
}

// --- The other threads ----------------------------------------------------------------------------------

static void cast_output_run(void *arg) { spt_cast_outputs_run(arg); }

// Feeds the visualization from what the sound card plays.
static void cast_vis_run(void *arg) {
    struct spt_cast *c = arg;
    bool active = false;
    for (;;) {
        struct spt_cast_played p;
        enum platform_recv got = platform_queue_recv_ms(c->played, &p, active ? CAST_SILENCE_MS : UINT64_MAX);
        if (got == platform_recv_closed) break;
        if (got == platform_recv_timeout) {
            if (active && c->hooks.vis_stop != nullptr) c->hooks.vis_stop(c->hooks.ctx);
            active = false;
            continue;
        }
        c->hooks.vis_push(c->hooks.ctx, p.rate, p.samples, p.len);
        active = true;
        alloc_c_free(c->a, p.samples, ALLOC_SITE);
    }
}

STATUS enum status spt_cast_start(struct spt_cast *c, struct error *err) {
    platform_mutex_lock(&c->chosen_lock);
    for (size_t i = 0; i < c->chosen.len; i++) platform_buf_list_push(&c->outputs.chosen, buf_str(&c->chosen.items[i]));
    platform_mutex_unlock(&c->chosen_lock);
    if (c->played != nullptr &&
        platform_thread_start(cast_vis_run, c, 0, "cast-visualization", &c->vis_thread, err) != status_ok) {
        c->vis_thread = nullptr;
        return status_failed;
    }
    if (platform_thread_start(cast_output_run, &c->outputs, 0, "cast-output", &c->output_thread, err) != status_ok) {
        c->output_thread = nullptr;
        return status_failed;
    }
    if (platform_thread_start(cast_connection_run, c, 0, "cast-connection", &c->connection_thread, err) !=
        status_ok) {
        c->connection_thread = nullptr;
        return status_failed;
    }
    return status_ok;
}

// --- What the app asks of it ----------------------------------------------------------------------------

bool spt_cast_is_listening(struct spt_cast *c) { return c != nullptr && !atomic_load(&c->muted); }

void spt_cast_toggle_listening(struct spt_cast *c) {
    if (c == nullptr) return;
    spt_cast_set_muted(c, !atomic_load(&c->muted));
}

void spt_cast_output_names(struct spt_cast *c, struct platform_buf_list *out) {
    if (c == nullptr) return;
    struct error err = {0};
    struct platform_buf_list names;
    platform_buf_list_init(&names, out->a);
    if (c->devices.names(c->devices.ctx, &names, &err) == status_ok) {
        for (size_t i = 0; i < names.len; i++) platform_buf_list_push(out, buf_str(&names.items[i]));
    } else {
        spt_log(spt_log_warn, "Failed to list the audio outputs: %s", err.text);
    }
    platform_buf_list_drop(&names);
}

enum spt_cast_output_choice spt_cast_output_choice(struct spt_cast *c, str name) {
    if (c == nullptr) return spt_cast_output_off;
    platform_mutex_lock(&c->default_lock);
    bool is_default = c->has_default_output && str_eq(buf_str(&c->default_output), name);
    platform_mutex_unlock(&c->default_lock);
    if (is_default) return spt_cast_output_default;
    platform_mutex_lock(&c->chosen_lock);
    bool chosen = false;
    for (size_t i = 0; i < c->chosen.len; i++) chosen = chosen || str_eq(buf_str(&c->chosen.items[i]), name);
    platform_mutex_unlock(&c->chosen_lock);
    return chosen ? spt_cast_output_on : spt_cast_output_off;
}

void spt_cast_toggle_output(struct spt_cast *c, str name) {
    if (c == nullptr || spt_cast_output_choice(c, name) == spt_cast_output_default) return;
    platform_mutex_lock(&c->chosen_lock);
    struct platform_buf_list kept;
    platform_buf_list_init(&kept, c->a);
    bool found = false;
    for (size_t i = 0; i < c->chosen.len; i++) {
        str chosen = buf_str(&c->chosen.items[i]);
        if (!found && str_eq(chosen, name)) {
            found = true;
        } else {
            platform_buf_list_push(&kept, chosen);
        }
    }
    if (found) {
        spt_log(spt_log_info, "Cast: %.*s no longer plays here", (int)name.len, name.ptr);
    } else {
        platform_buf_list_push(&kept, name);
        spt_log(spt_log_info, "Cast: %.*s plays here too", (int)name.len, name.ptr);
    }
    platform_buf_list_drop(&c->chosen);
    c->chosen = kept;
    struct spt_cast_event e = {.kind = spt_cast_event_chosen};
    buf_init(&e.name, c->a);
    platform_buf_list_init(&e.names, c->a);
    for (size_t i = 0; i < c->chosen.len; i++) platform_buf_list_push(&e.names, buf_str(&c->chosen.items[i]));
    if (!platform_queue_send(c->changes, &e)) spt_cast_event_drop(&e);
    cast_save_chosen(c);
    platform_mutex_unlock(&c->chosen_lock);
}

void spt_cast_leave(struct spt_cast *c) {
    if (c != nullptr) cast_send_client_info(c, true);
}

void spt_cast_set_muted(struct spt_cast *c, bool muted) {
    if (c == nullptr) return;
    atomic_store(&c->muted, muted);
    spt_drawn_changed();
    cast_save_muted(c, muted);
    spt_log(spt_log_info, "Cast: %s", muted ? "play here off" : "play here on");
    cast_send_client_info(c, muted);
}

void spt_cast_mute_hook(void *ctx, bool muted) { spt_cast_set_muted(ctx, muted); }

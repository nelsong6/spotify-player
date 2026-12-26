// house: counter
// Snapcast's binary protocol, the client's side (cast/protocol.rs). The bytes come from the cast
// server, so every size is checked before it is used.
#include "cast_wire.h"

#include <stdckdint.h>
#include <string.h>

DECL_DESCRIBE(spt_cast_settings, SPT_CAST_SETTINGS_FIELDS);

#if defined(__x86_64__) || defined(_M_X64)
#define CAST_ARCH "x86_64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define CAST_ARCH "aarch64"
#else
#define CAST_ARCH "unknown"
#endif

#ifdef _WIN32
#define CAST_OS "windows"
#elif defined(__APPLE__)
#define CAST_OS "macos"
#else
#define CAST_OS "linux"
#endif

static uint8_t wire_byte(str b, size_t i) { return (uint8_t)b.ptr[i]; }

static uint16_t wire_u16(str b, size_t i) {
    size_t j = 0;
    if (ckd_add(&j, i, 1)) fault("cast: a field's offset overflows");
    return (uint16_t)(wire_byte(b, i) | (uint16_t)(wire_byte(b, j) << 8U));
}

static uint32_t wire_u32(str b, size_t i) {
    uint32_t v = 0;
    for (size_t k = 0; k < 4; k++) {
        size_t at = 0;
        if (ckd_add(&at, i, k)) fault("cast: a field's offset overflows");
        v |= (uint32_t)wire_byte(b, at) << (8U * (unsigned)k);
    }
    return v;
}

static int32_t wire_i32(str b, size_t i) { return (int32_t)wire_u32(b, i); }

// A timestamp from whole seconds and the microseconds past them.
static int64_t wire_join(int32_t sec, int32_t usec) { return ((int64_t)sec * 1000000) + (int64_t)usec; }

// A timestamp as whole seconds and the microseconds past them, the seconds rounded down.
static void wire_split(int64_t us, int32_t *sec, int32_t *usec) {
    int64_t s = us / 1000000;
    int64_t u = us % 1000000;
    if (u < 0) {
        s -= 1;
        u += 1000000;
    }
    *sec = (int32_t)s;
    *usec = (int32_t)u;
}

static void wire_put_u16(struct buf *out, uint16_t v) {
    buf_put_byte(out, (char)(uint8_t)(v & 0xffU));
    buf_put_byte(out, (char)(uint8_t)(v >> 8U));
}

static void wire_put_u32(struct buf *out, uint32_t v) {
    for (unsigned k = 0; k < 4; k++) {
        buf_put_byte(out, (char)(uint8_t)((v >> (8U * k)) & 0xffU));
    }
}

void spt_cast_header_parse(str bytes, struct spt_cast_header *out) {
    if (bytes.len < SPT_CAST_HEADER_SIZE) fault("cast: a header needs 26 bytes");
    *out = (struct spt_cast_header){
        .kind = wire_u16(bytes, 0),
        .id = wire_u16(bytes, 2),
        .refers_to = wire_u16(bytes, 4),
        .sent = wire_join(wire_i32(bytes, 6), wire_i32(bytes, 10)),
        .received = wire_join(wire_i32(bytes, 14), wire_i32(bytes, 18)),
        .size = wire_u32(bytes, 22),
    };
}

void spt_cast_header_write(const struct spt_cast_header *h, struct buf *out) {
    int32_t times[4];
    wire_split(h->sent, &times[0], &times[1]);
    wire_split(h->received, &times[2], &times[3]);
    wire_put_u16(out, h->kind);
    wire_put_u16(out, h->id);
    wire_put_u16(out, h->refers_to);
    for (size_t i = 0; i < 4; i++) {
        wire_put_u32(out, (uint32_t)times[i]);
    }
    wire_put_u32(out, h->size);
}

void spt_cast_message_init(struct spt_cast_message *m, struct allocator *a) {
    *m = (struct spt_cast_message){0};
    buf_init(&m->error, a);
}

void spt_cast_message_drop(struct spt_cast_message *m) { buf_drop(&m->error); }

bool spt_cast_split(str bytes, struct spt_cast_header *header, str *body, size_t *used) {
    if (bytes.len < SPT_CAST_HEADER_SIZE) return false;
    spt_cast_header_parse(bytes, header);
    size_t end = 0;
    if (ckd_add(&end, SPT_CAST_HEADER_SIZE, (size_t)header->size) || bytes.len < end) return false;
    *body = str_slice(bytes, SPT_CAST_HEADER_SIZE, (size_t)header->size);
    *used = end;
    return true;
}

// The body read so far.
struct wire_cursor {
    str buf;
    size_t pos;
};

STATUS static enum status wire_take(struct wire_cursor *c, size_t n, str *out, struct error *err) {
    size_t end = 0;
    if (ckd_add(&end, c->pos, n) || end > c->buf.len) {
        error_set(err, "message ends early");
        return status_failed;
    }
    *out = str_slice(c->buf, c->pos, n);
    c->pos = end;
    return status_ok;
}

STATUS static enum status wire_take_u32(struct wire_cursor *c, uint32_t *out, struct error *err) {
    str b;
    if (wire_take(c, 4, &b, err) != status_ok) return status_failed;
    *out = wire_u32(b, 0);
    return status_ok;
}

STATUS static enum status wire_take_i32(struct wire_cursor *c, int32_t *out, struct error *err) {
    uint32_t u = 0;
    if (wire_take_u32(c, &u, err) != status_ok) return status_failed;
    *out = (int32_t)u;
    return status_ok;
}

// A length-prefixed field.
STATUS static enum status wire_sized(struct wire_cursor *c, str *out, struct error *err) {
    uint32_t n = 0;
    if (wire_take_u32(c, &n, err) != status_ok) return status_failed;
    return wire_take(c, (size_t)n, out, err);
}

// A RIFF WAVE header's sample rate, channel count and bit depth.
STATUS static enum status wire_wav_header(str b, struct spt_cast_format *out, struct error *err) {
    if (b.len < 12 || !str_eq(str_slice(b, 0, 4), STR("RIFF")) || !str_eq(str_slice(b, 8, 4), STR("WAVE"))) {
        error_set(err, "not a RIFF WAVE header");
        return status_failed;
    }
    size_t pos = 12;
    for (;;) {
        size_t data_at = 0;
        if (ckd_add(&data_at, pos, 8) || data_at > b.len) break;
        str id = str_slice(b, pos, 4);
        size_t len_at = 0;
        if (ckd_add(&len_at, pos, 4)) break;
        size_t len = (size_t)wire_u32(b, len_at);
        size_t left = 0;
        if (ckd_sub(&left, b.len, data_at)) break;
        if (str_eq(id, STR("fmt ")) && left >= 16) {
            str data = str_slice(b, data_at, left);
            *out = (struct spt_cast_format){
                .channels = wire_u16(data, 2),
                .rate = wire_u32(data, 4),
                .bits = wire_u16(data, 14),
            };
            return status_ok;
        }
        if (ckd_add(&pos, data_at, len)) break;
    }
    error_set(err, "the WAVE header has no fmt chunk");
    return status_failed;
}

enum status spt_cast_parse_body(uint16_t kind, str body, struct spt_cast_message *m, struct error *err) {
    struct wire_cursor c = {.buf = body};
    buf_clear(&m->error);
    m->payload = (str){0};
    switch (kind) {
    case SPT_CAST_CODEC_HEADER: {
        str codec, header;
        if (wire_sized(&c, &codec, err) != status_ok) return status_failed;
        if (!str_eq(codec, STR("pcm"))) {
            error_set(err, "unsupported codec %.*s: the server must stream pcm", (int)codec.len, codec.ptr);
            return status_failed;
        }
        if (wire_sized(&c, &header, err) != status_ok) return status_failed;
        m->kind = spt_cast_codec_header;
        return wire_wav_header(header, &m->format, err);
    }
    case SPT_CAST_WIRE_CHUNK: {
        int32_t sec = 0, usec = 0;
        if (wire_take_i32(&c, &sec, err) != status_ok || wire_take_i32(&c, &usec, err) != status_ok ||
            wire_sized(&c, &m->payload, err) != status_ok) {
            return status_failed;
        }
        m->kind = spt_cast_wire_chunk;
        m->timestamp = wire_join(sec, usec);
        return status_ok;
    }
    case SPT_CAST_SERVER_SETTINGS: {
        str json;
        if (wire_sized(&c, &json, err) != status_ok) return status_failed;
        m->kind = spt_cast_server_settings;
        return decl_json_read(&spt_cast_settings_decl, json, &m->settings, m->error.a, err);
    }
    case SPT_CAST_TIME: {
        int32_t sec = 0, usec = 0;
        if (wire_take_i32(&c, &sec, err) != status_ok || wire_take_i32(&c, &usec, err) != status_ok) {
            return status_failed;
        }
        m->kind = spt_cast_time;
        m->latency = wire_join(sec, usec);
        return status_ok;
    }
    case SPT_CAST_ERROR: {
        uint32_t code = 0;
        str error, detail;
        if (wire_take_u32(&c, &code, err) != status_ok || wire_sized(&c, &error, err) != status_ok ||
            wire_sized(&c, &detail, err) != status_ok) {
            return status_failed;
        }
        m->kind = spt_cast_error;
        buf_put(&m->error, error);
        buf_put(&m->error, STR(": "));
        buf_put(&m->error, detail);
        return status_ok;
    }
    case SPT_CAST_VOLUME: {
        uint32_t volume = 0;
        if (wire_take_u32(&c, &volume, err) != status_ok) return status_failed;
        if (volume > UINT16_MAX) {
            error_set(err, "a volume of %u, more than all", (unsigned)volume);
            return status_failed;
        }
        m->kind = spt_cast_volume;
        m->volume = (uint16_t)volume;
        return status_ok;
    }
    default:
        m->kind = spt_cast_other;
        m->other = kind;
        return status_ok;
    }
}

void spt_cast_frame(struct buf *out, uint16_t kind, uint16_t id, int64_t sent, str body) {
    if (body.len > UINT32_MAX) fault("cast: a message's body is too long");
    struct spt_cast_header h = {.kind = kind, .id = id, .sent = sent, .size = (uint32_t)body.len};
    spt_cast_header_write(&h, out);
    buf_put(out, body);
}

// A JSON body: its length, then the JSON.
static void wire_json_frame(struct buf *out, uint16_t kind, int64_t now, str json) {
    if (json.len > UINT32_MAX) fault("cast: a message's body is too long");
    struct buf body;
    buf_init(&body, out->a);
    wire_put_u32(&body, (uint32_t)json.len);
    buf_put(&body, json);
    spt_cast_frame(out, kind, 0, now, buf_str(&body));
    buf_drop(&body);
}

void spt_cast_hello(struct buf *out, str id, str host, str version, int64_t now) {
    struct buf json;
    buf_init(&json, out->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &json, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("Arch"));
    decl_json_string(&w, STR(CAST_ARCH));
    decl_json_key(&w, STR("ClientName"));
    decl_json_string(&w, STR("spotify_player"));
    decl_json_key(&w, STR("HostName"));
    decl_json_string(&w, host);
    decl_json_key(&w, STR("ID"));
    decl_json_string(&w, id);
    decl_json_key(&w, STR("Instance"));
    decl_json_i64(&w, 1);
    decl_json_key(&w, STR("MAC"));
    decl_json_string(&w, STR("00:00:00:00:00:00"));
    decl_json_key(&w, STR("OS"));
    decl_json_string(&w, STR(CAST_OS));
    decl_json_key(&w, STR("SnapStreamProtocolVersion"));
    decl_json_i64(&w, 2);
    decl_json_key(&w, STR("Version"));
    decl_json_string(&w, version);
    decl_json_key(&w, STR("Volume"));
    decl_json_bool(&w, true);
    decl_json_object_end(&w);
    wire_json_frame(out, SPT_CAST_HELLO, now, buf_str(&json));
    buf_drop(&json);
}

void spt_cast_time_request(struct buf *out, uint16_t id, int64_t now) {
    static const char zeros[8] = {0};
    spt_cast_frame(out, SPT_CAST_TIME, id, now, (str){zeros, sizeof zeros});
}

// serde_json keeps json!'s order (its preserve_order feature is on): volume, then muted.
void spt_cast_client_info(struct buf *out, bool muted, int64_t now) {
    struct buf json;
    buf_init(&json, out->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &json, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("volume"));
    decl_json_i64(&w, 100);
    decl_json_key(&w, STR("muted"));
    decl_json_bool(&w, muted);
    decl_json_object_end(&w);
    wire_json_frame(out, SPT_CAST_CLIENT_INFO, now, buf_str(&json));
    buf_drop(&json);
}

// --- The server's side (SES-1020's P13): what snapserver sent, now sent by the session over the PCs' link ----------

void spt_cast_say_settings(struct buf *out, const struct spt_cast_settings *s, int64_t now) {
    struct buf json;
    buf_init(&json, out->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &json, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("bufferMs"));
    decl_json_i64(&w, s->buffer_ms);
    decl_json_key(&w, STR("latency"));
    decl_json_i64(&w, s->latency);
    decl_json_key(&w, STR("muted"));
    decl_json_bool(&w, s->muted);
    decl_json_key(&w, STR("volume"));
    decl_json_i64(&w, s->volume);
    decl_json_key(&w, STR("stream"));
    decl_json_i64(&w, s->stream);
    decl_json_object_end(&w);
    wire_json_frame(out, SPT_CAST_SERVER_SETTINGS, now, buf_str(&json));
    buf_drop(&json);
}

// snapserver's pcm codec header: "pcm", then a 44-byte RIFF WAVE header with no data.
void spt_cast_say_codec_header(struct buf *out, struct spt_cast_format f, int64_t now) {
    struct buf body;
    buf_init(&body, out->a);
    wire_put_u32(&body, 3);
    buf_put(&body, STR("pcm"));
    wire_put_u32(&body, 44);
    const uint32_t frame_bytes = (uint32_t)f.channels * (uint32_t)(f.bits / 8U);
    buf_put(&body, STR("RIFF"));
    wire_put_u32(&body, 36);
    buf_put(&body, STR("WAVEfmt "));
    wire_put_u32(&body, 16);
    wire_put_u16(&body, 1); // PCM
    wire_put_u16(&body, f.channels);
    wire_put_u32(&body, f.rate);
    wire_put_u32(&body, f.rate * frame_bytes);
    wire_put_u16(&body, (uint16_t)frame_bytes);
    wire_put_u16(&body, f.bits);
    buf_put(&body, STR("data"));
    wire_put_u32(&body, 0);
    spt_cast_frame(out, SPT_CAST_CODEC_HEADER, 0, now, buf_str(&body));
    buf_drop(&body);
}

void spt_cast_say_chunk(struct buf *out, int64_t timestamp, str pcm, int64_t now) {
    if (pcm.len > UINT32_MAX - 12U) fault("cast: a chunk is too long");
    int32_t sec = 0, usec = 0;
    wire_split(timestamp, &sec, &usec);
    struct spt_cast_header h = {.kind = SPT_CAST_WIRE_CHUNK, .sent = now, .size = (uint32_t)pcm.len + 12U};
    spt_cast_header_write(&h, out);
    wire_put_u32(out, (uint32_t)sec);
    wire_put_u32(out, (uint32_t)usec);
    wire_put_u32(out, (uint32_t)pcm.len);
    buf_put(out, pcm);
}

void spt_cast_say_volume(struct buf *out, uint16_t volume, int64_t now) {
    struct spt_cast_header h = {.kind = SPT_CAST_VOLUME, .sent = now, .size = 4};
    spt_cast_header_write(&h, out);
    wire_put_u32(out, volume);
}

void spt_cast_time_answer(struct buf *out, const struct spt_cast_header *request, int64_t received, int64_t now) {
    int32_t sec = 0, usec = 0;
    wire_split(received - request->sent, &sec, &usec);
    struct spt_cast_header h = {
        .kind = SPT_CAST_TIME, .refers_to = request->id, .sent = now, .received = received, .size = 8};
    spt_cast_header_write(&h, out);
    wire_put_u32(out, (uint32_t)sec);
    wire_put_u32(out, (uint32_t)usec);
}

// The fields the server reads of what a client says: its hello's ID and Volume (an older PC says none), and its client
// info's muting.
#define SPT_CAST_HELLO_SAID_FIELDS(X)                                                                                  \
    X(string, id, "ID")                                                                                                \
    X(bool, volume, "Volume", .flags = DECL_DEFAULT)
DECL_RECORD(spt_cast_hello_said, SPT_CAST_HELLO_SAID_FIELDS);
DECL_DESCRIBE(spt_cast_hello_said, SPT_CAST_HELLO_SAID_FIELDS);
#define SPT_CAST_INFO_SAID_FIELDS(X) X(bool, muted, "muted")
DECL_RECORD(spt_cast_info_said, SPT_CAST_INFO_SAID_FIELDS);
DECL_DESCRIBE(spt_cast_info_said, SPT_CAST_INFO_SAID_FIELDS);

enum status spt_cast_client_said(str bytes, struct spt_cast_said *out, struct error *err) {
    out->header = (struct spt_cast_header){};
    out->muted = false;
    out->volume = false;
    buf_clear(&out->id);
    struct spt_cast_header h;
    str body;
    size_t used = 0;
    if (!spt_cast_split(bytes, &h, &body, &used) || used != bytes.len) {
        error_set(err, "not one whole Snapcast message");
        return status_failed;
    }
    out->header = h;
    struct wire_cursor c = {.buf = body};
    switch (h.kind) {
    case SPT_CAST_HELLO: {
        str json;
        if (wire_sized(&c, &json, err) != status_ok) return status_failed;
        struct spt_cast_hello_said hello = {};
        if (decl_json_read(&spt_cast_hello_said_decl, json, &hello, out->id.a, err) != status_ok) return status_failed;
        buf_clear(&out->id);
        buf_put(&out->id, buf_str(&hello.id));
        out->volume = hello.volume;
        decl_drop(&spt_cast_hello_said_decl, &hello);
        if (out->id.len == 0) {
            error_set(err, "the hello names no ID");
            return status_failed;
        }
        return status_ok;
    }
    case SPT_CAST_CLIENT_INFO: {
        str json;
        if (wire_sized(&c, &json, err) != status_ok) return status_failed;
        struct spt_cast_info_said info = {};
        if (decl_json_read(&spt_cast_info_said_decl, json, &info, out->id.a, err) != status_ok) return status_failed;
        out->muted = info.muted;
        decl_drop(&spt_cast_info_said_decl, &info);
        return status_ok;
    }
    case SPT_CAST_TIME: return status_ok;
    default: error_set(err, "a client sends no message of type %u", (unsigned)h.kind); return status_failed;
    }
}

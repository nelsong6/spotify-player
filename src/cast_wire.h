// Snapcast's binary protocol, the client's side (cast/protocol.rs):
// <https://github.com/badaix/snapcast/blob/master/doc/binary_protocol.md>. Every message is a
// 26-byte little-endian header followed by its typed body.
#ifndef SPT_CAST_WIRE_H
#define SPT_CAST_WIRE_H

#include "base.h"
#include "decl.h"

#define SPT_CAST_HEADER_SIZE ((size_t)26)

#define SPT_CAST_CODEC_HEADER ((uint16_t)1)
#define SPT_CAST_WIRE_CHUNK ((uint16_t)2)
#define SPT_CAST_SERVER_SETTINGS ((uint16_t)3)
#define SPT_CAST_TIME ((uint16_t)4)
#define SPT_CAST_HELLO ((uint16_t)5)
#define SPT_CAST_CLIENT_INFO ((uint16_t)7)
#define SPT_CAST_ERROR ((uint16_t)8)
// None of Snapcast's: the session's volume, to a PC whose hello says that it applies it itself. Its chunks come at full
// volume then, so a change is heard at once, not once what it has of them has been played.
#define SPT_CAST_VOLUME ((uint16_t)100)

// Times are microseconds, sent as whole seconds and the microseconds past them.
struct spt_cast_header {
    uint16_t kind;
    uint16_t id;
    uint16_t refers_to;
    int64_t sent;
    int64_t received;
    uint32_t size;
};

// The header at the start of bytes, which holds at least SPT_CAST_HEADER_SIZE of them.
void spt_cast_header_parse(str bytes, struct spt_cast_header *out);
// The header's 26 bytes, appended to out.
void spt_cast_header_write(const struct spt_cast_header *h, struct buf *out);

// The PCM layout the server streams in.
struct spt_cast_format {
    uint32_t rate;
    uint16_t channels;
    uint16_t bits;
};

// stream isn't Snapcast's: the number of what the session sends (cast_serve.h); 0: an older ix's, which has none.
#define SPT_CAST_SETTINGS_FIELDS(X)                                                                                    \
    X(i64, buffer_ms, "bufferMs")                                                                                      \
    X(i64, latency, "latency")                                                                                         \
    X(bool, muted, "muted")                                                                                            \
    X(u8, volume, "volume")                                                                                            \
    X(i64, stream, "stream", .flags = DECL_DEFAULT)
DECL_RECORD(spt_cast_settings, SPT_CAST_SETTINGS_FIELDS);

enum spt_cast_message_kind : uint8_t {
    spt_cast_codec_header,
    spt_cast_wire_chunk,
    spt_cast_server_settings,
    // The server's answer to a time request: client-to-server latency as the server measured it.
    spt_cast_time,
    spt_cast_error,
    spt_cast_volume,
    spt_cast_other,
};

struct spt_cast_message {
    enum spt_cast_message_kind kind;
    struct spt_cast_format format;    // codec header
    int64_t timestamp;                // wire chunk
    str payload;                      // wire chunk: the PCM, inside the body it was read from
    struct spt_cast_settings settings; // server settings
    int64_t latency;                  // time
    struct buf error;                 // error: "{error}: {detail}"
    uint16_t volume;                  // volume: the session's, 0 to 65535
    uint16_t other;                   // other: its type
};

void spt_cast_message_init(struct spt_cast_message *m, struct allocator *a);
void spt_cast_message_drop(struct spt_cast_message *m);

// The whole message at the start of bytes, when it has all arrived: its header and body, and how
// many bytes it took. False when more is needed.
bool spt_cast_split(str bytes, struct spt_cast_header *header, str *body, size_t *used);
// A message's body of the header's kind, into m (which it clears). On failure err holds why, as the
// Rust's root cause words it; the caller adds "parse a message of type N".
STATUS enum status spt_cast_parse_body(uint16_t kind, str body, struct spt_cast_message *m, struct error *err);

// The messages a client sends, appended to out. now is this PC's clock in microseconds.
void spt_cast_hello(struct buf *out, str id, str host, str version, int64_t now);
void spt_cast_time_request(struct buf *out, uint16_t id, int64_t now);
void spt_cast_client_info(struct buf *out, bool muted, int64_t now);
// A message of kind with body, as the client frames it (exposed for the tests' fake server).
void spt_cast_frame(struct buf *out, uint16_t kind, uint16_t id, int64_t sent, str body);

// --- The server's side (SES-1020's P13): the session sends what snapserver sent, over the PCs' link --------------

// The server settings it sends a client at its hello, and again when another PC mutes or unmutes it.
void spt_cast_say_settings(struct buf *out, const struct spt_cast_settings *s, int64_t now);
// The codec header: pcm, with its RIFF WAVE header's rate, channels and bits.
void spt_cast_say_codec_header(struct buf *out, struct spt_cast_format f, int64_t now);
// A wire chunk of PCM recorded at server time timestamp.
void spt_cast_say_chunk(struct buf *out, int64_t timestamp, str pcm, int64_t now);
// The session's volume: before the first chunk, and as it changes.
void spt_cast_say_volume(struct buf *out, uint16_t volume, int64_t now);
// The answer to a time request that arrived at received: the latency the server measured (received less the
// request's sent), and its own clock now in the header, as snapserver answers it.
void spt_cast_time_answer(struct buf *out, const struct spt_cast_header *request, int64_t received, int64_t now);

// What a client said in one message: a hello's ID (the PC) and volume, a client info's muting, or a time request.
struct spt_cast_said {
    struct spt_cast_header header;
    struct buf id; // a hello's
    bool volume;   // a hello's: the PC applies the session's volume itself
    bool muted;    // a client info's
};
// One whole message a client sent, into out (whose id is init'd by the caller). Fails on anything else.
STATUS enum status spt_cast_client_said(str bytes, struct spt_cast_said *out, struct error *err);

#endif

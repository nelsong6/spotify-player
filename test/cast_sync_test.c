// The home cast's wire and timing, as the Rust's own tests in cast/protocol.rs, clock.rs,
// resample.rs and stream.rs check them.
#include "../src/cast_sync.h"
#include "../src/cast_wire.h"
#include "check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static struct allocator *heap(void) { return alloc_heap(); }

// --- The protocol ---------------------------------------------------------------------------------------

static void put_u32(struct buf *b, uint32_t v) {
    for (unsigned k = 0; k < 4; k++) buf_put_byte(b, (char)(uint8_t)((v >> (8U * k)) & 0xffU));
}

static void put_u16(struct buf *b, uint16_t v) {
    buf_put_byte(b, (char)(uint8_t)(v & 0xffU));
    buf_put_byte(b, (char)(uint8_t)(v >> 8U));
}

static void sized(struct buf *b, str s) {
    put_u32(b, (uint32_t)s.len);
    buf_put(b, s);
}

static void wav_header(struct buf *b, uint32_t rate, uint16_t channels, uint16_t bits) {
    buf_put(b, (str){"RIFF\0\0\0\0WAVEfmt ", 16});
    put_u32(b, 16);
    put_u16(b, 1);
    put_u16(b, channels);
    put_u32(b, rate);
    put_u32(b, rate * channels * bits / 8);
    put_u16(b, (uint16_t)(channels * bits / 8));
    put_u16(b, bits);
    buf_put(b, (str){"data\0\0\0\0", 8});
}

// Reads the one message in bytes into m.
static bool read_message(str bytes, struct spt_cast_header *h, struct spt_cast_message *m, struct error *err) {
    str body;
    size_t used = 0;
    if (!spt_cast_split(bytes, h, &body, &used) || used != bytes.len) return false;
    return spt_cast_parse_body(h->kind, body, m, err) == status_ok;
}

static void header_round_trips_negative_and_large_times(void) {
    struct spt_cast_header h = {.kind = SPT_CAST_TIME,
                                .id = 7,
                                .refers_to = 3,
                                .sent = -1500000,
                                .received = 1761000000123456,
                                .size = 8};
    struct buf out;
    buf_init(&out, heap());
    spt_cast_header_write(&h, &out);
    CHECK(out.len == SPT_CAST_HEADER_SIZE);
    struct spt_cast_header parsed;
    spt_cast_header_parse(buf_str(&out), &parsed);
    CHECK(parsed.sent == -1500000);
    // the seconds are 32 bits on the wire, as the Rust's i32 split truncates them
    int64_t sec = 1761000000123456 / 1000000;
    CHECK(parsed.received == (((int64_t)(int32_t)sec) * 1000000) + 123456);
    CHECK(parsed.kind == SPT_CAST_TIME && parsed.id == 7 && parsed.refers_to == 3 && parsed.size == 8);
    buf_drop(&out);
}

static void reads_a_pcm_codec_header(void) {
    struct buf body, msg, wav;
    buf_init(&body, heap());
    buf_init(&msg, heap());
    buf_init(&wav, heap());
    sized(&body, STR("pcm"));
    wav_header(&wav, 44100, 2, 16);
    sized(&body, buf_str(&wav));
    spt_cast_frame(&msg, SPT_CAST_CODEC_HEADER, 0, 0, buf_str(&body));
    struct spt_cast_header h;
    struct spt_cast_message m;
    spt_cast_message_init(&m, heap());
    struct error err = {0};
    CHECK(read_message(buf_str(&msg), &h, &m, &err));
    CHECK(m.kind == spt_cast_codec_header);
    CHECK(m.format.rate == 44100 && m.format.channels == 2 && m.format.bits == 16);
    spt_cast_message_drop(&m);
    buf_drop(&body);
    buf_drop(&msg);
    buf_drop(&wav);
}

static void refuses_a_codec_other_than_pcm(void) {
    struct buf body, msg;
    buf_init(&body, heap());
    buf_init(&msg, heap());
    sized(&body, STR("flac"));
    sized(&body, STR("fLaC"));
    spt_cast_frame(&msg, SPT_CAST_CODEC_HEADER, 0, 0, buf_str(&body));
    struct spt_cast_header h;
    struct spt_cast_message m;
    spt_cast_message_init(&m, heap());
    struct error err = {0};
    CHECK(!read_message(buf_str(&msg), &h, &m, &err));
    CHECK(str_eq(error_text(&err), STR("unsupported codec flac: the server must stream pcm")));
    spt_cast_message_drop(&m);
    buf_drop(&body);
    buf_drop(&msg);
}

static void reads_a_wire_chunk(void) {
    struct buf body, msg;
    buf_init(&body, heap());
    buf_init(&msg, heap());
    put_u32(&body, 12);
    put_u32(&body, 345678);
    sized(&body, (str){"\x01\x02\x03\x04", 4});
    spt_cast_frame(&msg, SPT_CAST_WIRE_CHUNK, 0, 5, buf_str(&body));
    struct spt_cast_header h;
    struct spt_cast_message m;
    spt_cast_message_init(&m, heap());
    struct error err = {0};
    CHECK(read_message(buf_str(&msg), &h, &m, &err));
    CHECK(h.sent == 5);
    CHECK(m.kind == spt_cast_wire_chunk && m.timestamp == 12345678);
    CHECK(str_eq(m.payload, (str){"\x01\x02\x03\x04", 4}));
    // a message not all there yet waits for the rest
    str body_part;
    size_t used = 0;
    CHECK(!spt_cast_split(str_slice(buf_str(&msg), 0, msg.len - 1), &h, &body_part, &used));
    CHECK(!spt_cast_split(str_slice(buf_str(&msg), 0, 25), &h, &body_part, &used));
    // a body shorter than it says ends early
    CHECK(spt_cast_parse_body(SPT_CAST_WIRE_CHUNK, str_slice(buf_str(&body), 0, 10), &m, &err) == status_failed);
    CHECK(str_eq(error_text(&err), STR("message ends early")));
    spt_cast_message_drop(&m);
    buf_drop(&body);
    buf_drop(&msg);
}

static void reads_server_settings_time_and_errors(void) {
    struct buf body, msg;
    buf_init(&body, heap());
    buf_init(&msg, heap());
    sized(&body, STR("{\"bufferMs\":600,\"latency\":0,\"muted\":true,\"volume\":80}"));
    spt_cast_frame(&msg, SPT_CAST_SERVER_SETTINGS, 0, 0, buf_str(&body));
    struct spt_cast_header h;
    struct spt_cast_message m;
    spt_cast_message_init(&m, heap());
    struct error err = {0};
    CHECK(read_message(buf_str(&msg), &h, &m, &err));
    CHECK(m.kind == spt_cast_server_settings);
    CHECK(m.settings.buffer_ms == 600 && m.settings.latency == 0 && m.settings.muted && m.settings.volume == 80);

    buf_clear(&body);
    buf_clear(&msg);
    put_u32(&body, (uint32_t)-1);
    put_u32(&body, 999000);
    spt_cast_frame(&msg, SPT_CAST_TIME, 0, 0, buf_str(&body));
    CHECK(read_message(buf_str(&msg), &h, &m, &err));
    CHECK(m.kind == spt_cast_time && m.latency == -1000);

    buf_clear(&body);
    buf_clear(&msg);
    put_u32(&body, 1);
    sized(&body, STR("Unauthorized"));
    sized(&body, STR("bad key"));
    spt_cast_frame(&msg, SPT_CAST_ERROR, 0, 0, buf_str(&body));
    CHECK(read_message(buf_str(&msg), &h, &m, &err));
    CHECK(m.kind == spt_cast_error && str_eq(buf_str(&m.error), STR("Unauthorized: bad key")));

    buf_clear(&msg);
    spt_cast_frame(&msg, 9, 0, 0, STR(""));
    CHECK(read_message(buf_str(&msg), &h, &m, &err));
    CHECK(m.kind == spt_cast_other && m.other == 9);
    spt_cast_message_drop(&m);
    buf_drop(&body);
    buf_drop(&msg);
}

// The JSON a message carries after its header and length.
static str json_of(const struct buf *msg) { return str_slice(buf_str(msg), SPT_CAST_HEADER_SIZE + 4, msg->len); }

static void writes_hello_time_and_client_info(void) {
    struct buf msg;
    buf_init(&msg, heap());
    spt_cast_hello(&msg, STR("den"), STR("den"), STR("0.25.19"), 3000001);
    struct spt_cast_header h;
    spt_cast_header_parse(buf_str(&msg), &h);
    CHECK(h.kind == SPT_CAST_HELLO && h.sent == 3000001 && h.size == msg.len - SPT_CAST_HEADER_SIZE);
#ifdef _WIN32
    CHECK(str_eq(json_of(&msg), STR("{\"Arch\":\"x86_64\",\"ClientName\":\"spotify_player\",\"HostName\":\"den\","
                                    "\"ID\":\"den\",\"Instance\":1,\"MAC\":\"00:00:00:00:00:00\",\"OS\":\"windows\","
                                    "\"SnapStreamProtocolVersion\":2,\"Version\":\"0.25.19\"}")));
#endif
    buf_clear(&msg);
    spt_cast_client_info(&msg, true, 7);
    CHECK(str_eq(json_of(&msg), STR("{\"volume\":100,\"muted\":true}")));
    buf_clear(&msg);
    spt_cast_time_request(&msg, 4, 7);
    spt_cast_header_parse(buf_str(&msg), &h);
    CHECK(h.kind == SPT_CAST_TIME && h.id == 4 && h.size == 8 && msg.len == SPT_CAST_HEADER_SIZE + 8);
    buf_drop(&msg);
}

// --- The clock ------------------------------------------------------------------------------------------

static void recovers_the_offset_from_symmetric_latency(void) {
    struct spt_cast_clock c;
    spt_cast_clock_init(&c);
    CHECK(!spt_cast_clock_is_synced(&c));
    // the server is 5 s ahead and each direction takes 2 ms
    int64_t offset = 5000000;
    spt_cast_clock_add(&c, offset + 2000, -offset + 2000, 0);
    CHECK(spt_cast_clock_is_synced(&c));
    CHECK(llabs(spt_cast_clock_server_now(&c, 100) - 100 - offset) < 1000);
    spt_cast_clock_reset(&c);
    CHECK(!spt_cast_clock_is_synced(&c));
    spt_cast_clock_finish(&c);
}

static void ignores_a_few_delayed_responses(void) {
    struct spt_cast_clock c;
    spt_cast_clock_init(&c);
    int64_t offset = -3000000;
    for (int i = 0; i < 50; i++) {
        // every fifth response sat 40 ms in a queue on the way back
        int64_t back = i % 5 == 0 ? 40000 : 1000;
        spt_cast_clock_add(&c, offset + 1000, -offset + back, i);
    }
    CHECK(llabs(spt_cast_clock_server_now(&c, 0) - offset) < 1000);
    // a minute without samples throws the old ones away
    spt_cast_clock_add(&c, 10000, -10000, 60000050);
    CHECK(spt_cast_clock_server_now(&c, 0) == 10000);
    spt_cast_clock_finish(&c);
}

// --- The resampler --------------------------------------------------------------------------------------

static void sine(struct spt_cast_samples *out, uint32_t rate, float freq, size_t frames, size_t start) {
    for (size_t n = start; n < start + frames; n++) {
        float v = sinf(2.0F * 3.14159265358979F * freq * (float)n / (float)rate);
        float pair[2] = {v, -v};
        spt_cast_samples_put(out, pair, 2);
    }
}

static void same_rate_passes_samples_through(void) {
    struct spt_cast_resampler r;
    spt_cast_resampler_init(&r, 2, 44100, 44100, heap());
    struct spt_cast_samples input, out;
    spt_cast_samples_init(&input, heap());
    spt_cast_samples_init(&out, heap());
    sine(&input, 44100, 440.0F, 1000, 0);
    spt_cast_resampler_process(&r, input.items, input.len, &out);
    // two frames of lookahead stay behind
    CHECK(out.len == input.len - (size_t)4);
    CHECK(memcmp(out.items, input.items, out.len * sizeof(float)) == 0);
    spt_cast_samples_drop(&input);
    spt_cast_samples_drop(&out);
    spt_cast_resampler_drop(&r);
}

static void upsamples_a_tone_in_pieces_without_error_or_drift(void) {
    struct spt_cast_resampler r;
    spt_cast_resampler_init(&r, 2, 44100, 48000, heap());
    struct spt_cast_samples piece, out, expected;
    spt_cast_samples_init(&piece, heap());
    spt_cast_samples_init(&out, heap());
    spt_cast_samples_init(&expected, heap());
    // uneven pieces, as chunks arrive from the network
    static const size_t lens[] = {100, 882, 1, 3, 2000, 441, 5000};
    size_t start = 0;
    for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
        piece.len = 0;
        sine(&piece, 44100, 1000.0F, lens[i], start);
        spt_cast_resampler_process(&r, piece.items, piece.len, &out);
        start += lens[i];
    }
    size_t frames = out.len / 2;
    size_t expected_frames = (size_t)((double)start * 48000.0 / 44100.0);
    size_t diff = frames > expected_frames ? frames - expected_frames : expected_frames - frames;
    CHECK(diff <= 3);
    // output frame k is the input at k / 48000 s, both channels
    sine(&expected, 48000, 1000.0F, frames, 0);
    float worst = 0.0F;
    for (size_t i = 4; i < out.len; i++) {
        float e = fabsf(out.items[i] - expected.items[i]);
        if (e > worst) worst = e;
    }
    CHECK(worst < 2e-3F);
    spt_cast_samples_drop(&piece);
    spt_cast_samples_drop(&out);
    spt_cast_samples_drop(&expected);
    spt_cast_resampler_drop(&r);
}

// --- The stream -----------------------------------------------------------------------------------------

#define RATE ((uint32_t)48000)
#define CHUNK_MS ((int64_t)20)
#define PERIOD ((size_t)480)

// A sample's value encodes the server time it was recorded at, in microseconds.
static void chunk(struct spt_cast_samples *out, int64_t start) {
    size_t frames = (size_t)((int64_t)RATE * CHUNK_MS / 1000);
    for (size_t n = 0; n < frames; n++) {
        int64_t at = start + ((int64_t)n * 1000000 / (int64_t)RATE);
        float t = (float)at;
        float pair[2] = {t, t};
        spt_cast_samples_put(out, pair, 2);
    }
}

static void push_chunk(struct spt_cast_stream *s, int64_t start, int64_t server_now) {
    struct spt_cast_samples c;
    spt_cast_samples_init(&c, heap());
    chunk(&c, start);
    spt_cast_stream_push(s, start, &c, server_now);
    spt_cast_samples_drop(&c);
}

struct simulated {
    int64_t *errors;
    size_t len;
    uint32_t syncs;
};

// Plays secs of audio through a sound card whose clock runs drift_ppm off the server's, with
// callbacks that wake up to jitter early. Per callback after the first settle seconds, how late
// its first frame reaches the speaker, and the hard syncs then.
static struct simulated simulate(double drift_ppm, int64_t jitter, int64_t secs, int64_t settle) {
    int64_t buffer = 400000;
    int64_t base_dac = 15000;
    struct spt_cast_stream stream;
    spt_cast_stream_init(&stream, RATE, 2, heap());
    spt_cast_stream_set_buffer(&stream, buffer);
    int64_t next_chunk = 0;
    size_t periods = (size_t)secs * RATE / PERIOD;
    struct simulated result = {
        .errors = (int64_t *)alloc_c_malloc(heap(), periods * sizeof(int64_t), ALLOC_SITE),
    };
    bool settled = false;
    uint32_t syncs_at_settle = 0;
    float out[PERIOD * 2];
    uint64_t seed = 7;
    for (size_t n = 0; n < periods; n++) {
        // the device's playback instants are regular on its own clock
        double device_time = (double)(n * PERIOD) / (double)RATE * 1e6;
        int64_t playback = (int64_t)(device_time * (1.0 + (drift_ppm * 1e-6))) + 1000000;
        seed = (seed * 6364136223846793005ULL) + 1;
        int64_t wake_early = (int64_t)(seed >> 33U) % (jitter + 1);
        int64_t callback = playback - base_dac - wake_early;
        // the server sends what it records right away
        while (next_chunk <= callback) {
            push_chunk(&stream, next_chunk, callback);
            next_chunk += CHUNK_MS * 1000;
        }
        bool played = spt_cast_stream_fill(&stream, out, PERIOD * 2, callback, playback - callback);
        if (playback >= (settle * 1000000) + 1000000) {
            if (!settled) {
                settled = true;
                syncs_at_settle = stream.hard_syncs;
            }
            if (played && out[0] != 0.0F) {
                // the first frame was recorded at out[0] and plays at playback
                result.errors[result.len++] = playback - ((int64_t)out[0] + buffer);
            }
        }
    }
    result.syncs = stream.hard_syncs - syncs_at_settle;
    spt_cast_stream_drop(&stream);
    return result;
}

static int64_t worst_median(const struct simulated *r) {
    int64_t worst = 0;
    int64_t window[100];
    for (size_t at = 0; at < r->len; at += 100) {
        size_t n = r->len - at < 100 ? r->len - at : 100;
        memcpy(window, &r->errors[at], n * sizeof(int64_t));
        for (size_t i = 1; i < n; i++) {
            for (size_t j = i; j > 0 && window[j - 1] > window[j]; j--) {
                int64_t t = window[j];
                window[j] = window[j - 1];
                window[j - 1] = t;
            }
        }
        int64_t m = llabs(window[n / 2]);
        if (m > worst) worst = m;
    }
    return worst;
}

static void plays_in_time_on_a_perfect_clock(void) {
    struct simulated r = simulate(0.0, 0, 20, 2);
    CHECK(r.syncs == 0);
    CHECK(r.len > 0 && worst_median(&r) < 200);
    alloc_c_free(heap(), r.errors, ALLOC_SITE);
}

static void follows_a_drifting_jittery_sound_card(void) {
    static const double drifts[] = {-120.0, 80.0};
    for (size_t i = 0; i < 2; i++) {
        struct simulated r = simulate(drifts[i], 3000, 120, 20);
        CHECK(r.syncs == 0);
        // the frame stamps are exact to the microsecond, so this is the real lateness
        int64_t worst = worst_median(&r);
        if (worst >= 1000) (void)fprintf(stderr, "drift %.0f: worst median %lld us\n", drifts[i], (long long)worst);
        CHECK(r.len > 0 && worst < 1000);
        alloc_c_free(heap(), r.errors, ALLOC_SITE);
    }
}

static void lines_up_again_after_a_gap(void) {
    struct spt_cast_stream s;
    spt_cast_stream_init(&s, RATE, 2, heap());
    spt_cast_stream_set_buffer(&s, 400000);
    float out[PERIOD * 2];
    push_chunk(&s, 0, 0);
    CHECK(!spt_cast_stream_fill(&s, out, PERIOD * 2, 0, 10000)); // too early to play
    CHECK(spt_cast_stream_fill(&s, out, PERIOD * 2, 400000 - 10000, 10000));
    // the queue runs dry, then a chunk arrives from much later
    while (spt_cast_stream_fill(&s, out, PERIOD * 2, 400000, 10000)) {
    }
    push_chunk(&s, 5000000, 5000000);
    CHECK(!spt_cast_stream_fill(&s, out, PERIOD * 2, 5000000, 10000));
    CHECK(spt_cast_stream_fill(&s, out, PERIOD * 2, 5390000, 10000));
    CHECK((int64_t)out[0] == 5000000);
    spt_cast_stream_drop(&s);
}

int main(void) {
    header_round_trips_negative_and_large_times();
    reads_a_pcm_codec_header();
    refuses_a_codec_other_than_pcm();
    reads_a_wire_chunk();
    reads_server_settings_time_and_errors();
    writes_hello_time_and_client_info();
    recovers_the_offset_from_symmetric_latency();
    ignores_a_few_delayed_responses();
    same_rate_passes_samples_through();
    upsamples_a_tone_in_pieces_without_error_or_drift();
    plays_in_time_on_a_perfect_clock();
    follows_a_drifting_jittery_sound_card();
    lines_up_again_after_a_gap();
    return check_end("cast_sync_test");
}

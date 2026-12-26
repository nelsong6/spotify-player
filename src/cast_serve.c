// The home cast's server on the session's PC (SES-1020's P13): snapserver's pipe stream, its stream server and its
// tcp-control's client list, as spt-session's image ran them (snapserver.conf: pcm 44.1 kHz/16/2, buffer 600 ms,
// send_to_muted), done over the PCs' link. See cast_serve.h.
#include "cast_serve.h"

#include "cast_os.h"
#include "cast_output.h"
#include "cast_wire.h"
#include "platform/core.h"
#include "platform/thread.h"
#include "utils.h"

#include <math.h>
#include <retry.h>
#include <string.h>

// A PC's name, as the link proves it, at most this long.
#define SERVE_PC_MAX ((size_t)64)
// How long a PC's stream waits for the next chunk before it looks whether the PC is still there.
#define SERVE_LOOK_MS ((uint64_t)1000)
// How long a PC that dropped off while it played aloud (its ix restarted, a crash, the network) still counts as
// listening, so the music goes on meanwhile. One whose window is quit mutes itself first (cast.c's spt_cast_leave).
#define SERVE_GONE_MS ((uint64_t)30000)

// How far ahead of what is heard the sound is cut off at a press: this long the word to the PCs may take, and what they
// have given to their speakers already. A chunk stamped longer ago than SERVE_LATE_US may be too late to be heard.
#define SERVE_CUT_MS ((int64_t)100)
#define SERVE_LATE_US ((SPT_CAST_BUFFER_MS - SERVE_CUT_MS) * 1000)
// How long the session's stop waits for what is sent ahead, and how little of it isn't worth going on from.
#define SERVE_AHEAD_WAIT_MS ((uint64_t)150)
#define SERVE_AHEAD_LEAST_MS ((int64_t)2000)
// From how far back the song goes on at most: all that was sent ahead, and what a seek leads further back than asked.
#define SERVE_BACK_FRAMES ((uint64_t)((SPT_CAST_AHEAD_MS + 1000) * LIBRESPOT_SAMPLE_RATE / 1000))
// How long one write waits at most: a press waits for it. Only what follows on what was sent ahead is so early.
#define SERVE_WRITE_WAIT_MS ((int64_t)100)

struct serve_chunk {
    int64_t timestamp;
    size_t samples; // 0: nothing sent before is to be heard from there on
    int16_t pcm[SPT_CAST_CHUNK_FRAMES * LIBRESPOT_NUM_CHANNELS];
};

struct serve_pc {
    bool used;
    char name[SERVE_PC_MAX];
    size_t len;
    bool muted;
    uint64_t call;       // which of its calls is the one served now: an older one ends
    uint64_t sent;       // the chunks that one has sent, all before this
    bool settings_due;   // another PC muted or unmuted it: its stream says so
    uint64_t gone_ms;    // when it dropped off, while it still counts as listening; 0: it is here
};

struct spt_cast_server {
    struct spt_cast_server_config config;
    struct platform_mutex lock;
    struct retry_ready *ready; // told at each chunk, each change of a PC's, and live and ending
    struct retry_stop *stop;   // the pacing's pause, ended as the server ends
    bool live;
    bool ending;
    uint16_t volume; // the session's
    uint64_t calls; // the calls taken so far, numbering them
    uint64_t alone_ms; // since when the session runs here with no PC having called yet; 0: one has

    // The chunks, the next to be stamped at published % SPT_CAST_RING.
    struct serve_chunk ring[SPT_CAST_RING];
    uint64_t published;
    // The chunk being filled from the players' writes, and the server time its first frame is stamped with.
    int16_t filling[SPT_CAST_CHUNK_FRAMES * LIBRESPOT_NUM_CHANNELS];
    size_t filled; // samples
    int64_t stream_us;
    int64_t began_us; // the stamp from which the chunks follow each other without a hole
    int64_t sent_us;  // when the last chunk was stamped
    int64_t opens_us; // when the PCs began to open their speakers for the chunks

    // What the PCs are sent, by its number (spt_cast_rest), and the first of its chunks.
    int64_t stream;
    uint64_t first;
    // The song a player writes, and which of its frames comes next.
    struct librespot_spotify_uri song;
    uint64_t frame;
    int64_t ends_us; // the session stops: nothing is paced up to this stamp, nor taken after it; 0: it goes on
    // Of the session before: where it left the PCs, until a player writes here; up to which stamp they have had the
    // song from it (0: nothing they still play); and how many frames the player writes before the first chunk begins.
    struct spt_cast_rest rest;
    bool rests;
    bool ended; // that song had played out: the word for the next one, which the session gives itself, cuts nothing off
    int64_t joins_us;
    size_t over;

    struct serve_pc pcs[SPT_CAST_PCS_MAX];
};

static int64_t serve_now(void) { return spt_cast_now_us(); }

// --- The PCs playing it, told

struct serve_heard {
    char names[SPT_CAST_PCS_MAX][SERVE_PC_MAX];
    struct spt_cast_pc pcs[SPT_CAST_PCS_MAX]; // those here first, count of them; then those that dropped off, gone
    size_t count;
    size_t gone;
};

// With the lock held: who plays it now, copied so it is told once the lock is let go.
static void serve_heard_copy(struct spt_cast_server *s, struct serve_heard *h) {
    size_t n = 0;
    for (int gone = 0; gone < 2; gone++) {
        for (size_t i = 0; i < SPT_CAST_PCS_MAX; i++) {
            const struct serve_pc *p = &s->pcs[i];
            if (!p->used || (p->gone_ms != 0) != (gone == 1)) continue;
            memcpy(h->names[n], p->name, p->len);
            h->pcs[n] = (struct spt_cast_pc){.name = {h->names[n], p->len}, .muted = p->muted};
            n++;
        }
        if (gone == 0) h->count = n;
    }
    h->gone = n - h->count;
}

static void serve_heard_tell(struct spt_cast_server *s, const struct serve_heard *h) {
    str aloud[SPT_CAST_PCS_MAX];
    size_t count = 0;
    for (size_t i = 0; i < h->count + h->gone; i++) {
        if (!h->pcs[i].muted) aloud[count++] = h->pcs[i].name;
    }
    if (s->config.pcs != nullptr) s->config.pcs(s->config.ctx, h->pcs, h->count);
    if (s->config.heard != nullptr) s->config.heard(s->config.ctx, aloud, count);
}

// With the lock held: the PCs that dropped off and didn't come back in time are forgotten. Whether there was one, or
// none came at all to a session that moved here: the one that listened went off with the PC that had it.
static bool serve_gone_over(struct spt_cast_server *s) {
    const uint64_t now = platform_timer_ms();
    bool over = s->alone_ms != 0 && now - s->alone_ms >= SERVE_GONE_MS;
    if (over) s->alone_ms = 0;
    for (size_t i = 0; i < SPT_CAST_PCS_MAX; i++) {
        struct serve_pc *p = &s->pcs[i];
        if (p->gone_ms == 0 || now - p->gone_ms < SERVE_GONE_MS) continue;
        *p = (struct serve_pc){0};
        over = true;
    }
    return over;
}

void spt_cast_server_look(struct spt_cast_server *s) {
    struct serve_heard heard;
    platform_mutex_lock(&s->lock);
    const bool over = serve_gone_over(s);
    if (over) serve_heard_copy(s, &heard);
    platform_mutex_unlock(&s->lock);
    if (over) {
        spt_log(spt_log_info, "A PC that listened didn't come back: it no longer counts");
        serve_heard_tell(s, &heard);
    }
}

static struct serve_pc *serve_pc_find(struct spt_cast_server *s, str name) {
    for (size_t i = 0; i < SPT_CAST_PCS_MAX; i++) {
        struct serve_pc *p = &s->pcs[i];
        if (p->used && str_eq((str){p->name, p->len}, name)) return p;
    }
    return nullptr;
}

// --- The sink: the players' PCM, chunked, stamped and paced

static void serve_sink_start(void *ctx) { (void)ctx; }

// A player paused or stopped: what is half a chunk, 20 ms at most, is dropped.
static void serve_sink_stop(void *ctx) {
    struct spt_cast_server *s = ctx;
    platform_mutex_lock(&s->lock);
    s->filled = 0;
    platform_mutex_unlock(&s->lock);
}

// With the lock held: whether the PCs have closed their speakers since the last chunk, or are about to.
static bool serve_closed(const struct spt_cast_server *s, int64_t now) {
    return s->sent_us == 0 || now - s->sent_us > ((int64_t)SPT_CAST_IDLE_MS - 1000) * 1000;
}

// With the lock held: the stream carries on where it was while that isn't too late to be heard, so a load, a seek or a
// pause that takes a moment leaves no hole. Else it starts anew, heard SPT_CAST_SOON_MS from now, or once the PCs have
// had their buffer's time to open their speakers. What a player writes then is sent faster than it plays, until the
// PCs have as much of it as ever. What they have had from the session before keeps its time.
static void serve_carry_on(struct spt_cast_server *s, int64_t now) {
    if (s->stream_us < s->joins_us) return;
    if (serve_closed(s, now)) s->opens_us = now;
    if (s->stream_us >= now - SERVE_LATE_US && s->stream_us >= s->opens_us) return;
    int64_t first = now - (SPT_CAST_BUFFER_MS - SPT_CAST_SOON_MS) * 1000;
    if (first < s->opens_us) first = s->opens_us;
    s->stream_us = s->began_us = first;
}

// With the lock held: the chunk filled is stamped and kept for the PCs; or, with nothing in it, a cut.
static void serve_publish(struct spt_cast_server *s, size_t samples) {
    struct serve_chunk *c = &s->ring[s->published % SPT_CAST_RING];
    c->timestamp = s->stream_us;
    c->samples = samples;
    memcpy(c->pcm, s->filling, samples * sizeof(int16_t));
    s->published++;
    s->sent_us = serve_now();
    if (samples > 0) s->stream_us += SPT_CAST_CHUNK_MS * 1000;
    else s->stream++;
    s->filled = 0;
    retry_ready_tell(s->ready);
}

// With the lock held: a whole chunk goes out. Also one that the PCs have had from the session before, for a PC that
// comes only now; but not once it is too late for that one too.
static void serve_whole(struct spt_cast_server *s, int64_t now) {
    if (s->stream_us < s->joins_us && s->stream_us < now - SERVE_LATE_US) {
        s->stream_us += SPT_CAST_CHUNK_MS * 1000;
        s->filled = 0;
        return;
    }
    serve_publish(s, sizeof s->filling / sizeof s->filling[0]);
}

// With the lock held: whether the session stops and has sent all that it sends ahead.
static bool serve_full(const struct spt_cast_server *s) { return s->ends_us != 0 && s->stream_us >= s->ends_us; }

// With the lock held: the song the session before played goes on here, its chunks where that one's lay: what the PCs
// have of them they pass over. Another song follows it, and so does the same one played anew.
static void serve_joins(struct spt_cast_server *s) {
    const struct spt_cast_rest *rest = &s->rest;
    const bool same = s->song.kind == rest->song.kind && memcmp(s->song.id, rest->song.id, sizeof s->song.id) == 0;
    const bool on = same && s->frame < rest->frame && rest->frame - s->frame <= SERVE_BACK_FRAMES;
    const uint64_t had = on ? rest->frame - s->frame : 0;
    s->over = (size_t)(had % SPT_CAST_CHUNK_FRAMES);
    s->stream_us = rest->until_us - (int64_t)(had / SPT_CAST_CHUNK_FRAMES) * SPT_CAST_CHUNK_MS * 1000;
    s->rests = false;
}

static void serve_sink_at(void *ctx, const struct librespot_spotify_uri *song, uint64_t frame) {
    struct spt_cast_server *s = ctx;
    platform_mutex_lock(&s->lock);
    if (!serve_full(s)) {
        s->song = (struct librespot_spotify_uri){.kind = song->kind}; // its texts are the player's
        memcpy(s->song.id, song->id, sizeof s->song.id);
        s->frame = frame;
        if (s->rests) serve_joins(s);
        s->ended = false;
    }
    platform_mutex_unlock(&s->lock);
}

// A press paused the song, or something else comes: what the PCs have of it still is cut off, what the session before
// sent them of it too, and what is half a chunk never goes out. How many frames that is of what a player wrote here.
// Where the session has left this PC they play it to its end: no word reaches them any more.
static uint32_t serve_sink_drop(void *ctx) {
    struct spt_cast_server *s = ctx;
    uint32_t unheard = 0;
    platform_mutex_lock(&s->lock);
    if (s->ended) {
        s->ended = false;
    } else if ((s->live || s->joins_us != 0) && !s->ending) {
        int64_t cut = serve_now() - SERVE_LATE_US;
        if (cut < s->began_us) cut = s->began_us;
        unheard = (uint32_t)(s->filled / LIBRESPOT_NUM_CHANNELS);
        if (s->stream_us > cut) {
            unheard += (uint32_t)((s->stream_us - cut) * (int64_t)LIBRESPOT_SAMPLE_RATE / 1000000);
        }
        if (s->stream_us > cut || s->joins_us > cut) {
            s->stream_us = cut;
            serve_publish(s, 0);
        }
        s->joins_us = 0;
        s->rests = false;
        s->filled = s->over = 0;
    }
    platform_mutex_unlock(&s->lock);
    return unheard;
}

// Takes the samples into chunks, and returns once what it was given is due to play: snapserver read its pipe at
// the stream's pace, so the player's writes wait here as they waited on the pipe. As the session stops they don't,
// until all is sent that is sent ahead; what comes after that isn't taken. Nothing is allocated.
STATUS static enum status serve_sink_write(void *ctx, const int16_t *samples, size_t count, struct error *err) {
    struct spt_cast_server *s = ctx;
    const size_t chunk = SPT_CAST_CHUNK_FRAMES * LIBRESPOT_NUM_CHANNELS;
    platform_mutex_lock(&s->lock);
    if (s->ending) {
        platform_mutex_unlock(&s->lock);
        error_set(err, "the cast has ended");
        return status_failed;
    }
    const int64_t now = serve_now();
    size_t i = 0;
    while (i < count && !serve_full(s)) {
        if (s->over > 0) {
            s->over--;
            s->frame++;
            i += LIBRESPOT_NUM_CHANNELS;
            continue;
        }
        serve_carry_on(s, now);
        size_t take = chunk - s->filled;
        if (take > count - i) take = count - i;
        memcpy(&s->filling[s->filled], &samples[i], take * sizeof(int16_t));
        s->filled += take;
        s->frame += take / LIBRESPOT_NUM_CHANNELS;
        i += take;
        if (s->filled == chunk) serve_whole(s, now);
    }
    // ahead of the clock by more than a chunk: wait until it isn't
    int64_t wait_ms = (s->stream_us - serve_now()) / 1000 - SPT_CAST_CHUNK_MS;
    if (wait_ms > SERVE_WRITE_WAIT_MS) wait_ms = SERVE_WRITE_WAIT_MS;
    if (s->ends_us != 0) wait_ms = serve_full(s) ? SPT_CAST_CHUNK_MS : 0;
    platform_mutex_unlock(&s->lock);
    spt_cast_server_look(s); // here, as it matters only while something plays
    if (wait_ms > 0 && !retry_pause(s->stop, (uint64_t)wait_ms)) {
        error_set(err, "the cast has ended");
        return status_failed;
    }
    return status_ok;
}

void spt_cast_server_soon(struct spt_cast_server *s) {
    platform_mutex_lock(&s->lock);
    const int64_t now = serve_now();
    if (serve_closed(s, now)) {
        serve_carry_on(s, now);
        memset(s->filling, 0, sizeof s->filling);
        serve_publish(s, sizeof s->filling / sizeof s->filling[0]);
    }
    platform_mutex_unlock(&s->lock);
}

void spt_cast_server_volume(struct spt_cast_server *s, uint16_t volume) {
    platform_mutex_lock(&s->lock);
    s->volume = volume;
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready);
}

struct librespot_sink spt_cast_server_sink(struct spt_cast_server *s) {
    return (struct librespot_sink){.ctx = s,
                                   .start = serve_sink_start,
                                   .stop = serve_sink_stop,
                                   .write = serve_sink_write,
                                   .drop = serve_sink_drop,
                                   .at = serve_sink_at};
}

// --- One session after another

// Whether all that is sent ahead is sent, to every PC that is here.
static bool serve_ahead_sent(void *ctx) {
    struct spt_cast_server *s = ctx;
    platform_mutex_lock(&s->lock);
    bool sent = serve_full(s);
    for (size_t i = 0; i < SPT_CAST_PCS_MAX && sent; i++) {
        const struct serve_pc *p = &s->pcs[i];
        sent = !p->used || p->gone_ms != 0 || p->sent >= s->published;
    }
    platform_mutex_unlock(&s->lock);
    return sent;
}

bool spt_cast_server_ahead(struct spt_cast_server *s, struct spt_cast_rest *rest) {
    platform_mutex_lock(&s->lock);
    const int64_t now = serve_now();
    const bool rests = s->rests; // the song still loads here
    if (rests) *rest = s->rest;
    const bool plays = !rests && s->live && s->stream_us > now - SERVE_LATE_US;
    if (plays) s->ends_us = now + SPT_CAST_AHEAD_MS * 1000;
    platform_mutex_unlock(&s->lock);
    if (!plays) return rests;
    struct error late; // then it is as much as there is
    (void)retry_ready_wait(s->ready, STR("the music sent ahead"), SERVE_AHEAD_WAIT_MS, nullptr, serve_ahead_sent, s,
                           &late);
    platform_mutex_lock(&s->lock);
    s->ends_us = s->stream_us;
    *rest = (struct spt_cast_rest){.song = s->song,
                                   .frame = s->frame - s->filled / LIBRESPOT_NUM_CHANNELS,
                                   .until_us = s->stream_us,
                                   .stream = s->stream};
    const bool enough = s->stream_us >= now + SERVE_AHEAD_LEAST_MS * 1000;
    platform_mutex_unlock(&s->lock);
    return enough;
}

void spt_cast_server_begins(struct spt_cast_server *s, const struct spt_cast_rest *rest, bool ended) {
    platform_mutex_lock(&s->lock);
    s->first = s->published;
    s->filled = s->over = 0;
    s->stream_us = s->began_us = s->ends_us = s->joins_us = 0;
    s->stream = platform_unix_ms();
    s->rests = rest != nullptr;
    s->ended = rest != nullptr && ended;
    if (rest != nullptr) {
        s->rest = *rest;
        s->stream = rest->stream;
        s->joins_us = rest->until_us;
        s->sent_us = rest->until_us - SPT_CAST_AHEAD_MS * 1000; // their speakers are open since
    }
    platform_mutex_unlock(&s->lock);
}

// --- The calls

// What a PC's stream waits for.
struct serve_wait {
    struct spt_cast_server *s;
    const struct authclient_link_asked *q;
    struct serve_pc *pc;
    uint64_t call;
    uint64_t next;   // the next chunk it sends
    bool turns_down; // the PC applies the volume itself
    bool told;       // the volume, once
    uint16_t volume; // as told last
};

static bool serve_volume_due(const struct serve_wait *w) {
    return w->turns_down && (!w->told || w->volume != w->s->volume);
}

// With the lock held: whether the stream has something to do.
static bool serve_due_locked(const struct serve_wait *w) {
    const struct spt_cast_server *s = w->s;
    return s->ending || !s->live || w->pc->call != w->call || w->pc->settings_due || serve_volume_due(w) ||
           w->next < s->published;
}

static bool serve_due(void *ctx) {
    struct serve_wait *w = ctx;
    platform_mutex_lock(&w->s->lock);
    const bool due = serve_due_locked(w);
    platform_mutex_unlock(&w->s->lock);
    return due || authclient_link_gone(w->q);
}

static void serve_settings(struct buf *out, bool muted, int64_t stream) {
    const struct spt_cast_settings settings = {
        .buffer_ms = SPT_CAST_BUFFER_MS, .latency = 0, .muted = muted, .volume = 100, .stream = stream};
    spt_cast_say_settings(out, &settings, serve_now());
}

// A chunk's sound for a PC that leaves the volume to the session: its ix is an older one.
static str serve_turned_down(const struct serve_chunk *c, uint16_t volume, int16_t *out) {
    const double factor = librespot_volume_to_mapped(volume);
    for (size_t i = 0; i < c->samples; i++) out[i] = (int16_t)lrint((double)c->pcm[i] * factor);
    return (str){(const char *)out, c->samples * sizeof out[0]};
}

// What the call has sent, for the session's stop, which waits for the last of it.
static void serve_sent(const struct serve_wait *w) {
    struct spt_cast_server *s = w->s;
    platform_mutex_lock(&s->lock);
    if (w->pc->call == w->call) w->pc->sent = w->next;
    const bool last = serve_full(s) && w->next >= s->published;
    platform_mutex_unlock(&s->lock);
    if (last) retry_ready_tell(s->ready);
}

// A PC's stream: its hello and client info read, the settings, the codec header and the volume sent, then each chunk as
// it is stamped, until the PC goes, calls again, or the session stops running here.
STATUS static enum status serve_cast(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    struct spt_cast_server *s = ctx;
    if (q->from.len == 0 || q->from.len > SERVE_PC_MAX) {
        error_set(err, "the cast takes a PC by its name");
        return status_failed;
    }
    // the hello, then the client info with this PC's own muting (cast.c's hello)
    bool muted = false;
    struct spt_cast_said said;
    buf_init(&said.id, s->config.a);
    str body = q->body;
    bool hello = false, turns_down = false;
    enum status read = status_ok;
    while (read == status_ok && body.len > 0) {
        struct spt_cast_header h;
        str message_body;
        size_t used = 0;
        if (!spt_cast_split(body, &h, &message_body, &used)) {
            error_set(err, "the cast's hello is cut short");
            read = status_failed;
            break;
        }
        read = spt_cast_client_said(str_slice(body, 0, used), &said, err);
        if (read == status_ok && h.kind == SPT_CAST_HELLO) {
            hello = true;
            turns_down = said.volume;
        }
        if (read == status_ok && h.kind == SPT_CAST_CLIENT_INFO) muted = said.muted;
        body = str_slice(body, used, body.len - used);
    }
    buf_drop(&said.id);
    if (read != status_ok) return status_failed;
    if (!hello) {
        error_set(err, "the cast takes a hello first");
        return status_failed;
    }

    struct serve_heard heard;
    platform_mutex_lock(&s->lock);
    if (!s->live || s->ending) {
        platform_mutex_unlock(&s->lock);
        error_set(err, SPT_CAST_NOT_HERE);
        return status_failed;
    }
    struct serve_pc *pc = serve_pc_find(s, q->from);
    for (size_t i = 0; pc == nullptr && i < SPT_CAST_PCS_MAX; i++) {
        if (!s->pcs[i].used) pc = &s->pcs[i];
    }
    if (pc == nullptr) {
        platform_mutex_unlock(&s->lock);
        error_set(err, "the cast serves %zu PCs at most", SPT_CAST_PCS_MAX);
        return status_failed;
    }
    pc->used = true;
    memcpy(pc->name, q->from.ptr, q->from.len);
    pc->len = q->from.len;
    pc->muted = muted;
    pc->settings_due = false;
    pc->gone_ms = 0;
    pc->call = ++s->calls;
    s->alone_ms = 0;
    // from the oldest chunk it can still play; the cuts among them it counts itself
    const int64_t played = serve_now() - SPT_CAST_BUFFER_MS * 1000;
    uint64_t next = s->published;
    int64_t stream = s->stream;
    while (next > s->first && s->published - next < SPT_CAST_RING &&
           s->ring[(next - 1) % SPT_CAST_RING].timestamp > played) {
        next--;
        if (s->ring[next % SPT_CAST_RING].samples == 0) stream--;
    }
    pc->sent = next;
    struct serve_wait w = {.s = s, .q = q, .pc = pc, .call = pc->call, .next = next, .turns_down = turns_down};
    serve_heard_copy(s, &heard);
    platform_mutex_unlock(&s->lock);
    serve_heard_tell(s, &heard);
    spt_log(spt_log_info, "The cast plays on %.*s%s", (int)q->from.len, q->from.ptr, muted ? " (muted)" : "");

    // A frame's room, made once: a chunk's message is never longer.
    struct buf frame;
    buf_init(&frame, s->config.a);
    buf_reserve(&frame, SPT_CAST_HEADER_SIZE + 12U + sizeof(s->filling));
    serve_settings(&frame, muted, stream);
    bool going = authclient_link_part(q, buf_str(&frame));
    buf_clear(&frame);
    spt_cast_say_codec_header(&frame, (struct spt_cast_format){.rate = LIBRESPOT_SAMPLE_RATE,
                                                           .channels = LIBRESPOT_NUM_CHANNELS, .bits = 16},
                          serve_now());
    going = going && authclient_link_part(q, buf_str(&frame));
    while (going) {
        struct error waited = {0};
        (void)retry_ready_wait(s->ready, STR("the cast's next chunk"), SERVE_LOOK_MS, nullptr, serve_due, &w, &waited);
        buf_clear(&frame);
        platform_mutex_lock(&s->lock);
        if (s->ending || !s->live || pc->call != w.call) {
            platform_mutex_unlock(&s->lock);
            break;
        }
        if (pc->settings_due) {
            pc->settings_due = false;
            serve_settings(&frame, pc->muted, s->stream);
        } else if (serve_volume_due(&w)) {
            w.told = true;
            w.volume = s->volume;
            spt_cast_say_volume(&frame, w.volume, serve_now());
        } else if (w.next < s->published) {
            if (s->published - w.next > SPT_CAST_RING) w.next = s->published - SPT_CAST_RING;
            const struct serve_chunk *c = &s->ring[w.next % SPT_CAST_RING];
            int16_t down[SPT_CAST_CHUNK_FRAMES * LIBRESPOT_NUM_CHANNELS];
            const str pcm = w.turns_down ? (str){(const char *)c->pcm, c->samples * sizeof c->pcm[0]}
                                         : serve_turned_down(c, s->volume, down);
            spt_cast_say_chunk(&frame, c->timestamp, pcm, serve_now());
            w.next++;
        }
        platform_mutex_unlock(&s->lock);
        if (frame.len > 0) going = authclient_link_part(q, buf_str(&frame));
        serve_sent(&w);
        going = going && !authclient_link_gone(q);
    }
    buf_drop(&frame);

    platform_mutex_lock(&s->lock);
    bool changed = false, dropped = false;
    if (pc->call == w.call) {
        // still this PC's call: it plays it no more
        dropped = s->live && !s->ending && !pc->muted;
        if (dropped) {
            pc->gone_ms = platform_timer_ms();
        } else {
            *pc = (struct serve_pc){0};
        }
        changed = true;
    }
    serve_heard_copy(s, &heard);
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready);
    if (changed) {
        serve_heard_tell(s, &heard);
        spt_log(spt_log_info, "The cast no longer plays on %.*s%s", (int)q->from.len, q->from.ptr,
                dropped ? ": it dropped off, and counts as listening for 30 s more" : "");
    }
    return status_ok;
}

// One time request, answered as snapserver does: when it came, and this PC's clock as it answers.
STATUS static enum status serve_time(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    struct spt_cast_server *s = ctx;
    const int64_t received = serve_now();
    struct spt_cast_said said;
    buf_init(&said.id, s->config.a);
    enum status read = spt_cast_client_said(q->body, &said, err);
    buf_drop(&said.id);
    if (read != status_ok) return status_failed;
    if (said.header.kind != SPT_CAST_TIME) {
        error_set(err, "the cast's time takes a time request");
        return status_failed;
    }
    struct buf out;
    buf_init(&out, s->config.a);
    spt_cast_time_answer(&out, &said.header, received, serve_now());
    (void)authclient_link_part(q, buf_str(&out));
    buf_drop(&out);
    return status_ok;
}

// A PC's muting, as it chose it.
STATUS static enum status serve_info(void *ctx, const struct authclient_link_asked *q, struct error *err) {
    struct spt_cast_server *s = ctx;
    struct spt_cast_said said;
    buf_init(&said.id, s->config.a);
    enum status read = spt_cast_client_said(q->body, &said, err);
    buf_drop(&said.id);
    if (read != status_ok) return status_failed;
    if (said.header.kind != SPT_CAST_CLIENT_INFO) {
        error_set(err, "the cast's client info takes a client info");
        return status_failed;
    }
    struct serve_heard heard;
    platform_mutex_lock(&s->lock);
    struct serve_pc *pc = serve_pc_find(s, q->from);
    const bool changed = pc != nullptr && pc->muted != said.muted;
    if (changed) pc->muted = said.muted;
    serve_heard_copy(s, &heard);
    platform_mutex_unlock(&s->lock);
    if (pc == nullptr) {
        error_set(err, "%.*s isn't playing the session", (int)q->from.len, q->from.ptr);
        return status_failed;
    }
    if (changed) serve_heard_tell(s, &heard);
    return status_ok;
}

bool spt_cast_server_mute(struct spt_cast_server *s, str pc, bool muted) {
    struct serve_heard heard;
    platform_mutex_lock(&s->lock);
    struct serve_pc *p = serve_pc_find(s, pc);
    bool changed = false;
    if (p != nullptr) {
        changed = p->muted != muted;
        p->muted = muted;
        p->settings_due = true;
    }
    serve_heard_copy(s, &heard);
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready);
    if (changed) serve_heard_tell(s, &heard);
    return p != nullptr;
}

// --- Its life

STATUS enum status spt_cast_server_start(const struct spt_cast_server_config *config, struct spt_cast_server **out,
                                         struct error *err) {
    if (config->link == nullptr) {
        error_set(err, "the cast is served over the PCs' link, and there is none");
        return status_failed;
    }
    struct spt_cast_server *s = alloc_c_malloc(config->a, sizeof *s, ALLOC_SITE);
    memset(s, 0, sizeof *s);
    s->config = *config;
    platform_mutex_init(&s->lock);
    s->ready = retry_ready_new_on(config->a);
    s->stop = retry_stop_new();
    authclient_link_answer(config->link, STR(SPT_CAST_KIND), serve_cast, s);
    authclient_link_answer(config->link, STR(SPT_CAST_TIME_KIND), serve_time, s);
    authclient_link_answer(config->link, STR(SPT_CAST_INFO_KIND), serve_info, s);
    *out = s;
    return status_ok;
}

void spt_cast_server_live(struct spt_cast_server *s, bool live) {
    platform_mutex_lock(&s->lock);
    s->live = live;
    s->alone_ms = live ? platform_timer_ms() : 0;
    if (!live) {
        s->filled = 0;
        s->joins_us = 0;
        for (size_t i = 0; i < SPT_CAST_PCS_MAX; i++) {
            if (s->pcs[i].gone_ms != 0) s->pcs[i] = (struct serve_pc){0};
        }
    }
    platform_mutex_unlock(&s->lock);
    retry_ready_tell(s->ready);
}

void spt_cast_server_end(struct spt_cast_server *s) {
    platform_mutex_lock(&s->lock);
    s->ending = true;
    platform_mutex_unlock(&s->lock);
    retry_stop_now(s->stop);
    retry_ready_tell(s->ready);
    // authclient_link_answer returns once no call is in the handler it replaces
    authclient_link_answer(s->config.link, STR(SPT_CAST_KIND), nullptr, nullptr);
    authclient_link_answer(s->config.link, STR(SPT_CAST_TIME_KIND), nullptr, nullptr);
    authclient_link_answer(s->config.link, STR(SPT_CAST_INFO_KIND), nullptr, nullptr);
    retry_stop_free(s->stop);
    retry_ready_free(s->ready);
    platform_mutex_finish(&s->lock);
    alloc_c_free(s->config.a, s, ALLOC_SITE);
}

bool spt_cast_server_is_live(struct spt_cast_server *s) {
    platform_mutex_lock(&s->lock);
    const bool live = s->live && !s->ending;
    platform_mutex_unlock(&s->lock);
    return live;
}

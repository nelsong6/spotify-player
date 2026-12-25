// The visualization's analyzer, bands and colours (ui/streaming.rs), and the ASCII cover's sampling
// (ui/ascii_cover.rs). The FFT is KISS FFT's real transform, in double (the world's one
// configuration of it) where the Rust ran rustfft in f32.
#include "viz.h"

#include <math.h>
#include <string.h>

#include "drawn.h"
#include "platform/core.h"

// The world's KISS FFT is compiled with double samples (its pin's -Dkiss_fft_scalar=double).
#define kiss_fft_scalar double
#include <kiss_fftr.h>

#define VIZ_FFT_SIZE 1024
// New samples taken per FFT frame: at 44.1 kHz about 2.9 ms between updates.
#define VIZ_HOP_SIZE 128
// Per-hop decay of a band, and the slower one of the peak envelope (about 4.5 s to 1 %).
#define VIZ_DECAY 0.985f
#define VIZ_DECAY_PEAK 0.9985f
// The rate the screen's decay assumes between updates.
#define VIZ_SAMPLE_RATE 44100.0f
#define VIZ_PEAK_FALL_PER_SEC 0.6f
// How far a blended palette's hue turns from the bass to the treble, in degrees.
#define VIZ_HUE_SWEEP 40.0f
#define VIZ_PI 3.14159265358979323846f

// --- The bands -------------------------------------------------------------------------------------

void spt_viz_bands_init(struct spt_viz_bands *b, bool enabled, uint64_t now_ms) {
    *b = (struct spt_viz_bands){.updated_ms = now_ms, .peak_envelope = 1e-6f, .enabled = enabled, .peaks_ms = now_ms};
    platform_mutex_init(&b->lock);
}

void spt_viz_bands_finish(struct spt_viz_bands *b) { platform_mutex_finish(&b->lock); }

void spt_viz_bands_set_enabled(struct spt_viz_bands *b, bool enabled) {
    platform_mutex_lock(&b->lock);
    b->enabled = enabled;
    platform_mutex_unlock(&b->lock);
}

bool spt_viz_bands_enabled(struct spt_viz_bands *b) {
    platform_mutex_lock(&b->lock);
    bool enabled = b->enabled;
    platform_mutex_unlock(&b->lock);
    return enabled;
}

// The hops of the reference rate in elapsed milliseconds.
static float viz_hops(uint64_t elapsed_ms, float rate) {
    return (float)elapsed_ms / 1000.0f * rate / (float)VIZ_HOP_SIZE;
}

static uint64_t viz_since(uint64_t then, uint64_t now) { return now > then ? now - then : 0; }

bool spt_viz_band_levels(struct spt_viz_bands *b, uint64_t now_ms, float out[SPT_VIZ_BANDS]) {
    platform_mutex_lock(&b->lock);
    if (!b->is_active) {
        platform_mutex_unlock(&b->lock);
        return false;
    }
    // the levels fade between the analyzer's updates, measured against the peak envelope
    float hops = viz_hops(viz_since(b->updated_ms, now_ms), VIZ_SAMPLE_RATE);
    float decay = powf(VIZ_DECAY, hops);
    float norm = b->peak_envelope * powf(VIZ_DECAY_PEAK, hops);
    if (norm < 1e-6f) norm = 1e-6f;
    memcpy(out, b->values, sizeof b->values);
    platform_mutex_unlock(&b->lock);
    for (size_t i = 0; i < SPT_VIZ_BANDS; i++) {
        float level = out[i] * decay / norm;
        level = level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level;
        // a gamma of 0.5 lifts quiet bands without clipping loud ones
        out[i] = powf(level, 0.5f);
    }
    return true;
}

void spt_viz_track_peaks(struct spt_viz_bands *b, const float levels[SPT_VIZ_BANDS], uint64_t now_ms,
                         float out[SPT_VIZ_BANDS]) {
    platform_mutex_lock(&b->lock);
    float fall = (float)viz_since(b->peaks_ms, now_ms) / 1000.0f * VIZ_PEAK_FALL_PER_SEC;
    b->peaks_ms = now_ms;
    for (size_t i = 0; i < SPT_VIZ_BANDS; i++) {
        float sunk = b->peaks[i] - fall;
        b->peaks[i] = sunk > levels[i] ? sunk : levels[i];
    }
    memcpy(out, b->peaks, sizeof b->peaks);
    platform_mutex_unlock(&b->lock);
}

// --- The analyzer -----------------------------------------------------------------------------------

struct spt_viz_fft {
    kiss_fftr_cfg cfg;
    void *mem;
    size_t mem_len;
    double in[VIZ_FFT_SIZE];
    kiss_fft_cpx out[VIZ_FFT_SIZE / 2 + 1];
};

void spt_viz_band_ranges(size_t num_bins, size_t num_bands, size_t *start, size_t *end) {
    double log_max = (double)num_bins;
    size_t used_up_to = 1; // bin 0, the DC component, is left out
    for (size_t band = 0; band < num_bands; band++) {
        if (used_up_to >= num_bins) {
            // every bin is used: the rest are silent
            start[band] = num_bins - 1;
            end[band] = num_bins;
            continue;
        }
        double t_start = (double)band / (double)num_bands, t_end = (double)(band + 1) / (double)num_bands;
        size_t natural_start = (size_t)pow(log_max, t_start), natural_end = (size_t)pow(log_max, t_end);
        // past the bins already used, so the low bands don't all share one bin
        size_t s = natural_start > used_up_to ? natural_start : used_up_to;
        if (s > num_bins - 1) s = num_bins - 1;
        size_t e = natural_end > s + 1 ? natural_end : s + 1;
        if (e > num_bins) e = num_bins;
        used_up_to = e;
        start[band] = s;
        end[band] = e;
    }
}

void spt_viz_analyzer_init(struct spt_viz_analyzer *z, struct allocator *a, struct spt_viz_bands *bands, float rate) {
    *z = (struct spt_viz_analyzer){.a = a, .bands = bands, .rate = rate};
    z->cap = (size_t)VIZ_FFT_SIZE * 2;
    z->samples = ALLOC(a, float, z->cap);
    z->fft = ALLOC_ZEROED(a, struct spt_viz_fft, 1);
    size_t len = 0;
    (void)kiss_fftr_alloc(VIZ_FFT_SIZE, 0, nullptr, &len);
    z->fft->mem = alloc_grab(a, len, 1, alignof(max_align_t), ALLOC_SITE);
    z->fft->mem_len = len;
    size_t given = len;
    z->fft->cfg = kiss_fftr_alloc(VIZ_FFT_SIZE, 0, z->fft->mem, &given);
    if (z->fft->cfg == nullptr) fault("KISS FFT has no real transform of %d points", VIZ_FFT_SIZE);
    z->window = ALLOC(a, float, VIZ_FFT_SIZE);
    for (size_t i = 0; i < VIZ_FFT_SIZE; i++) {
        z->window[i] = 0.5f * (1.0f - cosf(2.0f * VIZ_PI * (float)i / (float)(VIZ_FFT_SIZE - 1)));
    }
    z->magnitudes = ALLOC(a, float, VIZ_FFT_SIZE / 2);
    spt_viz_band_ranges(VIZ_FFT_SIZE / 2, SPT_VIZ_BANDS, z->band_start, z->band_end);
}

void spt_viz_analyzer_drop(struct spt_viz_analyzer *z) {
    if (z->fft != nullptr) {
        alloc_drop(z->a, z->fft->mem, z->fft->mem_len, 1, alignof(max_align_t), ALLOC_SITE);
        ALLOC_DROP(z->a, z->fft, 1);
    }
    ALLOC_DROP(z->a, z->samples, z->cap);
    ALLOC_DROP(z->a, z->window, VIZ_FFT_SIZE);
    ALLOC_DROP(z->a, z->magnitudes, VIZ_FFT_SIZE / 2);
    *z = (struct spt_viz_analyzer){0};
}

void spt_viz_analyzer_stop(struct spt_viz_analyzer *z, uint64_t now_ms) {
    struct spt_viz_bands *b = z->bands;
    platform_mutex_lock(&b->lock);
    memset(b->values, 0, sizeof b->values);
    b->peak_envelope = 1e-6f;
    b->updated_ms = now_ms;
    b->is_active = false;
    memset(b->peaks, 0, sizeof b->peaks);
    platform_mutex_unlock(&b->lock);
    z->len = 0;
}

// smooth_bands: one pass of [0.25, 0.5, 0.25] across neighbouring bands.
static void viz_smooth(float *bands, size_t n) {
    float scratch[SPT_VIZ_BANDS];
    memcpy(scratch, bands, n * sizeof *bands);
    for (size_t i = 0; i < n; i++) {
        float prev = scratch[i > 0 ? i - 1 : 0], next = scratch[i + 1 < n ? i + 1 : n - 1];
        bands[i] = prev * 0.25f + scratch[i] * 0.5f + next * 0.25f;
    }
}

// One FFT frame of VIZ_FFT_SIZE samples, into the bands.
static void viz_hop(struct spt_viz_analyzer *z, const float *samples, uint64_t now_ms) {
    struct spt_viz_fft *fft = z->fft;
    for (size_t i = 0; i < VIZ_FFT_SIZE; i++) fft->in[i] = (double)(samples[i] * z->window[i]);
    kiss_fftr(fft->cfg, fft->in, fft->out);
    for (size_t i = 0; i < VIZ_FFT_SIZE / 2; i++) z->magnitudes[i] = (float)hypot(fft->out[i].r, fft->out[i].i);
    float fresh[SPT_VIZ_BANDS];
    for (size_t band = 0; band < SPT_VIZ_BANDS; band++) {
        // each band's RMS over its bins
        float sum = 0.0f;
        for (size_t i = z->band_start[band]; i < z->band_end[band]; i++) sum += z->magnitudes[i] * z->magnitudes[i];
        fresh[band] = sqrtf(sum / (float)(z->band_end[band] - z->band_start[band]));
    }
    viz_smooth(fresh, SPT_VIZ_BANDS);

    // the time since the last hop decays what's kept, and anything louder takes its place
    struct spt_viz_bands *b = z->bands;
    platform_mutex_lock(&b->lock);
    float hops = viz_hops(viz_since(b->updated_ms, now_ms), z->rate);
    float decay = powf(VIZ_DECAY, hops), peak_decay = powf(VIZ_DECAY_PEAK, hops);
    float frame_peak = 0.0f;
    for (size_t i = 0; i < SPT_VIZ_BANDS; i++) {
        if (fresh[i] > frame_peak) frame_peak = fresh[i];
        float kept = b->values[i] * decay;
        b->values[i] = kept > fresh[i] ? kept : fresh[i];
    }
    float envelope = b->peak_envelope * peak_decay;
    b->peak_envelope = envelope > frame_peak ? envelope : frame_peak;
    b->updated_ms = now_ms;
    platform_mutex_unlock(&b->lock);
}

void spt_viz_analyzer_push(struct spt_viz_analyzer *z, const float *samples, size_t len, uint64_t now_ms) {
    struct spt_viz_bands *b = z->bands;
    platform_mutex_lock(&b->lock);
    if (!b->enabled) {
        platform_mutex_unlock(&b->lock);
        z->len = 0;
        return;
    }
    const bool starts = !b->is_active;
    b->is_active = true;
    platform_mutex_unlock(&b->lock);
    if (starts) spt_drawn_changed(); // from here on it is drawn frame by frame

    // the interleaved stereo mixed down to mono
    size_t mono = len / 2 + len % 2;
    if (z->len + mono > z->cap) {
        size_t cap = z->cap;
        while (cap < z->len + mono) cap *= 2;
        z->samples = ALLOC_RESIZE(z->a, z->samples, z->cap, cap);
        z->cap = cap;
    }
    for (size_t i = 0; i < len; i += 2) {
        z->samples[z->len++] = i + 1 < len ? (float)(((double)samples[i] + samples[i + 1]) / 2.0) : samples[i];
    }
    // the bands change after every hop, so a transient shows within one
    size_t at = 0;
    while (z->len - at >= VIZ_FFT_SIZE) {
        viz_hop(z, &z->samples[at], now_ms);
        at += VIZ_HOP_SIZE;
    }
    if (at > 0) {
        memmove(z->samples, &z->samples[at], (z->len - at) * sizeof *z->samples);
        z->len -= at;
    }
}

void spt_viz_feed_init(struct spt_viz_feed *f, struct allocator *a, struct spt_viz_bands *bands) {
    *f = (struct spt_viz_feed){.a = a, .bands = bands};
}

void spt_viz_feed_drop(struct spt_viz_feed *f) {
    if (f->has_analyzer) spt_viz_analyzer_drop(&f->analyzer);
    f->has_analyzer = false;
}

void spt_viz_feed_push(void *ctx, uint32_t rate, const float *samples, size_t len) {
    struct spt_viz_feed *f = ctx;
    if (f->has_analyzer && f->rate != rate) spt_viz_feed_drop(f);
    if (!f->has_analyzer) {
        spt_viz_analyzer_init(&f->analyzer, f->a, f->bands, (float)rate);
        f->has_analyzer = true;
        f->rate = rate;
    }
    spt_viz_analyzer_push(&f->analyzer, samples, len, platform_timer_ms());
}

void spt_viz_feed_stop(void *ctx) {
    struct spt_viz_feed *f = ctx;
    if (!f->has_analyzer) return;
    spt_viz_analyzer_stop(&f->analyzer, platform_timer_ms());
    spt_viz_feed_drop(f);
}

// --- Colours -----------------------------------------------------------------------------------------

static float viz_rem360(float x) {
    float r = fmodf(x, 360.0f);
    return r < 0.0f ? r + 360.0f : r;
}

static float viz_radians(float degrees) { return degrees * (VIZ_PI / 180.0f); }

struct spt_oklab spt_oklab_from_rgb(const uint8_t rgb[3]) {
    float lin[3];
    for (size_t i = 0; i < 3; i++) {
        float c = (float)rgb[i] / 255.0f;
        lin[i] = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
    }
    float l = cbrtf(0.41222146f * lin[0] + 0.53633255f * lin[1] + 0.051445995f * lin[2]);
    float m = cbrtf(0.2119035f * lin[0] + 0.6806995f * lin[1] + 0.10739696f * lin[2]);
    float s = cbrtf(0.08830246f * lin[0] + 0.28171885f * lin[1] + 0.6299787f * lin[2]);
    return (struct spt_oklab){
        .l = 0.21045426f * l + 0.7936178f * m - 0.004072047f * s,
        .a = 1.9779985f * l - 2.4285922f * m + 0.4505937f * s,
        .b = 0.025904037f * l + 0.78277177f * m - 0.80867577f * s,
    };
}

static void viz_linear_rgb(struct spt_oklab c, float out[3]) {
    float l = c.l + 0.39633778f * c.a + 0.21580376f * c.b;
    float m = c.l - 0.105561346f * c.a - 0.06385417f * c.b;
    float s = c.l - 0.08948418f * c.a - 1.2914855f * c.b;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    out[0] = 4.0767417f * l - 3.3077116f * m + 0.23096994f * s;
    out[1] = -1.268438f * l + 2.6097574f * m - 0.34131938f * s;
    out[2] = -0.0041960863f * l - 0.7034186f * m + 1.7076147f * s;
}

struct tui_color spt_oklab_color(struct spt_oklab c) {
    float lin[3];
    viz_linear_rgb(c, lin);
    uint8_t rgb[3];
    for (size_t i = 0; i < 3; i++) {
        float v = lin[i] < 0.0f ? 0.0f : lin[i] > 1.0f ? 1.0f : lin[i];
        v = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
        rgb[i] = (uint8_t)roundf(v * 255.0f);
    }
    return tui_rgb(rgb[0], rgb[1], rgb[2]);
}

float spt_oklab_hue(struct spt_oklab c) { return viz_rem360(atan2f(c.b, c.a) * (180.0f / VIZ_PI)); }

// From lightness, chroma and hue in degrees, the chroma lowered until the colour is in sRGB.
static struct spt_oklab viz_from_lch(float l, float c, float hue) {
    float sin = sinf(viz_radians(hue)), cos = cosf(viz_radians(hue));
    for (;;) {
        struct spt_oklab color = {.l = l, .a = c * cos, .b = c * sin};
        float lin[3];
        viz_linear_rgb(color, lin);
        bool inside = true;
        for (size_t i = 0; i < 3; i++) inside = inside && lin[i] >= 0.0f && lin[i] <= 1.0f;
        if (c <= 0.0f || inside) return color;
        c -= 0.005f;
    }
}

static struct spt_oklab viz_lerp(struct spt_oklab x, struct spt_oklab y, float t) {
    return (struct spt_oklab){x.l + (y.l - x.l) * t, x.a + (y.a - x.a) * t, x.b + (y.b - x.b) * t};
}

// A gradient from a deep shade of base to a pale glow of accent, through a vivid hue between.
static struct spt_bar_palette viz_from_hues(float base, float accent) {
    float mid = base + (viz_rem360(accent - base + 540.0f) - 180.0f) / 2.0f;
    return (struct spt_bar_palette){
        .low = viz_from_lch(0.45f, 0.13f, base),
        .mid = viz_from_lch(0.68f, 0.16f, mid),
        .high = viz_from_lch(0.88f, 0.11f, accent),
    };
}

struct spt_bar_palette spt_bar_palette_default(void) { return viz_from_hues(290.0f, 70.0f); }

#define VIZ_HUE_BINS 24

struct viz_hue_bin {
    float weight, a, b;
};

// A bin with its neighbours, so a hue split over a bin's edge isn't undercounted.
static struct viz_hue_bin viz_around(const struct viz_hue_bin *bins, size_t i) {
    struct viz_hue_bin sum = {0};
    for (size_t d = 0; d < 3; d++) {
        const struct viz_hue_bin *bin = &bins[(i + VIZ_HUE_BINS - 1 + d) % VIZ_HUE_BINS];
        sum.weight += bin->weight;
        sum.a += bin->a;
        sum.b += bin->b;
    }
    return sum;
}

static bool viz_near(size_t i, size_t primary) {
    size_t d = i > primary ? i - primary : primary - i;
    return (d < VIZ_HUE_BINS - d ? d : VIZ_HUE_BINS - d) < 4;
}

bool spt_bar_palette_from_cover(const struct spt_cover_cell *cells, size_t count, struct spt_bar_palette *out) {
    struct viz_hue_bin bins[VIZ_HUE_BINS] = {0};
    for (size_t p = 0; p < count; p++) {
        struct spt_oklab lab = spt_oklab_from_rgb(cells[p].rgb);
        float c = hypotf(lab.a, lab.b);
        if (c < 0.03f) continue;
        // very dark and very light pixels carry little of a cover's character
        float w = 4.0f * lab.l * (1.0f - lab.l);
        w = c * (w > 0.0f ? w : 0.0f);
        size_t bin = (size_t)(spt_oklab_hue(lab) / (360.0f / VIZ_HUE_BINS));
        if (bin > VIZ_HUE_BINS - 1) bin = VIZ_HUE_BINS - 1;
        bins[bin].weight += w;
        bins[bin].a += lab.a / c * w;
        bins[bin].b += lab.b / c * w;
    }
    // max_by keeps the last of equal scores
    size_t primary = 0;
    for (size_t i = 1; i < VIZ_HUE_BINS; i++) {
        if (viz_around(bins, i).weight >= viz_around(bins, primary).weight) primary = i;
    }
    float primary_score = viz_around(bins, primary).weight;
    if (primary_score < 0.01f * (float)count) return false;
    struct viz_hue_bin p = viz_around(bins, primary);
    float base = viz_rem360(atan2f(p.b, p.a) * (180.0f / VIZ_PI));
    // the accent sits at least 60 degrees round the wheel, and only with a fair share of the colour
    bool has_accent = false;
    size_t accent = 0;
    for (size_t i = 0; i < VIZ_HUE_BINS; i++) {
        if (viz_near(i, primary)) continue;
        if (!has_accent || viz_around(bins, i).weight >= viz_around(bins, accent).weight) accent = i;
        has_accent = true;
    }
    float accent_hue = base + VIZ_HUE_SWEEP;
    if (has_accent && viz_around(bins, accent).weight >= 0.2f * primary_score) {
        struct viz_hue_bin q = viz_around(bins, accent);
        accent_hue = viz_rem360(atan2f(q.b, q.a) * (180.0f / VIZ_PI));
    }
    *out = viz_from_hues(base, accent_hue);
    return true;
}

void spt_bar_colors_of(const struct spt_theme *theme, const struct spt_bar_palette *cover,
                       struct spt_bar_colors *out) {
    *out = (struct spt_bar_colors){0};
    struct tui_color low, mid, high;
    if (!spt_theme_visualization(theme, &low, &mid, &high)) {
        out->palette = cover != nullptr ? *cover : spt_bar_palette_default();
        return;
    }
    if (low.kind == tui_color_rgb && mid.kind == tui_color_rgb && high.kind == tui_color_rgb) {
        out->palette = (struct spt_bar_palette){
            .low = spt_oklab_from_rgb((const uint8_t[3]){low.r, low.g, low.b}),
            .mid = spt_oklab_from_rgb((const uint8_t[3]){mid.r, mid.g, mid.b}),
            .high = spt_oklab_from_rgb((const uint8_t[3]){high.r, high.g, high.b}),
        };
        return;
    }
    *out = (struct spt_bar_colors){.stops = true, .low = low, .mid = mid, .high = high};
}

struct tui_color spt_bar_colors_at(const struct spt_bar_colors *c, float t, float sin, float cos) {
    if (c->stops) return t < 0.25f ? c->low : t < 0.75f ? c->mid : c->high;
    const struct spt_bar_palette *p = &c->palette;
    struct spt_oklab lab = t < 0.5f ? viz_lerp(p->low, p->mid, t * 2.0f) : viz_lerp(p->mid, p->high, (t - 0.5f) * 2.0f);
    struct spt_oklab turned = {.l = lab.l, .a = lab.a * cos - lab.b * sin, .b = lab.a * sin + lab.b * cos};
    return spt_oklab_color(turned);
}

struct tui_color spt_bar_colors_accent(const struct spt_bar_colors *c) {
    return spt_bar_colors_at(c, 0.85f, 0.0f, 1.0f);
}

char spt_viz_cap_glyph(float left, float h, float right) {
    if (left < h - 0.5f && right < h - 0.5f) return '^';
    if (right > h + 0.5f) return '/';
    if (left > h + 0.5f) return '\\';
    // a flat top's glyph sits as high in the cell as the bar reaches into it
    float fract = h - truncf(h);
    if (fract < 1.0f / 3.0f) return '_';
    if (fract < 2.0f / 3.0f) return '-';
    return '~';
}

// --- The ASCII cover ---------------------------------------------------------------------------------

// Characters from darkest to brightest.
static const char cover_ramp[] = " .:-=+*#%@";
// The lowest bands, about the bass, drive the pulse.
#define COVER_BASS_BANDS 6

// One pass of image's Triangle resampling along an axis: for each output position, the first source
// position and the weights from there.
struct cover_taps {
    size_t left, count;
    float *weights;
};

static void cover_taps_of(size_t from, size_t to, struct cover_taps *taps, struct allocator *a) {
    float ratio = (float)from / (float)to;
    float sratio = ratio < 1.0f ? 1.0f : ratio;
    float support = 1.0f * sratio;
    for (size_t o = 0; o < to; o++) {
        float input = ((float)o + 0.5f) * ratio;
        int64_t left = (int64_t)floorf(input - support);
        left = left < 0 ? 0 : left > (int64_t)from - 1 ? (int64_t)from - 1 : left;
        int64_t right = (int64_t)ceilf(input + support);
        right = right < left + 1 ? left + 1 : right > (int64_t)from ? (int64_t)from : right;
        input -= 0.5f;
        size_t count = (size_t)(right - left);
        float *w = ALLOC(a, float, count);
        float sum = 0.0f;
        for (size_t i = 0; i < count; i++) {
            float x = fabsf(((float)(left + (int64_t)i) - input) / sratio);
            w[i] = x < 1.0f ? 1.0f - x : 0.0f;
            sum += w[i];
        }
        for (size_t i = 0; i < count; i++) w[i] /= sum;
        taps[o] = (struct cover_taps){.left = (size_t)left, .count = count, .weights = w};
    }
}

static void cover_taps_drop(struct cover_taps *taps, size_t len, struct allocator *a) {
    for (size_t i = 0; i < len; i++) ALLOC_DROP(a, taps[i].weights, taps[i].count);
    ALLOC_DROP(a, taps, len);
}

void spt_cover_sample(const uint8_t *rgb, uint32_t width, uint32_t height, uint16_t cols, uint16_t rows,
                      struct spt_cover_cell *out, struct allocator *a) {
    size_t n = (size_t)cols * rows;
    if (n == 0) return;
    if (width == cols && height == rows) {
        for (size_t i = 0; i < n; i++) memcpy(out[i].rgb, &rgb[i * 3], 3);
    } else {
        // the rows first into floats, then the columns, rounded to bytes (image's resize)
        struct cover_taps *down = ALLOC(a, struct cover_taps, rows);
        struct cover_taps *across = ALLOC(a, struct cover_taps, cols);
        cover_taps_of(height, rows, down, a);
        cover_taps_of(width, cols, across, a);
        float *tmp = ALLOC_ZEROED(a, float, (size_t)width * rows * 3);
        for (size_t y = 0; y < rows; y++) {
            for (size_t x = 0; x < width; x++) {
                float *t = &tmp[(y * width + x) * 3];
                for (size_t i = 0; i < down[y].count; i++) {
                    const uint8_t *p = &rgb[((down[y].left + i) * width + x) * 3];
                    for (size_t ch = 0; ch < 3; ch++) t[ch] += (float)p[ch] * down[y].weights[i];
                }
            }
        }
        for (size_t y = 0; y < rows; y++) {
            for (size_t x = 0; x < cols; x++) {
                float t[3] = {0};
                for (size_t i = 0; i < across[x].count; i++) {
                    const float *p = &tmp[(y * width + across[x].left + i) * 3];
                    for (size_t ch = 0; ch < 3; ch++) t[ch] += p[ch] * across[x].weights[i];
                }
                for (size_t ch = 0; ch < 3; ch++) {
                    float v = t[ch] < 0.0f ? 0.0f : t[ch] > 255.0f ? 255.0f : t[ch];
                    out[y * cols + x].rgb[ch] = (uint8_t)roundf(v);
                }
            }
        }
        ALLOC_DROP(a, tmp, (size_t)width * rows * 3);
        cover_taps_drop(down, rows, a);
        cover_taps_drop(across, cols, a);
    }
    float min = 1.0f, max = 0.0f;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *p = out[i].rgb;
        float lum = (0.2126f * (float)p[0] + 0.7152f * (float)p[1] + 0.0722f * (float)p[2]) / 255.0f;
        out[i].lum = lum;
        min = lum < min ? lum : min;
        max = lum > max ? lum : max;
    }
    // the luminance stretched over the whole ramp, so a dark or bright cover still shows its shapes
    if (max > min) {
        for (size_t i = 0; i < n; i++) out[i].lum = (out[i].lum - min) / (max - min);
    }
}

void spt_cover_cell_look(struct spt_cover_cell cell, float gain, char *ch, struct tui_color *fg) {
    float lum = cell.lum * gain;
    lum = lum < 0.0f ? 0.0f : lum > 1.0f ? 1.0f : lum;
    *ch = cover_ramp[(size_t)roundf(lum * (float)(sizeof cover_ramp - 2))];
    uint8_t rgb[3];
    for (size_t i = 0; i < 3; i++) {
        float v = (float)cell.rgb[i] * gain;
        rgb[i] = (uint8_t)(v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v);
    }
    *fg = tui_rgb(rgb[0], rgb[1], rgb[2]);
}

void spt_ascii_cover_init(struct spt_ascii_cover *c, struct allocator *a) {
    *c = (struct spt_ascii_cover){.a = a};
    buf_init(&c->url, a);
}

void spt_ascii_cover_drop(struct spt_ascii_cover *c) {
    buf_drop(&c->url);
    ALLOC_DROP(c->a, c->cells, c->len);
    *c = (struct spt_ascii_cover){0};
}

static bool cover_rect_eq(struct tui_rect x, struct tui_rect y) {
    return x.x == y.x && x.y == y.y && x.width == y.width && x.height == y.height;
}

void spt_ascii_cover_render(struct spt_ascii_cover *c, enum spt_ascii_cover_mode mode, struct tui_buffer *buf, str url,
                            const uint8_t *rgb, uint32_t width, uint32_t height, struct tui_rect area,
                            const float *levels) {
    if (tui_rect_is_empty(area)) return;
    if (!str_eq(buf_str(&c->url), url) || !cover_rect_eq(c->area, area)) {
        ALLOC_DROP(c->a, c->cells, c->len);
        c->len = (size_t)area.width * area.height;
        c->cells = ALLOC(c->a, struct spt_cover_cell, c->len);
        spt_cover_sample(rgb, width, height, area.width, area.height, c->cells, c->a);
        c->has_palette = spt_bar_palette_from_cover(c->cells, c->len, &c->palette);
        buf_clear(&c->url);
        buf_put(&c->url, url);
        c->area = area;
    }
    float gain = 1.0f;
    if (mode == spt_ascii_cover_pulse && levels != nullptr) {
        float bass = 0.0f;
        for (size_t i = 0; i < COVER_BASS_BANDS; i++) bass += levels[i];
        gain = 0.4f + bass / (float)COVER_BASS_BANDS;
    }
    for (uint16_t y = 0; y < area.height; y++) {
        for (uint16_t x = 0; x < area.width; x++) {
            struct tui_cell *cell = tui_buffer_cell(buf, (uint16_t)(area.x + x), (uint16_t)(area.y + y));
            if (cell == nullptr) continue;
            char ch;
            struct tui_color fg;
            spt_cover_cell_look(c->cells[(size_t)y * area.width + x], gain, &ch, &fg);
            tui_cell_set_char(cell, (uint32_t)(unsigned char)ch);
            tui_cell_set_style(cell, tui_style_fg(tui_style(), fg));
        }
    }
}

// --- Together ----------------------------------------------------------------------------------------

void spt_viz_init(struct spt_viz *v, struct allocator *a, bool enabled) {
    spt_viz_bands_init(&v->bands, enabled, platform_timer_ms());
    spt_viz_feed_init(&v->feed, a, &v->bands);
    spt_ascii_cover_init(&v->cover, a);
}

void spt_viz_drop(struct spt_viz *v) {
    spt_viz_feed_drop(&v->feed);
    spt_ascii_cover_drop(&v->cover);
    spt_viz_bands_finish(&v->bands);
}

// The visualization's analyzer, colours and bar tops (ui/streaming.rs's tests), and the ASCII cover's
// sampling (ui/ascii_cover.rs's).
#include "../src/viz.h"

#include <math.h>
#include <string.h>

#include "check.h"
#include "platform/core.h"

static bool same_rgb(struct tui_color c, const uint8_t rgb[3]) {
    return c.kind == tui_color_rgb && c.r == rgb[0] && c.g == rgb[1] && c.b == rgb[2];
}

static void oklab_round_trips_rgb(void) {
    static const uint8_t colors[][3] = {{0, 0, 0}, {255, 255, 255}, {200, 30, 90}, {12, 140, 250}};
    for (size_t i = 0; i < sizeof colors / sizeof colors[0]; i++) {
        CHECK(same_rgb(spt_oklab_color(spt_oklab_from_rgb(colors[i])), colors[i]));
    }
}

static float angle(float a, float b) {
    float d = fmodf(a - b, 360.0f);
    if (d < 0.0f) d += 360.0f;
    return d < 360.0f - d ? d : 360.0f - d;
}

static void cover_palette_follows_the_cover_hues(void) {
    static const uint8_t red[3] = {200, 40, 40}, blue[3] = {40, 60, 200};
    // mostly red with a blue accent: red at the base, blue at the top
    struct spt_cover_cell cover[100] = {0};
    for (size_t i = 0; i < 100; i++) memcpy(cover[i].rgb, i < 70 ? red : blue, 3);
    struct spt_bar_palette palette;
    CHECK(spt_bar_palette_from_cover(cover, 100, &palette));
    CHECK(angle(spt_oklab_hue(palette.low), spt_oklab_hue(spt_oklab_from_rgb(red))) < 15.0f);
    CHECK(angle(spt_oklab_hue(palette.high), spt_oklab_hue(spt_oklab_from_rgb(blue))) < 15.0f);
    // a gray cover has no colours to draw from
    for (size_t i = 0; i < 100; i++) memset(cover[i].rgb, 128, 3);
    CHECK(!spt_bar_palette_from_cover(cover, 100, &palette));
}

static void cap_glyph_follows_the_neighbours(void) {
    CHECK(spt_viz_cap_glyph(1.0f, 3.0f, 1.0f) == '^');
    CHECK(spt_viz_cap_glyph(3.0f, 3.0f, 5.0f) == '/');
    CHECK(spt_viz_cap_glyph(5.0f, 3.0f, 3.0f) == '\\');
    CHECK(spt_viz_cap_glyph(3.1f, 3.1f, 3.1f) == '_');
    CHECK(spt_viz_cap_glyph(3.5f, 3.5f, 3.5f) == '-');
    CHECK(spt_viz_cap_glyph(3.9f, 3.9f, 3.9f) == '~');
}

static char look(float lum, uint8_t gray, float gain) {
    char ch = 0;
    struct tui_color fg;
    spt_cover_cell_look((struct spt_cover_cell){.lum = lum, .rgb = {gray, gray, gray}}, gain, &ch, &fg);
    return ch;
}

static void sample_fills_one_cell_per_pixel_and_ramps_by_brightness(void) {
    uint8_t img[32 * 32 * 3];
    for (size_t y = 0; y < 32; y++) {
        for (size_t x = 0; x < 32; x++) memset(&img[(y * 32 + x) * 3], (int)(x * 8), 3);
    }
    struct spt_cover_cell cells[16 * 8];
    spt_cover_sample(img, 32, 32, 16, 8, cells, alloc_heap());
    CHECK(cells[0].lum < cells[15].lum);
    CHECK(look(0.0f, 0, 1.0f) == ' ');
    CHECK(look(1.0f, 255, 1.0f) == '@');
    // pulse gain brightens a mid-gray cell's character
    CHECK(look(0.5f, 128, 1.4f) != look(0.5f, 128, 1.0f));
}

// image's resize_exact with its Triangle filter, and a same-size sample copied.
static void sample_resizes_as_image_does(void) {
    static const uint8_t row[4 * 3] = {0, 0, 0, 100, 100, 100, 200, 200, 200, 40, 40, 40};
    struct spt_cover_cell cells[4];
    spt_cover_sample(row, 4, 1, 2, 1, cells, alloc_heap());
    // the first cell's centre is 1.0 with a support of 2: pixels 0, 1 and 2 weighted 0.75, 0.75 and
    // 0.25, so (0 * 0.75 + 100 * 0.75 + 200 * 0.25) / 1.75
    CHECK(cells[0].rgb[0] == 71);
    spt_cover_sample(row, 4, 1, 4, 1, cells, alloc_heap());
    CHECK(cells[1].rgb[0] == 100 && cells[3].rgb[0] == 40);
    CHECK(cells[0].lum == 0.0f && cells[2].lum == 1.0f);
}

static void band_ranges_cover_the_bins(void) {
    size_t start[SPT_VIZ_BANDS], end[SPT_VIZ_BANDS];
    spt_viz_band_ranges(512, SPT_VIZ_BANDS, start, end);
    // past DC, each band at least one bin, in order, up to the last bin
    CHECK(start[0] == 1);
    for (size_t i = 0; i < SPT_VIZ_BANDS; i++) {
        CHECK(end[i] > start[i]);
        if (i > 0) CHECK(start[i] >= start[i - 1]);
    }
    CHECK(end[SPT_VIZ_BANDS - 1] == 512);
    // with fewer bins than bands, the rest are silent on the last bin
    spt_viz_band_ranges(8, 16, start, end);
    CHECK(start[15] == 7 && end[15] == 8);
}

// A sine of bin's frequency, stereo, len frames.
static void sine(float *out, size_t frames, double bin, double rate) {
    double freq = bin * rate / 1024.0;
    for (size_t i = 0; i < frames; i++) {
        float s = (float)sin(2.0 * 3.14159265358979323846 * freq * (double)i / rate);
        out[2 * i] = s;
        out[2 * i + 1] = s;
    }
}

static void analyzer_finds_a_sine(void) {
    struct spt_viz_bands bands;
    spt_viz_bands_init(&bands, true, 1000);
    struct spt_viz_analyzer z;
    spt_viz_analyzer_init(&z, alloc_heap(), &bands, 44100.0f);
    float levels[SPT_VIZ_BANDS];
    CHECK(!spt_viz_band_levels(&bands, 1000, levels));

    size_t frames = 4096;
    float *samples = ALLOC(alloc_heap(), float, frames * 2);
    sine(samples, frames, 40.0, 44100.0);
    // pushed in uneven pieces, as the sound card hands them over
    spt_viz_analyzer_push(&z, samples, 1000, 1000);
    spt_viz_analyzer_push(&z, &samples[1000], frames * 2 - 1000, 1000);
    CHECK(spt_viz_band_levels(&bands, 1000, levels));
    size_t loudest = 0;
    for (size_t i = 1; i < SPT_VIZ_BANDS; i++) {
        if (levels[i] > levels[loudest]) loudest = i;
    }
    CHECK(z.band_start[loudest] <= 41 && z.band_end[loudest] >= 40);
    CHECK(levels[loudest] > 0.9f);
    CHECK(levels[0] < 0.2f);
    // the samples waiting are fewer than an FFT's worth
    CHECK(z.len < 1024);

    // the levels fade with time, the peaks more slowly
    float later[SPT_VIZ_BANDS], peaks[SPT_VIZ_BANDS];
    CHECK(spt_viz_band_levels(&bands, 1500, later));
    CHECK(later[loudest] < levels[loudest]);
    spt_viz_track_peaks(&bands, levels, 1500, peaks);
    spt_viz_track_peaks(&bands, later, 2000, peaks);
    // half a second sinks a peak 0.3, unless the level is above that
    CHECK(fabsf(peaks[loudest] - fmaxf(levels[loudest] - 0.3f, later[loudest])) < 1e-5f);

    // stopped: nothing to draw until the next push
    spt_viz_analyzer_stop(&z, 2000);
    CHECK(!spt_viz_band_levels(&bands, 2000, levels));

    // hidden: no FFT, and the bars stay down
    spt_viz_bands_set_enabled(&bands, false);
    CHECK(!spt_viz_bands_enabled(&bands));
    spt_viz_analyzer_push(&z, samples, frames * 2, 3000);
    CHECK(!spt_viz_band_levels(&bands, 3000, levels));
    ALLOC_DROP(alloc_heap(), samples, frames * 2);
    spt_viz_analyzer_drop(&z);
    spt_viz_bands_finish(&bands);
}

static void feed_follows_the_rate(void) {
    struct spt_viz viz;
    spt_viz_init(&viz, alloc_heap(), true);
    float samples[(size_t)2048 * 2];
    sine(samples, 2048, 10.0, 48000.0);
    spt_viz_feed_push(&viz.feed, 48000, samples, (size_t)2048 * 2);
    CHECK(viz.feed.has_analyzer && viz.feed.rate == 48000);
    spt_viz_feed_push(&viz.feed, 44100, samples, (size_t)2048 * 2);
    CHECK(viz.feed.has_analyzer && viz.feed.rate == 44100);
    float levels[SPT_VIZ_BANDS];
    CHECK(spt_viz_band_levels(&viz.bands, platform_timer_ms(), levels));
    spt_viz_feed_stop(&viz.feed);
    CHECK(!viz.feed.has_analyzer);
    CHECK(!spt_viz_band_levels(&viz.bands, platform_timer_ms(), levels));
    spt_viz_drop(&viz);
}

static void colors_follow_the_theme(void) {
    struct spt_bar_colors colors;
    struct spt_theme theme = {0};
    // no theme colours: the default gradient, its accent near the top
    spt_bar_colors_of(&theme, nullptr, &colors);
    CHECK(!colors.stops);
    struct spt_bar_palette dusk = spt_bar_palette_default();
    struct tui_color low = spt_bar_colors_at(&colors, 0.0f, 0.0f, 1.0f);
    struct tui_color want = spt_oklab_color(dusk.low);
    CHECK(low.kind == tui_color_rgb && low.r == want.r && low.g == want.g && low.b == want.b);
    CHECK(spt_bar_colors_accent(&colors).kind == tui_color_rgb);
}

int main(void) {
    oklab_round_trips_rgb();
    cover_palette_follows_the_cover_hues();
    cap_glyph_follows_the_neighbours();
    sample_fills_one_cell_per_pixel_and_ramps_by_brightness();
    sample_resizes_as_image_does();
    band_ranges_cover_the_bins();
    analyzer_finds_a_sine();
    feed_follows_the_rate();
    colors_follow_the_theme();
    return check_end("viz_test");
}

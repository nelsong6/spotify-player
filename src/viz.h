// The audio visualization (ui/streaming.rs) and the ASCII cover beside it (ui/ascii_cover.rs): the
// analyzer turning what this PC's sound card plays into frequency bands, the bands the screen
// reads, the bars' colours, and the cover sampled to one cell per pixel.
#ifndef SPT_VIZ_H
#define SPT_VIZ_H

#include "base.h"
#include "config.h"
#include "platform/thread.h"
#include "tui.h"

#define SPT_VIZ_BANDS 128

// --- The bands, shared between the analyzer and the screen (VisBands) -----------------------------

struct spt_viz_bands {
    struct platform_mutex lock;
    float values[SPT_VIZ_BANDS];
    // When values last changed, on the monotonic clock (platform_timer_ms): the screen decays them
    // by the time since.
    uint64_t updated_ms;
    // A slowly falling peak the levels are measured against, so quiet passages look quiet.
    float peak_envelope;
    // Audio plays here; the screen draws no bars while it doesn't.
    bool is_active;
    // The visualization is shown; when it isn't, the analyzer skips the FFT.
    bool enabled;
    // Each band's recent peak, kept by the screen for the peak marks, and when they last sank.
    float peaks[SPT_VIZ_BANDS];
    uint64_t peaks_ms;
};

void spt_viz_bands_init(struct spt_viz_bands *b, bool enabled, uint64_t now_ms);
void spt_viz_bands_finish(struct spt_viz_bands *b);
void spt_viz_bands_set_enabled(struct spt_viz_bands *b, bool enabled);
bool spt_viz_bands_enabled(struct spt_viz_bands *b);
// Each band's level in [0, 1] on a perceptual scale at now_ms; false when nothing plays here.
bool spt_viz_band_levels(struct spt_viz_bands *b, uint64_t now_ms, float out[SPT_VIZ_BANDS]);
// Each band's recent peak: raised to levels, sinking 0.6 bar heights a second since the last call.
void spt_viz_track_peaks(struct spt_viz_bands *b, const float levels[SPT_VIZ_BANDS], uint64_t now_ms,
                         float out[SPT_VIZ_BANDS]);

// --- The analyzer (Analyzer) ---------------------------------------------------------------------

struct spt_viz_fft;

struct spt_viz_analyzer {
    struct allocator *a;
    struct spt_viz_bands *bands;
    float rate;
    // Mono samples waiting: fewer than an FFT's worth between pushes
    float *samples;
    size_t len, cap;
    struct spt_viz_fft *fft;
    float *window;
    float *magnitudes;
    size_t band_start[SPT_VIZ_BANDS], band_end[SPT_VIZ_BANDS];
};

// rate is the rate of the samples pushed, for the decay's timing.
void spt_viz_analyzer_init(struct spt_viz_analyzer *z, struct allocator *a, struct spt_viz_bands *bands, float rate);
void spt_viz_analyzer_drop(struct spt_viz_analyzer *z);
// Interleaved stereo samples just played, at now_ms.
void spt_viz_analyzer_push(struct spt_viz_analyzer *z, const float *samples, size_t len, uint64_t now_ms);
// The audio stopped: the bars fall to silence and the next playback starts afresh.
void spt_viz_analyzer_stop(struct spt_viz_analyzer *z, uint64_t now_ms);

// The bin ranges [start, end) of the log-scale bands over num_bins FFT bins (bin 0 left out).
void spt_viz_band_ranges(size_t num_bins, size_t num_bands, size_t *start, size_t *end);

// What the cast calls with what the sound card played (cast/mod.rs's analyze): an analyzer for the
// rate, made again when the rate changes and dropped when the audio stops. Its pointer is the
// cast hooks' ctx: spt_viz_feed_push and spt_viz_feed_stop are its vis_push and vis_stop.
struct spt_viz_feed {
    struct allocator *a;
    struct spt_viz_bands *bands;
    bool has_analyzer;
    uint32_t rate;
    struct spt_viz_analyzer analyzer;
};

void spt_viz_feed_init(struct spt_viz_feed *f, struct allocator *a, struct spt_viz_bands *bands);
void spt_viz_feed_drop(struct spt_viz_feed *f);
void spt_viz_feed_push(void *ctx, uint32_t rate, const float *samples, size_t len);
void spt_viz_feed_stop(void *ctx);

// --- Colours (Oklab, BarPalette, BarColors) -------------------------------------------------------

// A colour in Oklab, where straight-line blends change evenly to the eye.
struct spt_oklab {
    float l, a, b;
};

struct spt_oklab spt_oklab_from_rgb(const uint8_t rgb[3]);
// The nearest sRGB colour.
struct tui_color spt_oklab_color(struct spt_oklab c);
float spt_oklab_hue(struct spt_oklab c);

// The bars' gradient, low at the base through mid to high at the top.
struct spt_bar_palette {
    struct spt_oklab low, mid, high;
};

// Dusk: violet at the base, rose through the middle, a warm gold at the top.
struct spt_bar_palette spt_bar_palette_default(void);
struct spt_cover_cell;
// A gradient from the colours of a cover's count cells. False for a cover with too little colour.
bool spt_bar_palette_from_cover(const struct spt_cover_cell *cells, size_t count, struct spt_bar_palette *out);

// The bars' colours: the theme's, or a cover-drawn or default gradient when the theme sets none.
// A theme naming any non-RGB colour gives stops: each cell takes the nearest instead of a blend.
struct spt_bar_colors {
    bool stops;
    struct tui_color low, mid, high;
    struct spt_bar_palette palette;
};

void spt_bar_colors_of(const struct spt_theme *theme, const struct spt_bar_palette *cover,
                       struct spt_bar_colors *out);
// The colour at height t in [0, 1], a blend's hue turned by an angle given as its sine and cosine.
struct tui_color spt_bar_colors_at(const struct spt_bar_colors *c, float t, float sin, float cos);
// What marks the track around the bars: its title, play state and progress.
struct tui_color spt_bar_colors_accent(const struct spt_bar_colors *c);

// The top cell of a bar h rows tall between neighbours left and right rows tall.
char spt_viz_cap_glyph(float left, float h, float right);

// --- The ASCII cover (AsciiCover) ----------------------------------------------------------------

// A cell of the sampled cover: its luminance in [0, 1] and its colour.
struct spt_cover_cell {
    float lum;
    uint8_t rgb[3];
};

// An RGB image of width by height pixels (3 bytes each, rows top to bottom) resized to cols by
// rows, one cell a pixel (image's resize_exact with its Triangle filter), its luminance stretched
// over the whole ramp; cols * rows cells into out.
void spt_cover_sample(const uint8_t *rgb, uint32_t width, uint32_t height, uint16_t cols, uint16_t rows,
                      struct spt_cover_cell *out, struct allocator *a);
// A cell's character and colour, both scaled by gain.
void spt_cover_cell_look(struct spt_cover_cell cell, float gain, char *ch, struct tui_color *fg);

// The cover as last drawn: kept until the cover or the area changes.
struct spt_ascii_cover {
    struct allocator *a;
    struct buf url;
    struct tui_rect area;
    struct spt_cover_cell *cells;
    size_t len;
    bool has_palette;
    struct spt_bar_palette palette;
};

void spt_ascii_cover_init(struct spt_ascii_cover *c, struct allocator *a);
void spt_ascii_cover_drop(struct spt_ascii_cover *c);
// The cover (url's RGB image) drawn into area; levels (or nullptr) pulse it in the pulse mode.
void spt_ascii_cover_render(struct spt_ascii_cover *c, enum spt_ascii_cover_mode mode, struct tui_buffer *buf, str url,
                            const uint8_t *rgb, uint32_t width, uint32_t height, struct tui_rect area,
                            const float *levels);

// --- Together ------------------------------------------------------------------------------------

// What the screen draws the visualization from: the bands and the cover. It stays where it was made:
// the cast's threads and the screen hold it.
struct spt_viz {
    struct spt_viz_bands bands;
    struct spt_viz_feed feed;
    struct spt_ascii_cover cover;
};

// enabled is the app config's enable_audio_visualization.
void spt_viz_init(struct spt_viz *v, struct allocator *a, bool enabled);
void spt_viz_drop(struct spt_viz *v);

#endif

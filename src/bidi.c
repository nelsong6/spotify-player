// Right-to-left text put in the order a terminal shows it (utils.rs's to_bidi_string, on
// unicode-bidi 0.3): the Unicode Bidirectional Algorithm's paragraph level (P2, P3), weak types
// (W1 to W7), bracket pairs (N0), neutrals (N1, N2), implicit levels (I1, I2), and the line's
// reset and reordering (L1, L2). What it leaves out of unicode-bidi's: the explicit embeddings and
// isolates (U+202A to U+202E, U+2066 to U+2069), which are dropped as the X9 rule drops a boundary
// neutral; brackets other than ( ) [ ] { }; and the classes of scripts outside the table below,
// which read as left-to-right.
#include "utils.h"

#include "key.h"

enum bidi_class : uint8_t {
    bidi_l,
    bidi_r,
    bidi_al,
    bidi_en,
    bidi_es,
    bidi_et,
    bidi_an,
    bidi_cs,
    bidi_nsm,
    bidi_bn,
    bidi_b,
    bidi_s,
    bidi_ws,
    bidi_on,
};

struct bidi_range {
    uint32_t lo, hi;
    enum bidi_class cls;
};

// The classes of Unicode's DerivedBidiClass for the code points it names here; the first range a
// code point falls in gives its class, so a narrower range comes before a wider one it sits in.
// Anything else is L.
static const struct bidi_range bidi_ranges[] = {
    // ASCII and Latin-1
    {0x00, 0x08, bidi_bn},
    {0x09, 0x09, bidi_s},
    {0x0A, 0x0A, bidi_b},
    {0x0B, 0x0B, bidi_s},
    {0x0C, 0x0C, bidi_ws},
    {0x0D, 0x0D, bidi_b},
    {0x0E, 0x1B, bidi_bn},
    {0x1C, 0x1E, bidi_b},
    {0x1F, 0x1F, bidi_s},
    {0x20, 0x20, bidi_ws},
    {0x21, 0x22, bidi_on},
    {0x23, 0x25, bidi_et},
    {0x26, 0x2A, bidi_on},
    {0x2B, 0x2B, bidi_es},
    {0x2C, 0x2C, bidi_cs},
    {0x2D, 0x2D, bidi_es},
    {0x2E, 0x2F, bidi_cs},
    {0x30, 0x39, bidi_en},
    {0x3A, 0x3A, bidi_cs},
    {0x3B, 0x40, bidi_on},
    {0x5B, 0x60, bidi_on},
    {0x7B, 0x7E, bidi_on},
    {0x7F, 0x84, bidi_bn},
    {0x85, 0x85, bidi_b},
    {0x86, 0x9F, bidi_bn},
    {0xA0, 0xA0, bidi_cs},
    {0xA1, 0xA1, bidi_on},
    {0xA2, 0xA5, bidi_et},
    {0xA6, 0xA9, bidi_on},
    {0xAB, 0xAC, bidi_on},
    {0xAD, 0xAD, bidi_bn},
    {0xAE, 0xAF, bidi_on},
    {0xB0, 0xB1, bidi_et},
    {0xB2, 0xB3, bidi_en},
    {0xB4, 0xB4, bidi_on},
    {0xB6, 0xB8, bidi_on},
    {0xB9, 0xB9, bidi_en},
    {0xBB, 0xBF, bidi_on},
    {0xD7, 0xD7, bidi_on},
    {0xF7, 0xF7, bidi_on},
    // modifier letters, combining marks, Greek and Armenian punctuation
    {0x02B9, 0x02BA, bidi_on},
    {0x02C2, 0x02CF, bidi_on},
    {0x02D2, 0x02DF, bidi_on},
    {0x02E5, 0x02ED, bidi_on},
    {0x02EF, 0x02FF, bidi_on},
    {0x0300, 0x036F, bidi_nsm},
    {0x0374, 0x0375, bidi_on},
    {0x037E, 0x037E, bidi_on},
    {0x0384, 0x0385, bidi_on},
    {0x0387, 0x0387, bidi_on},
    {0x03F6, 0x03F6, bidi_on},
    {0x0483, 0x0489, bidi_nsm},
    {0x058A, 0x058A, bidi_on},
    {0x058D, 0x058E, bidi_on},
    {0x058F, 0x058F, bidi_et},
    // Hebrew
    {0x0591, 0x05BD, bidi_nsm},
    {0x05BF, 0x05BF, bidi_nsm},
    {0x05C1, 0x05C2, bidi_nsm},
    {0x05C4, 0x05C5, bidi_nsm},
    {0x05C7, 0x05C7, bidi_nsm},
    {0x0590, 0x05FF, bidi_r},
    // Arabic, Syriac, Thaana
    {0x0600, 0x0605, bidi_an},
    {0x0606, 0x0607, bidi_on},
    {0x0609, 0x060A, bidi_et},
    {0x060C, 0x060C, bidi_cs},
    {0x060E, 0x060F, bidi_on},
    {0x0610, 0x061A, bidi_nsm},
    {0x064B, 0x065F, bidi_nsm},
    {0x0660, 0x0669, bidi_an},
    {0x066A, 0x066A, bidi_et},
    {0x066B, 0x066C, bidi_an},
    {0x0670, 0x0670, bidi_nsm},
    {0x06D6, 0x06DC, bidi_nsm},
    {0x06DD, 0x06DD, bidi_an},
    {0x06DE, 0x06DE, bidi_on},
    {0x06DF, 0x06E4, bidi_nsm},
    {0x06E7, 0x06E8, bidi_nsm},
    {0x06E9, 0x06E9, bidi_on},
    {0x06EA, 0x06ED, bidi_nsm},
    {0x06F0, 0x06F9, bidi_en},
    {0x0711, 0x0711, bidi_nsm},
    {0x0730, 0x074A, bidi_nsm},
    {0x07A6, 0x07B0, bidi_nsm},
    {0x0600, 0x07BF, bidi_al},
    // NKo, Samaritan, Mandaic
    {0x07EB, 0x07F3, bidi_nsm},
    {0x07F6, 0x07F9, bidi_on},
    {0x07FD, 0x07FD, bidi_nsm},
    {0x07FE, 0x07FF, bidi_et},
    {0x0816, 0x0819, bidi_nsm},
    {0x081B, 0x0823, bidi_nsm},
    {0x0825, 0x0827, bidi_nsm},
    {0x0829, 0x082D, bidi_nsm},
    {0x0859, 0x085B, bidi_nsm},
    {0x07C0, 0x085F, bidi_r},
    // Syriac Supplement, Arabic Extended
    {0x0890, 0x0891, bidi_an},
    {0x0898, 0x089F, bidi_nsm},
    {0x08CA, 0x08E1, bidi_nsm},
    {0x08E2, 0x08E2, bidi_an},
    {0x08E3, 0x08FF, bidi_nsm},
    {0x0860, 0x08FF, bidi_al},
    // spaces and General Punctuation
    {0x1680, 0x1680, bidi_ws},
    {0x2000, 0x200A, bidi_ws},
    {0x200B, 0x200D, bidi_bn},
    {0x200F, 0x200F, bidi_r},
    {0x2010, 0x2027, bidi_on},
    {0x2028, 0x2028, bidi_ws},
    {0x2029, 0x2029, bidi_b},
    {0x202A, 0x202E, bidi_bn},
    {0x202F, 0x202F, bidi_cs},
    {0x2030, 0x2034, bidi_et},
    {0x2035, 0x2043, bidi_on},
    {0x2044, 0x2044, bidi_cs},
    {0x2045, 0x205E, bidi_on},
    {0x205F, 0x205F, bidi_ws},
    {0x2060, 0x206F, bidi_bn},
    {0x2070, 0x2070, bidi_en},
    {0x2074, 0x2079, bidi_en},
    {0x207A, 0x207B, bidi_es},
    {0x207C, 0x207E, bidi_on},
    {0x2080, 0x2089, bidi_en},
    {0x208A, 0x208B, bidi_es},
    {0x208C, 0x208E, bidi_on},
    {0x20A0, 0x20CF, bidi_et},
    {0x20D0, 0x20F0, bidi_nsm},
    // symbols, arrows, maths, boxes, dingbats
    {0x2100, 0x2101, bidi_on},
    {0x2103, 0x2106, bidi_on},
    {0x2108, 0x2109, bidi_on},
    {0x2114, 0x2114, bidi_on},
    {0x2116, 0x2118, bidi_on},
    {0x211E, 0x2123, bidi_on},
    {0x2125, 0x2125, bidi_on},
    {0x2127, 0x2127, bidi_on},
    {0x2129, 0x2129, bidi_on},
    {0x212E, 0x212E, bidi_et},
    {0x213A, 0x213B, bidi_on},
    {0x2140, 0x2144, bidi_on},
    {0x214A, 0x214D, bidi_on},
    {0x2150, 0x215F, bidi_on},
    {0x2189, 0x218B, bidi_on},
    {0x2190, 0x2211, bidi_on},
    {0x2212, 0x2212, bidi_es},
    {0x2213, 0x2213, bidi_et},
    {0x2214, 0x2335, bidi_on},
    {0x237B, 0x2394, bidi_on},
    {0x2396, 0x2487, bidi_on},
    {0x2488, 0x249B, bidi_en},
    {0x24EA, 0x26AB, bidi_on},
    {0x26AD, 0x27FF, bidi_on},
    {0x2900, 0x2B73, bidi_on},
    {0x2E00, 0x2E5D, bidi_on},
    {0x3000, 0x3000, bidi_ws},
    {0x3001, 0x3004, bidi_on},
    {0x3008, 0x3020, bidi_on},
    {0x3030, 0x3030, bidi_on},
    {0x303D, 0x303F, bidi_on},
    // Hebrew and Arabic presentation forms
    {0xFB1E, 0xFB1E, bidi_nsm},
    {0xFB29, 0xFB29, bidi_es},
    {0xFB1D, 0xFB4F, bidi_r},
    {0xFD3E, 0xFD3F, bidi_on},
    {0xFDFD, 0xFDFF, bidi_on},
    {0xFB50, 0xFDFF, bidi_al},
    {0xFE00, 0xFE0F, bidi_nsm},
    {0xFE10, 0xFE19, bidi_on},
    {0xFE20, 0xFE2F, bidi_nsm},
    {0xFE30, 0xFE4F, bidi_on},
    {0xFE50, 0xFE50, bidi_cs},
    {0xFE51, 0xFE51, bidi_on},
    {0xFE52, 0xFE52, bidi_cs},
    {0xFE54, 0xFE54, bidi_on},
    {0xFE55, 0xFE55, bidi_cs},
    {0xFE56, 0xFE5E, bidi_on},
    {0xFE5F, 0xFE5F, bidi_et},
    {0xFE60, 0xFE61, bidi_on},
    {0xFE62, 0xFE63, bidi_es},
    {0xFE64, 0xFE66, bidi_on},
    {0xFE68, 0xFE68, bidi_on},
    {0xFE69, 0xFE6A, bidi_et},
    {0xFE6B, 0xFE6B, bidi_on},
    {0xFE70, 0xFEFE, bidi_al},
    {0xFEFF, 0xFEFF, bidi_bn},
    // fullwidth forms
    {0xFF01, 0xFF02, bidi_on},
    {0xFF03, 0xFF05, bidi_et},
    {0xFF06, 0xFF0A, bidi_on},
    {0xFF0B, 0xFF0B, bidi_es},
    {0xFF0C, 0xFF0C, bidi_cs},
    {0xFF0D, 0xFF0D, bidi_es},
    {0xFF0E, 0xFF0F, bidi_cs},
    {0xFF10, 0xFF19, bidi_en},
    {0xFF1A, 0xFF1A, bidi_cs},
    {0xFF1B, 0xFF20, bidi_on},
    {0xFF3B, 0xFF40, bidi_on},
    {0xFF5B, 0xFF65, bidi_on},
    {0xFFE0, 0xFFE1, bidi_et},
    {0xFFE2, 0xFFE4, bidi_on},
    {0xFFE5, 0xFFE6, bidi_et},
    {0xFFE8, 0xFFEE, bidi_on},
    {0xFFF9, 0xFFFD, bidi_on},
    // the right-to-left scripts past the first plane
    {0x10D24, 0x10D27, bidi_nsm},
    {0x10D30, 0x10D39, bidi_an},
    {0x10D00, 0x10D3F, bidi_al},
    {0x10E60, 0x10E7E, bidi_an},
    {0x10EC0, 0x10EFF, bidi_al},
    {0x10F46, 0x10F50, bidi_nsm},
    {0x10F30, 0x10F6F, bidi_al},
    {0x10800, 0x10FFF, bidi_r},
    {0x1E8D0, 0x1E8D6, bidi_nsm},
    {0x1E944, 0x1E94A, bidi_nsm},
    {0x1EC70, 0x1ECBF, bidi_al},
    {0x1ED00, 0x1ED4F, bidi_al},
    {0x1EEF0, 0x1EEF1, bidi_on},
    {0x1EE00, 0x1EEFF, bidi_al},
    {0x1E800, 0x1EFFF, bidi_r},
    // enclosed numbers, emoji and pictographs
    {0x1F100, 0x1F10A, bidi_en},
    {0x1F10B, 0x1F10F, bidi_on},
    {0x1F12F, 0x1F12F, bidi_on},
    {0x1F16A, 0x1F16F, bidi_on},
    {0x1F1AD, 0x1F1AD, bidi_on},
    {0x1F260, 0x1F265, bidi_on},
    {0x1F300, 0x1FAFF, bidi_on},
};

static enum bidi_class bidi_class_of(uint32_t c) {
    for (size_t i = 0; i < sizeof bidi_ranges / sizeof bidi_ranges[0]; i++) {
        if (c >= bidi_ranges[i].lo && c <= bidi_ranges[i].hi) return bidi_ranges[i].cls;
    }
    return bidi_l;
}

// One code point of the text: where its bytes are, its class as the table gives it and as the
// rules resolve it, and its level.
struct bidi_char {
    size_t at;
    uint8_t size;
    uint32_t code;
    enum bidi_class orig, cls;
    uint8_t level;
};

// A strong direction, as the neutral and bracket rules read a resolved class: L, or R for R, EN and
// AN; bidi_on for none.
static enum bidi_class bidi_strong(enum bidi_class c) {
    if (c == bidi_l) return bidi_l;
    if (c == bidi_r || c == bidi_en || c == bidi_an) return bidi_r;
    return bidi_on;
}

static bool bidi_is_neutral(enum bidi_class c) {
    return c == bidi_b || c == bidi_s || c == bidi_ws || c == bidi_on;
}

// The closing bracket an opening one pairs with, or 0.
static uint32_t bidi_closer_of(uint32_t c) {
    switch (c) {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    default: return 0;
    }
}

static bool bidi_is_closer(uint32_t c) {
    return c == ')' || c == ']' || c == '}';
}

struct bidi_pair {
    size_t open, close;
};

// BD16's stack holds at most 63 openers.
#define BIDI_BRACKET_DEPTH ((size_t)63)

// N0: the bracket pairs of the sequence (the indexes in seq) take the direction of what they hold,
// or of what comes before them.
static void bidi_brackets(struct bidi_char *chars, const size_t *seq, size_t m, enum bidi_class sos,
                          enum bidi_class e, struct allocator *a) {
    struct {
        uint32_t closer;
        size_t pos;
    } stack[BIDI_BRACKET_DEPTH];
    size_t depth = 0;
    struct bidi_pair *pairs = m > 0 ? ALLOC(a, struct bidi_pair, m) : nullptr;
    size_t pair_count = 0;
    for (size_t i = 0; i < m; i++) {
        struct bidi_char *ch = &chars[seq[i]];
        if (ch->cls != bidi_on) continue;
        uint32_t closer = bidi_closer_of(ch->code);
        if (closer != 0) {
            if (depth == BIDI_BRACKET_DEPTH) break;
            stack[depth].closer = closer;
            stack[depth].pos = i;
            depth++;
        } else if (bidi_is_closer(ch->code)) {
            for (size_t k = depth; k > 0; k--) {
                if (stack[k - 1].closer != ch->code) continue;
                // in order of their openers: insert where this one's opener goes
                size_t at = pair_count;
                while (at > 0 && pairs[at - 1].open > stack[k - 1].pos) {
                    pairs[at] = pairs[at - 1];
                    at--;
                }
                pairs[at] = (struct bidi_pair){stack[k - 1].pos, i};
                pair_count++;
                depth = k - 1;
                break;
            }
        }
    }
    for (size_t p = 0; p < pair_count; p++) {
        size_t open = pairs[p].open, close = pairs[p].close;
        bool found_e = false, found_other = false;
        for (size_t j = open + 1; j < close; j++) {
            enum bidi_class s = bidi_strong(chars[seq[j]].cls);
            if (s == e) found_e = true;
            else if (s != bidi_on) found_other = true;
        }
        enum bidi_class set;
        if (found_e) {
            set = e;
        } else if (found_other) {
            enum bidi_class before = sos;
            for (size_t j = open; j > 0; j--) {
                enum bidi_class s = bidi_strong(chars[seq[j - 1]].cls);
                if (s != bidi_on) {
                    before = s;
                    break;
                }
            }
            set = before != e ? before : e;
        } else {
            continue;
        }
        const size_t ends[2] = {open, close};
        for (size_t k = 0; k < 2; k++) {
            chars[seq[ends[k]]].cls = set;
            for (size_t j = ends[k] + 1; j < m && chars[seq[j]].orig == bidi_nsm; j++) chars[seq[j]].cls = set;
        }
    }
    if (pairs != nullptr) ALLOC_DROP(a, pairs, m);
}

// The weak (W1 to W7) and neutral (N0 to N2) rules over the sequence: the text less its boundary
// neutrals, at the paragraph's level, from sos to eos.
static void bidi_resolve(struct bidi_char *chars, const size_t *seq, size_t m, enum bidi_class sos,
                         struct allocator *a) {
    enum bidi_class e = sos;
    // W1: a mark takes the class of what it marks
    for (size_t i = 0; i < m; i++) {
        struct bidi_char *ch = &chars[seq[i]];
        if (ch->cls == bidi_nsm) ch->cls = i == 0 ? sos : chars[seq[i - 1]].cls;
    }
    // W2: a European number after Arabic letters is an Arabic one; W3: Arabic letters are R
    enum bidi_class last = sos;
    for (size_t i = 0; i < m; i++) {
        struct bidi_char *ch = &chars[seq[i]];
        if (ch->cls == bidi_l || ch->cls == bidi_r || ch->cls == bidi_al) last = ch->cls;
        else if (ch->cls == bidi_en && last == bidi_al) ch->cls = bidi_an;
    }
    for (size_t i = 0; i < m; i++) {
        if (chars[seq[i]].cls == bidi_al) chars[seq[i]].cls = bidi_r;
    }
    // W4: one separator between two numbers of a kind
    for (size_t i = 1; i + 1 < m; i++) {
        enum bidi_class prev = chars[seq[i - 1]].cls, next = chars[seq[i + 1]].cls;
        struct bidi_char *ch = &chars[seq[i]];
        if (ch->cls == bidi_es && prev == bidi_en && next == bidi_en) ch->cls = bidi_en;
        else if (ch->cls == bidi_cs && prev == next && (prev == bidi_en || prev == bidi_an)) ch->cls = prev;
    }
    // W5: terminators beside a European number
    for (size_t i = 0; i < m;) {
        if (chars[seq[i]].cls != bidi_et) {
            i++;
            continue;
        }
        size_t end = i;
        while (end < m && chars[seq[end]].cls == bidi_et) end++;
        bool beside = (i > 0 && chars[seq[i - 1]].cls == bidi_en) || (end < m && chars[seq[end]].cls == bidi_en);
        if (beside) {
            for (size_t j = i; j < end; j++) chars[seq[j]].cls = bidi_en;
        }
        i = end;
    }
    // W6: the separators and terminators left are neutral; W7: a European number after L is L
    last = sos;
    for (size_t i = 0; i < m; i++) {
        struct bidi_char *ch = &chars[seq[i]];
        if (ch->cls == bidi_es || ch->cls == bidi_et || ch->cls == bidi_cs) ch->cls = bidi_on;
        if (ch->cls == bidi_l || ch->cls == bidi_r) last = ch->cls;
        else if (ch->cls == bidi_en && last == bidi_l) ch->cls = bidi_l;
    }
    bidi_brackets(chars, seq, m, sos, e, a);
    // N1, N2: a run of neutrals between two of one direction takes it, else the paragraph's
    for (size_t i = 0; i < m;) {
        if (!bidi_is_neutral(chars[seq[i]].cls)) {
            i++;
            continue;
        }
        size_t end = i;
        while (end < m && bidi_is_neutral(chars[seq[end]].cls)) end++;
        enum bidi_class before = i == 0 ? sos : bidi_strong(chars[seq[i - 1]].cls);
        enum bidi_class after = end == m ? sos : bidi_strong(chars[seq[end]].cls);
        enum bidi_class set = before == after ? before : e;
        for (size_t j = i; j < end; j++) chars[seq[j]].cls = set;
        i = end;
    }
}

void spt_bidi(struct buf *out, str s) {
    struct allocator *a = out->a;
    size_t n = 0;
    bool rtl = false;
    for (size_t at = 0; at < s.len; n++) {
        size_t size = 0;
        enum bidi_class c = bidi_class_of(spt_utf8_first(str_slice(s, at, s.len - at), &size));
        rtl = rtl || c == bidi_r || c == bidi_al;
        at += size;
    }
    // with no right-to-left letter, no level is odd: the text is shown as it is
    if (!rtl) {
        buf_put(out, s);
        return;
    }
    struct bidi_char *chars = ALLOC(a, struct bidi_char, n);
    size_t *seq = ALLOC(a, size_t, n);
    size_t m = 0;
    uint8_t para = 0;
    bool para_found = false;
    for (size_t i = 0, at = 0; i < n; i++) {
        size_t size = 0;
        uint32_t code = spt_utf8_first(str_slice(s, at, s.len - at), &size);
        enum bidi_class c = bidi_class_of(code);
        chars[i] = (struct bidi_char){.at = at, .size = (uint8_t)size, .code = code, .orig = c, .cls = c};
        at += size;
        // P2, P3: the first strong letter sets the paragraph's direction
        if (!para_found && (c == bidi_l || c == bidi_r || c == bidi_al)) {
            para = c == bidi_l ? 0 : 1;
            para_found = true;
        }
        // X9: boundary neutrals are left out of the rules
        if (c != bidi_bn) seq[m++] = i;
    }
    enum bidi_class sos = para % 2 == 0 ? bidi_l : bidi_r;
    bidi_resolve(chars, seq, m, sos, a);
    // I1, I2: the levels from the resolved classes; a boundary neutral takes the level before it
    uint8_t level = para;
    for (size_t i = 0; i < n; i++) {
        struct bidi_char *ch = &chars[i];
        if (ch->orig != bidi_bn) {
            level = para;
            if (para % 2 == 0) {
                if (ch->cls == bidi_r) level = (uint8_t)(para + 1);
                else if (ch->cls == bidi_an || ch->cls == bidi_en) level = (uint8_t)(para + 2);
            } else if (ch->cls == bidi_l || ch->cls == bidi_an || ch->cls == bidi_en) {
                level = (uint8_t)(para + 1);
            }
        }
        ch->level = level;
    }
    // L1: separators, and the whitespace before them or at the line's end, at the paragraph's level
    bool trailing = true;
    for (size_t i = n; i > 0; i--) {
        struct bidi_char *ch = &chars[i - 1];
        if (ch->orig == bidi_s || ch->orig == bidi_b) {
            ch->level = para;
            trailing = true;
        } else if (ch->orig == bidi_ws || ch->orig == bidi_bn) {
            if (trailing) ch->level = para;
        } else {
            trailing = false;
        }
    }
    // L2: from the highest level down to the lowest odd one, each run at that level or higher is
    // reversed; seq becomes the visual order
    uint8_t highest = 0, lowest_odd = UINT8_MAX;
    for (size_t i = 0; i < n; i++) {
        seq[i] = i;
        if (chars[i].level > highest) highest = chars[i].level;
        if (chars[i].level % 2 == 1 && chars[i].level < lowest_odd) lowest_odd = chars[i].level;
    }
    for (unsigned lv = highest; lowest_odd != UINT8_MAX && lv >= lowest_odd; lv--) {
        for (size_t i = 0; i < n;) {
            if (chars[seq[i]].level < lv) {
                i++;
                continue;
            }
            size_t end = i;
            while (end < n && chars[seq[end]].level >= lv) end++;
            for (size_t x = i, y = end - 1; x < y; x++, y--) {
                size_t t = seq[x];
                seq[x] = seq[y];
                seq[y] = t;
            }
            i = end;
        }
    }
    for (size_t i = 0; i < n; i++) buf_put(out, str_slice(s, chars[seq[i]].at, chars[seq[i]].size));
    ALLOC_DROP(a, seq, n);
    ALLOC_DROP(a, chars, n);
}

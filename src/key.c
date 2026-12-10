// Keys and key sequences (key.rs).
#include "key.h"

uint32_t spt_utf8_first(str s, size_t *size) {
    if (s.len == 0) {
        *size = 0;
        return 0;
    }
    uint8_t b0 = (uint8_t)s.ptr[0];
    size_t n = b0 < 0x80 ? 1 : (b0 >> 5) == 0x6 ? 2 : (b0 >> 4) == 0xE ? 3 : (b0 >> 3) == 0x1E ? 4 : 1;
    if (n > s.len) n = 1;
    if (n == 1) {
        *size = 1;
        return b0;
    }
    uint32_t ch = b0 & (0x7Fu >> n);
    for (size_t i = 1; i < n; i++) {
        ch = (ch << 6) | ((uint8_t)s.ptr[i] & 0x3Fu);
    }
    *size = n;
    return ch;
}

void spt_utf8_put(struct buf *out, uint32_t ch) {
    if (ch < 0x80) {
        buf_put_byte(out, (char)ch);
    } else if (ch < 0x800) {
        buf_put_byte(out, (char)(0xC0 | (ch >> 6)));
        buf_put_byte(out, (char)(0x80 | (ch & 0x3F)));
    } else if (ch < 0x10000) {
        buf_put_byte(out, (char)(0xE0 | (ch >> 12)));
        buf_put_byte(out, (char)(0x80 | ((ch >> 6) & 0x3F)));
        buf_put_byte(out, (char)(0x80 | (ch & 0x3F)));
    } else {
        buf_put_byte(out, (char)(0xF0 | (ch >> 18)));
        buf_put_byte(out, (char)(0x80 | ((ch >> 12) & 0x3F)));
        buf_put_byte(out, (char)(0x80 | ((ch >> 6) & 0x3F)));
        buf_put_byte(out, (char)(0x80 | (ch & 0x3F)));
    }
}

// How many code points s holds.
static size_t chars_count(str s) {
    size_t count = 0;
    while (s.len > 0) {
        size_t n;
        (void)spt_utf8_first(s, &n);
        s = str_slice(s, n, s.len - n);
        count++;
    }
    return count;
}

// The named keys, as key.rs spells them.
static const struct {
    const char *name;
    enum tui_key key;
} named_keys[] = {
    {"enter", tui_key_enter},         {"tab", tui_key_tab},       {"backtab", tui_key_back_tab},
    {"backspace", tui_key_backspace}, {"esc", tui_key_esc},       {"left", tui_key_left},
    {"right", tui_key_right},         {"up", tui_key_up},         {"down", tui_key_down},
    {"insert", tui_key_insert},       {"delete", tui_key_delete}, {"home", tui_key_home},
    {"end", tui_key_end},             {"page_up", tui_key_page_up}, {"page_down", tui_key_page_down},
};

static bool parse_key_code(str s, struct tui_key_code *out) {
    if (str_eq(s, STR("space"))) {
        *out = tui_char(' ');
        return true;
    }
    for (size_t i = 0; i < sizeof named_keys / sizeof named_keys[0]; i++) {
        if (str_eq(s, str_from(named_keys[i].name))) {
            *out = tui_key_code(named_keys[i].key);
            return true;
        }
    }
    // f1 to f12
    if (s.len >= 2 && s.len <= 3 && s.ptr[0] == 'f') {
        unsigned n = 0;
        bool digits = true;
        for (size_t i = 1; i < s.len; i++) {
            if (s.ptr[i] < '0' || s.ptr[i] > '9') digits = false;
            n = (n * 10) + (unsigned)(s.ptr[i] - '0');
        }
        bool canonical = s.ptr[1] != '0';
        if (digits && canonical && n >= 1 && n <= 12) {
            *out = tui_fkey((uint8_t)n);
            return true;
        }
    }
    if (chars_count(s) != 1) return false;
    size_t n;
    uint32_t ch = spt_utf8_first(s, &n);
    if (ch == ' ') return false;
    *out = tui_char(ch);
    return true;
}

bool spt_key_parse(str s, struct spt_key *out) {
    // M-<key> for alt-<key> and C-<key> for ctrl-<key>, when a third character follows
    if (chars_count(s) > 2 && s.ptr[1] == '-' && s.ptr[2] != ' ') {
        enum spt_key_mod mod;
        if (s.ptr[0] == 'C') {
            mod = spt_key_ctrl;
        } else if (s.ptr[0] == 'M') {
            mod = spt_key_alt;
        } else {
            return false;
        }
        out->mod = mod;
        return parse_key_code(str_slice(s, 2, s.len - 2), &out->code);
    }
    out->mod = spt_key_plain;
    return parse_key_code(s, &out->code);
}

bool spt_key_eq(struct spt_key a, struct spt_key b) {
    if (a.mod != b.mod) return false;
    if (a.mod == spt_key_unknown) return true;
    return tui_key_code_eq(a.code, b.code);
}

// A key code's name; false for one the keymap can't name.
static bool write_key_code(struct buf *out, struct tui_key_code code) {
    switch (code.key) {
    case tui_key_char:
        if (code.ch == ' ') {
            buf_put(out, STR("space"));
        } else {
            spt_utf8_put(out, code.ch);
        }
        return true;
    case tui_key_f:
        if (code.number < 1 || code.number > 12) return false;
        buf_format(out, "f%u", (unsigned)code.number);
        return true;
    case tui_key_backspace:
    case tui_key_enter:
    case tui_key_left:
    case tui_key_right:
    case tui_key_up:
    case tui_key_down:
    case tui_key_home:
    case tui_key_end:
    case tui_key_page_up:
    case tui_key_page_down:
    case tui_key_tab:
    case tui_key_back_tab:
    case tui_key_delete:
    case tui_key_insert:
    case tui_key_esc:
        for (size_t i = 0; i < sizeof named_keys / sizeof named_keys[0]; i++) {
            if (named_keys[i].key == code.key) {
                buf_put(out, str_from(named_keys[i].name));
                return true;
            }
        }
        return false;
    case tui_key_null:
    case tui_key_caps_lock:
    case tui_key_scroll_lock:
    case tui_key_num_lock:
    case tui_key_print_screen:
    case tui_key_pause:
    case tui_key_menu:
    case tui_key_keypad_begin:
    case tui_key_media:
    case tui_key_modifier:
        return false;
    }
    return false;
}

void spt_key_write(struct buf *out, struct spt_key key) {
    size_t mark = out->len;
    switch (key.mod) {
    case spt_key_ctrl:
        buf_put(out, STR("C-"));
        break;
    case spt_key_alt:
        buf_put(out, STR("M-"));
        break;
    case spt_key_plain:
        break;
    case spt_key_unknown:
        buf_put(out, STR("unknown key"));
        return;
    }
    if (!write_key_code(out, key.code)) {
        // key.rs panics on a key it can't name; here it is shown as unknown
        out->len = mark;
        buf_put(out, STR("unknown key"));
    }
}

struct spt_key spt_key_from_event(struct tui_key_event event) {
    // with Shift, the code is already the shifted key
    tui_key_modifiers mods = event.modifiers & ~TUI_KEY_SHIFT;
    struct spt_key key = {.code = event.code};
    if (mods == 0) {
        key.mod = spt_key_plain;
    } else if (mods == TUI_KEY_ALT) {
        key.mod = spt_key_alt;
    } else if (mods == TUI_KEY_CONTROL) {
        key.mod = spt_key_ctrl;
    } else {
        key.mod = spt_key_unknown;
    }
    return key;
}

bool spt_key_sequence_parse(str s, struct spt_key_sequence *out) {
    out->len = 0;
    for (;;) {
        size_t space = str_find(s, STR(" "));
        str word = space < s.len ? str_slice(s, 0, space) : s;
        struct spt_key key;
        if (!spt_key_parse(word, &key) || !spt_key_sequence_push(out, key)) return false;
        if (space >= s.len) return true;
        s = str_slice(s, space + 1, s.len - space - 1);
    }
}

bool spt_key_sequence_push(struct spt_key_sequence *seq, struct spt_key key) {
    if (seq->len >= SPT_KEYS_MAX) return false;
    seq->keys[seq->len++] = key;
    return true;
}

bool spt_key_sequence_eq(const struct spt_key_sequence *a, const struct spt_key_sequence *b) {
    return a->len == b->len && spt_key_sequence_is_prefix(a, b);
}

bool spt_key_sequence_is_prefix(const struct spt_key_sequence *a, const struct spt_key_sequence *b) {
    if (a->len > b->len) return false;
    for (size_t i = 0; i < a->len; i++) {
        if (!spt_key_eq(a->keys[i], b->keys[i])) return false;
    }
    return true;
}

void spt_key_sequence_write(struct buf *out, const struct spt_key_sequence *seq) {
    for (size_t i = 0; i < seq->len; i++) {
        if (i > 0) buf_put_byte(out, ' ');
        spt_key_write(out, seq->keys[i]);
    }
}

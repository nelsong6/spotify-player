// Keys and key sequences as key.rs names them (it had no tests; these check its rules).
#include "../src/key.h"

#include "check.h"

static bool names(const char *name, const char *expected) {
    struct spt_key key;
    if (!spt_key_parse(str_from(name), &key)) return false;
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_key_write(&out, key);
    bool same = str_eq(buf_str(&out), str_from(expected));
    buf_drop(&out);
    return same;
}

static bool refused(const char *name) {
    struct spt_key key;
    return !spt_key_parse(str_from(name), &key);
}

static struct spt_key_sequence seq(const char *s) {
    struct spt_key_sequence out;
    CHECK(spt_key_sequence_parse(str_from(s), &out));
    return out;
}

int main(void) {
    // named keys, characters and modifiers, written back as they were named
    const char *const round[] = {"enter", "space", "tab",   "backtab", "backspace", "esc",    "left",
                                 "right", "up",    "down",  "insert",  "delete",    "home",   "end",
                                 "page_up", "page_down", "f1", "f12", "a", "Z", "?", "é", "C-r", "M-x",
                                 "C-space", "M-enter", "C-f5", "-", "C-"};
    for (size_t i = 0; i < sizeof round / sizeof round[0] - 1; i++) CHECK(names(round[i], round[i]));
    // "C-" is two characters: the key is a character, which two aren't
    CHECK(refused("C-"));
    CHECK(refused(""));
    CHECK(refused(" "));
    CHECK(refused("ab"));
    CHECK(refused("f13"));
    CHECK(refused("f0"));
    CHECK(refused("f01"));
    CHECK(refused("X-a"));
    CHECK(refused("C-ab"));
    // a space after the dash is no modifier, and three characters are no key
    CHECK(refused("C- "));
    // a multi-byte first character is never a modifier
    CHECK(refused("é-a"));

    struct spt_key ctrl_r, plain_r;
    CHECK(spt_key_parse(STR("C-r"), &ctrl_r));
    CHECK(spt_key_parse(STR("r"), &plain_r));
    CHECK(!spt_key_eq(ctrl_r, plain_r));

    // Shift is in the character; Ctrl with Alt is a key the keymap can't name
    struct tui_key_event ev = {.code = tui_char('R'), .modifiers = TUI_KEY_SHIFT};
    struct spt_key k = spt_key_from_event(ev);
    struct spt_key big_r;
    CHECK(spt_key_parse(STR("R"), &big_r));
    CHECK(spt_key_eq(k, big_r));
    ev.modifiers = TUI_KEY_CONTROL | TUI_KEY_SHIFT;
    ev.code = tui_char('r');
    CHECK(spt_key_eq(spt_key_from_event(ev), ctrl_r));
    ev.modifiers = TUI_KEY_CONTROL | TUI_KEY_ALT;
    k = spt_key_from_event(ev);
    CHECK(k.mod == spt_key_unknown);
    struct buf out;
    buf_init(&out, alloc_heap());
    spt_key_write(&out, k);
    CHECK(str_eq(buf_str(&out), STR("unknown key")));
    buf_clear(&out);

    // sequences: split on single spaces, prefixes
    struct spt_key_sequence gg = seq("g g"), g = seq("g"), slr = seq("s l r");
    CHECK(gg.len == 2 && slr.len == 3);
    CHECK(spt_key_sequence_is_prefix(&g, &gg));
    CHECK(spt_key_sequence_is_prefix(&gg, &gg));
    CHECK(!spt_key_sequence_is_prefix(&gg, &g));
    CHECK(!spt_key_sequence_eq(&g, &gg));
    spt_key_sequence_write(&out, &slr);
    CHECK(str_eq(buf_str(&out), STR("s l r")));
    struct spt_key_sequence bad;
    CHECK(!spt_key_sequence_parse(STR("g  g"), &bad));
    CHECK(!spt_key_sequence_parse(STR(""), &bad));
    CHECK(!spt_key_sequence_parse(STR("g q?"), &bad));
    buf_drop(&out);
    return check_end("key_test");
}

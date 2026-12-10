// Keys and key sequences (key.rs): what a person presses, as the keymap names it ("C-x", "M-enter",
// "g g").
#ifndef SPT_KEY_H
#define SPT_KEY_H

#include "base.h"
#include "tui_event.h"

// A key with the modifier it was pressed with. Shift is part of the key itself (a capital letter).
enum spt_key_mod : uint8_t {
    spt_key_plain,
    spt_key_ctrl,
    spt_key_alt,
    spt_key_unknown, // a key pressed with a combination of modifiers the keymap can't name
};

struct spt_key {
    enum spt_key_mod mod;
    struct tui_key_code code;
};

// The longest key sequence: a keymap names sequences of a few keys, and the keys pressed so far are
// cleared as soon as no sequence starts with them.
#define SPT_KEYS_MAX 8

struct spt_key_sequence {
    uint8_t len;
    struct spt_key keys[SPT_KEYS_MAX];
};

bool spt_key_eq(struct spt_key a, struct spt_key b);
// A key from its name ("enter", "C-space", "M-x", "f5", "é"); false when it names none.
bool spt_key_parse(str s, struct spt_key *out);
// A key's name, appended to out; "unknown key" for spt_key_unknown.
void spt_key_write(struct buf *out, struct spt_key key);
// The key a terminal reported, as the keymap names it.
struct spt_key spt_key_from_event(struct tui_key_event event);

// A sequence from its keys' names separated by single spaces; false when any key names none.
bool spt_key_sequence_parse(str s, struct spt_key_sequence *out);
bool spt_key_sequence_eq(const struct spt_key_sequence *a, const struct spt_key_sequence *b);
// Whether a starts b (a sequence starts itself).
bool spt_key_sequence_is_prefix(const struct spt_key_sequence *a, const struct spt_key_sequence *b);
// The keys' names separated by spaces, appended to out.
void spt_key_sequence_write(struct buf *out, const struct spt_key_sequence *seq);
// Adds a key at the end; false when the sequence is full.
bool spt_key_sequence_push(struct spt_key_sequence *seq, struct spt_key key);

// UTF-8, for names and text known to be valid (config strings, keys): the code point at the front of
// s and how many bytes it takes (one, for a byte that starts none). An empty s gives zero.
uint32_t spt_utf8_first(str s, size_t *size);
// A code point as UTF-8, appended to out.
void spt_utf8_put(struct buf *out, uint32_t ch);

#endif

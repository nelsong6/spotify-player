// Small helpers the pages share (utils.rs).
#ifndef SPT_UTILS_H
#define SPT_UTILS_H

#include "base.h"

// "{minutes}:{seconds:02}" of a duration in milliseconds, whole seconds toward zero.
void spt_format_duration(struct buf *out, int64_t ms);

// A URI as rspotify takes it: "spotify:user:<user>:<type>:<id>" (five parts) becomes
// "spotify:<type>:<id>"; any other is itself. Appended to out.
void spt_parse_uri(struct buf *out, str uri);

// filtered_items_from_query for one item: whether the item's text, in lower case, holds every
// word of the query (split on spaces, which are lower-cased by the caller first). An empty query
// holds everything.
bool spt_query_matches(str lowercase_query, str text);

// s in lower case as Rust's to_lowercase has it, appended to out.
void spt_lowercase(struct buf *out, str s);

// to_bidi_string: s as a terminal shows it, reordered by the Unicode Bidirectional Algorithm when it
// holds right-to-left letters (bidi.c says what it leaves out), else s itself. Appended to out.
void spt_bidi(struct buf *out, str s);
// A line in the app's log (tracing's info!, warn! and error!).
enum spt_log_level : uint8_t { spt_log_info, spt_log_warn, spt_log_error };
[[gnu::format(printf, 2, 3)]] void spt_log(enum spt_log_level level, const char *format, ...);

#endif

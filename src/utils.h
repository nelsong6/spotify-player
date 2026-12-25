// Small helpers the pages share (utils.rs).
#ifndef SPT_UTILS_H
#define SPT_UTILS_H

#include "base.h"
#include "platform/text.h"
#include "platform/thread.h"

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

// A stable sort (the Rust's sort_by): count items of size bytes each, by compare (below, at or
// above zero) with ctx. The spare array it merges through comes from a.
void spt_stable_sort(void *items, size_t count, size_t size, int (*compare)(const void *, const void *, void *),
                     void *ctx, struct allocator *a);

// to_bidi_string: s as a terminal shows it, reordered by the Unicode Bidirectional Algorithm when it
// holds right-to-left letters (bidi.c says what it leaves out), else s itself. Appended to out.
void spt_bidi(struct buf *out, str s);
// In an error of the session's: it ended here before Spotify was asked, or once Spotify had refused it for now. Nothing of
// the request is done.
#define SPT_STOPPED_HERE "the session stopped here"

// A line in the app's log (tracing's info!, warn! and error!), which is where the world has every
// app's (kb world-owns-every-log: %LOCALAPPDATA%\spotify-player\spotify-player.log), whichever part of
// spt says it. Its lines are kept for good: a song's, playlist's or device's name may be in one, never
// what the clipboard held or a token. What looks like a credential is masked (logline_redact).
enum spt_log_level : uint8_t { spt_log_info, spt_log_warn, spt_log_error };
[[gnu::format(printf, 2, 3)]] void spt_log(enum spt_log_level level, const char *format, ...);

// The lines the logs page shows (log_layer.rs's BufferLayer): the newest max lines spt_log wrote
// while they were kept, as "HH:MM:SS LEVEL spotify_player: message" in local time.
struct spt_log_lines {
    struct platform_mutex lock;
    struct allocator *a;
    struct buf *lines; // a ring of max lines, the oldest at start
    size_t max, start, len;
    bool copied; // since the last line: the window, which may show them, is told of the next (drawn.h)
};
void spt_log_lines_init(struct spt_log_lines *l, size_t max, struct allocator *a);
void spt_log_lines_drop(struct spt_log_lines *l);
// Where spt_log keeps its lines from now on, or nullptr for nowhere (before l is dropped).
void spt_log_keep(struct spt_log_lines *l);
// The lines kept, oldest first, pushed onto out.
void spt_log_lines_copy(struct spt_log_lines *l, struct platform_buf_list *out);

// The tries to reach the music session on the cluster while it is away, of its screen's link and of its sound's.
struct spt_tries {
    uint64_t there_ms; // when it was last there, or the link began
    struct buf said;   // the last reason logged: the same one at every try is said once
};
void spt_tries_init(struct spt_tries *t, struct allocator *a);
void spt_tries_drop(struct spt_tries *t);
// It was there until now.
void spt_tries_worked(struct spt_tries *t);
// Whether why is another reason than the last, and so to be logged.
bool spt_tries_new(struct spt_tries *t, str why);
// How long to wait before the next: 2 s, as a session that starts again is back within seconds, and 15 s once it has
// been away for a minute.
uint64_t spt_tries_pause(const struct spt_tries *t);

#endif

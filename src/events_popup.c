// The popups' keys (event/popup.rs) and the command palette (event/palette.rs) come in chunk 7b of
// ORD-593. Until then a popup takes no keys of its own: the global commands still close it.
#include "events_internal.h"

enum status spt_event_popup_keys(struct spt_event *c, const struct spt_key_sequence *seq, bool *handled,
                                 struct error *err) {
    (void)c;
    (void)seq;
    (void)err;
    *handled = false;
    return status_ok;
}

void spt_event_open_palette(struct spt_event *c) {
    (void)c;
}

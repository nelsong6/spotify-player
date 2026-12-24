// The shared screen's wire (screen/mod.rs).
#include "screen_wire.h"

DECL_DESCRIBE(spt_pc, SPT_PC_FIELDS);
DECL_DESCRIBE(spt_session_playback, SPT_SESSION_PLAYBACK_FIELDS);
DECL_DESCRIBE(spt_from_session, SPT_FROM_SESSION_FIELDS);
DECL_DESCRIBE(spt_to_session_take_of, SPT_TO_SESSION_TAKE_FIELDS);
DECL_DESCRIBE(spt_to_session_screen_of, SPT_TO_SESSION_SCREEN_FIELDS);
DECL_DESCRIBE(spt_to_session, SPT_TO_SESSION_FIELDS);

// ToSession is snake_case and externally tagged: {"take":{"pc":...}}, {"screen":{...}}, "follow".
void spt_to_session_take(struct buf *out, str pc) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("take"));
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("pc"));
    decl_json_string(&w, pc);
    decl_json_object_end(&w);
    decl_json_object_end(&w);
    buf_put_byte(out, '\n');
}

void spt_to_session_screen(struct buf *out, str pc, str screen_json) {
    struct decl_json_writer w;
    decl_json_writer_init(&w, out, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("screen"));
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("pc"));
    decl_json_string(&w, pc);
    decl_json_key(&w, STR("screen"));
    decl_json_raw(&w, screen_json);
    decl_json_object_end(&w);
    decl_json_object_end(&w);
    buf_put_byte(out, '\n');
}

void spt_to_session_follow(struct buf *out) {
    buf_put(out, STR("\"follow\"\n"));
}

// The play history and the last session, spotify-player's database: its records and the named calls every PC asks it by,
// read by the language's database generator (lang_gen_database) into out/gen/.../history/: types.h both halves know,
// calls.h the asker's (src/asks.c), records.h the backend's (src/backend.c).
#include "language/generate.h"

static const unsigned char records_proto[] = {
#embed "history/records.proto"
};
static const unsigned char calls_proto[] = {
#embed "history/calls.proto"
};

int main(int argc, char **argv) {
    static const struct lang_gen_source files[] = {{"records.proto", records_proto, sizeof records_proto},
                                                   {"calls.proto", calls_proto, sizeof calls_proto}};
    return lang_gen_database(argc, argv, files, 2, "spt_rec", "spt_rec_", "spotify-player");
}

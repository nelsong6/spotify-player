// The play history and the last session as records on the house's log, from before spotify-player's database: read by the
// language's records generator into out/gen/.../history_old/, as the app spotify-player, for src/brought.c to bring in.
#include "language/generate.h"

static const unsigned char records_proto[] = {
#embed "history_old/records.proto"
};

int main(int argc, char **argv) {
    static const struct lang_gen_source files[] = {{"records.proto", records_proto, sizeof records_proto}};
    return lang_gen_records(argc, argv, files, 1, "spt_rec", "spt_old_", "spotify-player");
}

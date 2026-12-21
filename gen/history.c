// The play history's generator: its definition embedded and read by the language's records generator
// (lang_gen_records), into out/gen/.../history/: records.h holds the types and their typed functions over ix/house,
// records.inc the descriptors, the declarations and the functions (included by src/history.c alone).
#include "language/generate.h"

static const unsigned char records_proto[] = {
#embed "history/records.proto"
};

int main(int argc, char **argv) {
    static const struct lang_gen_source files[] = {{"records.proto", records_proto, sizeof records_proto}};
    return lang_gen_records(argc, argv, files, 1, "spt_rec", "spt_rec_", "spotify-player");
}

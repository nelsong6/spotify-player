// spotify-player's save, generated as every app's is (kb c-world-app-save-in-the-language): its
// declaration embedded and read by the language's generator as a function (ix/language's
// lang_gen_save), into out/gen/save/save/.
#include "language/generate.h"

static const unsigned char save_proto[] = {
#embed "save/save.proto"
};

int main(int argc, char **argv) {
    lang_gen_settings_name = "spotify-player"; // at the house's settings service
    static const struct lang_gen_source files[] = {{"save.proto", save_proto, sizeof save_proto}};
    return lang_gen_save(argc, argv, files, 1, "spt", "spt_");
}

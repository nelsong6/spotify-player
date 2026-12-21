// spotify-player's doors (kb ix-doors-declared-in-c-generated-at-build; ix/decl's decl_doors.h): what it reaches
// outside ix, at the cast server its settings name (spt.home.romaine.life). The build makes the only code that calls them
// (<spt_doors.h>), and ix.exe says them in its record. The cast is no door: a PC takes it from the session's holder
// over the PCs' own link (src/cast_serve.h).
#define SPT_DOORS(IN, OUT, KEEPS)                                                                                  \
    OUT(relay, "http://*:1707", DECL_DOOR_BY_TOKEN,                                                                \
        "the Spotify relay: playback, the library and search, with the relay's key, in plain HTTP")                \
    OUT(screen, "tcp://*:1706", 0, "the shared screen's session; it asks no proof")                                \
    KEEPS(cache, disk, "the cache folder")

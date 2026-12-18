// spotify-player's doors (kb ix-doors-declared-in-c-generated-at-build; ix/decl's decl_doors.h): what it reaches
// outside ix, at the cast server app.toml names (spt.home.romaine.life). The build makes the only code that calls them
// (<spt_doors.h>), and ix.exe says them in its record.
#define SPT_DOORS(IN, OUT, KEEPS)                                                                                  \
    OUT(relay, "http://*:1707", DECL_DOOR_BY_TOKEN,                                                                \
        "the Spotify relay: playback, the library and search, with the relay's key, in plain HTTP")                \
    OUT(cast, "tcp://*:1704", 0, "the cast server's audio stream (Snapcast), which plays here; it asks no proof")   \
    OUT(screen, "tcp://*:1706", 0, "the shared screen's session; it asks no proof")                                \
    KEEPS(cache, disk, "the cache folder and the session's relay key")

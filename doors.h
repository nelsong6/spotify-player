// spotify-player's doors (kb ix-doors-declared-in-c-generated-at-build; ix/decl's decl_doors.h): what it keeps outside
// ix, and nothing it reaches. The session's cast, relay and shared screen are no doors: a PC asks the one holding the
// session over the PCs' own link (src/cast_serve.h, relay_serve.h, screen_serve.h), and what that PC asks of Spotify
// goes by ix/librespot's doors.
#define SPT_DOORS(IN, OUT, KEEPS) KEEPS(cache, disk, "the cache folder")

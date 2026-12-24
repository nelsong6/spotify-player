// spotify-player's database (backend plan 5.8's records): the radio's play history, its last session, the screen
// every window shares and how far the kept playlists are, kept by ix's
// backend on the PCs that hold its databases. Opened as ix starts, as the kb's is (ix/kb's kb_database.h); every PC asks
// it by spotify-player's named calls alone (spotify_player.h's spt_line_set).
#ifndef SPT_DATABASE_H
#define SPT_DATABASE_H

#include <base.h>
#include <house.h>
#include <language/backend.h>
#include <language/database.h>

// spotify-player's database declared for the backend, on every one of its PCs alike: kept->database goes in the list the
// PC's member is started with (ix/house's house_backend_pc_config). kept is the caller's, and stays where it is.
STATUS enum status spt_database_init(struct lang_backend *kept, struct error *err);

// Opens this PC's copy of it, once the backend serves (house_backend_pc_serves): from then on spotify-player's calls are
// answered here. *out is lang_db_close's.
STATUS enum status spt_database_open(struct house_host *host, struct lang_backend *kept, struct lang_db **out,
                                     struct error *err);

#endif

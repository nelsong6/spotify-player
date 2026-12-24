// The music session's part (spotify_player.h's spt_session_part_start), as a test starts it.
#ifndef SPT_SESSION_PART_H
#define SPT_SESSION_PART_H

#include "session_app.h"
#include "spotify_player.h"

// The part with a config of the test's own: what stands in Spotify's place, and the link when it isn't ix's.
STATUS enum status spt_session_part_start_as(const struct spt_session_app_config *config, struct error *err);

#endif

# Testing spt

spt on a PC is a client of the one session: it shows the radio, controls it and plays its audio
here. This file is how to try a change without touching Nelson's music.

## What a test must never touch

His music is live in the session, and every PC's window is part of it. A second spt on this PC that
reaches the session isn't a harmless copy: it plays the session aloud a second time, quitting it (`q`)
sends play here off for this PC, space in it takes control of every PC's screen, and every key then
changes what each room shows. So a test never has a link to the PCs, never sends keys to his window,
and never starts, stops or skips playback.

## The tests

They run in genesis's test worlds alone (`genesis part <ix/ix commit> ix/spotify-player=<checkout>`),
under ASan and UBSan, with clang-tidy and the house checker. None opens an audio output, calls
Spotify or reaches another PC:

- `test/relay_test.c` and `test/screen_serve_test.c`: a PC and the session's holder over a link of the
  test's own, Spotify's answers made up.
- `test/cast_serve_test.c`: the cast from the holder to three PCs, over links on loopback.
- `test/session_app_test.c`: what the session app says and records, its player's events made up.
- `test/sign_in_test.c`: the sign-in's renewal, against a made-up Spotify and home: it is kept and home before the job goes, whatever
  stops meanwhile.
- `test/pcs_test.c`: spotify-player's database on a backend of three in ix/house's simulation: the history, the last
  session, the next radio and the kept playlists, with Spotify's answers made up, and the backend's job run.
- `test/session_part_test.c`: the part that starts the session, with made-up credentials and nothing listening in
  Spotify's place.
- `test/budget_test.c`: the request budget, with short paces.
- `test/saved_test.c`: the save and the settings.
- `test/world_test.c`: spt itself in the one process, on a pane of the test's core. The process has no
  link to the PCs, so its pages are empty and its problem row says the session can't be reached: that
  state is what the test draws.

A check that needs live playback or the library can't be run in isolation; never point a test at the
real session to get one.

## The Rust release

The installed copy (`C:\Program Files\at-home\spt\current\spotify_player.exe`) is the last Rust
release, played by the session on the home cluster, until spt inside ix.exe takes over (SES-1020's
P14). Its testing and updating are in this file's history (411b204).

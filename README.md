# spotify_player

## Table of Contents

- [Introduction](#introduction)
- [Examples](#examples)
- [Build and verify](#build-and-verify)
- [How it ships](#how-it-ships)
- [Authentication](#authentication)
  - [Client ID and rate limits](#client-id-and-rate-limits)
  - [Using a custom client ID](#using-a-custom-client-id)
- [Features](#features)
  - [Command palette](#command-palette)
  - [Kept playlists](#kept-playlists)
  - [Home cast](#home-cast)
  - [Audio Visualization](#audio-visualization)
  - [Media Control](#media-control)
  - [Mouse support](#mouse-support)
  - [CLI commands](#cli-commands)
- [Commands](#commands)
- [Configurations](#configurations)
- [Caches](#caches)
  - [Logging](#logging)
- [Not ported](#not-ported)
- [Acknowledgement](#acknowledgement)

## Introduction

`spotify_player` is a fast, easy to use, and configurable terminal music player. This fork is
written in C, a component of the world (ix); the Rust it was ported from is in this repository's
history. The [session](#home-cast) is still the Rust, in
[romaine-life/spt-session](https://forgejo.romaine.life/romaine-life/spt-session), until its port here
([the session in ix](#the-session-in-ix-being-ported-ses-1020)) is switched to.

**Features**

- Minimalist UI with an intuitive paging and popup system.
- Highly [configurable](https://github.com/aome510/spotify-player/blob/master/docs/config.md)
- Feature parity with the official Spotify application.
- A [home cast](#home-cast): one session plays on every PC that has the app open, in sync.
- Support [audio visualization](#audio-visualization).
- Support synced lyrics.
- Support [media control](#media-control) on Windows and Linux.
- Offer a wide range of [CLI commands](#cli-commands)

## Examples

A demo of `spotify_player` `v0.5.0-pre-release` on [youtube](https://www.youtube.com/watch/Jbfe9GLNWbA) or on [asciicast](https://asciinema.org/a/446913):

Checkout [examples/README.md](https://github.com/aome510/spotify-player/blob/master/examples/README.md) for more examples.

## Build and verify

A Spotify Premium account is **required**, for the session's sign-in.

C, built by [ix/builder](https://forgejo.romaine.life/ix/builder) with its pinned toolchain.
spotify-player uses the world's components listed in `uses` (ix/base, ix/decl, ix/platform,
ix/tui, ix/tcell-types, ix/uniseg, ix/language, ix/fzt, ix/buildinfo, ix/logline, ix/netclient,
ix/save, ix/one-copy and ix/stb-image-world, with what those use in turn) and outside libraries
(tomlc17, yyjson, libyaml and kissfft) pinned on the world's list (ix/ix `release/outside.pin`). In
an ix/ix checkout (its ix.md, §8.1), naming this one's folder:

    bootstrap test ix/spotify-player=<this checkout>

That builds the program (`out/debug/bin/ix.spotify-player`) and the tests under ASan and UBSan,
and runs them. Keep local builds to four cores (`-j 4`). The tests run against a recorded Web API
and made-up sessions on a link of the test's own; nothing calls Spotify.

## How it ships

As a component of the world: every pull request runs the C suite (pipeline-templates
`suites/c`, topic `ci-c`): the build and tests under ASan and UBSan on Windows and Linux,
LeakSanitizer and ThreadSanitizer on Linux, clang-tidy and the house checker. It ships inside
ix.exe, an app on a thread of its own started from entry's app table (ORD-698,
`include/spotify_player.h`'s `spt_world_app`), not as a release of its own. There it draws in a
native pane, its log is the world's, and a stop or a move leaves it open in its save, so it comes
back where it was. The signed `spotify_player-windows-amd64.exe` home-sync installed from this
repository's releases is not built any more, and the installed copy stays the last Rust release
until the world's birth. `release/assets/` keeps the Rust release's shared `app.toml` and `menu.yaml`; the C port reads no config file (Configurations, below).

## Authentication

A PC never signs in to Spotify: the [home cast's](#home-cast) session holds the house's one
sign-in, and a PC reaches Spotify only through the session's relay. `spotify_player authenticate`
says so. The session's sign-in (the Web API token under `client_id`, and librespot's credentials)
is spt-session's.

### Client ID and rate limits

Every request to the Spotify Web API is attributed to a Spotify _application_, identified by a **client ID**. The client ID — not your account — determines the [API quota](https://developer.spotify.com/documentation/web-api/concepts/rate-limits) you are subject to.

By default, `spotify_player` uses [ncspot](https://github.com/hrkfdn/ncspot)'s client ID. This client ID is shared by many users, so its API quota can be exhausted by aggregate usage and cause `429 Too Many Requests` responses. **Registering and configuring your own client ID is strongly recommended** so routine requests use a quota dedicated to your Spotify application.

Requests go only through the configured client; there is no fallback to another. While Spotify has asked it to wait (`Retry-After`), it sends nothing and answers for Spotify with that refusal. Every refusal is logged with the body Spotify sent, whose `reason` tells a development-mode quota running out (`QUOTA_EXCEEDED`) from the 30-second rate limit.

### Using a custom client ID

Use a custom client ID to avoid competing for the shared ncspot client's rate limit; every request is then attributed to your own Spotify application. Newly registered applications use the restricted development mode, so endpoints Spotify reserves for extended quota mode are unavailable to it.

To configure one, [register an application](https://developer.spotify.com/dashboard) on the Spotify developer dashboard, add your `login_redirect_uri` (default `http://127.0.0.1:8989/login`) to the app's allowed redirect URIs, then set `client_id` (or `client_id_command`) in `app.toml`. See the [Client id command](https://github.com/aome510/spotify-player/blob/master/docs/config.md#client-id-command) section of the configuration docs for details.

After changing the client ID, re-run `spotify_player authenticate` to get a token for it.

## Features

### Command palette

Press `/` to open the command palette: type to search a menu of what you can do, and press Enter to run it. The menu is a tree in [fzt](https://forgejo.romaine.life/ix/fzt)'s format, [`src/menu.yaml`](src/menu.yaml), built into spt. Each entry runs a command, an action on the playing track, a radio from a random song of a playlist, or takes a search term for Spotify or for the list on screen; see [config docs](docs/config.md#command-palette-menu).

The palette is fzt itself ([ix/fzt](https://forgejo.romaine.life/ix/fzt), built in), so it works with no fzt install on the PC.

"info" under `:` opens a panel naming the app's repo and its link, the version, when that build was made (in Pacific time, with how long ago), the path the running executable is installed at, and its checkout under `D:\repos`, or that this PC has none. CI stamps the repo, link, version and build time when it builds; a local build says `development build, not from CI` on those lines. The panel stays on the PC that opened it, leaves the mouse to the terminal so its text can be selected the usual way, and closes on any key.

### Kept playlists

The [home cast's](#home-cast) session keeps the playlists `src/keeper.c` lists (`spt_kept_playlists`), so playing one from its top always picks up where you left off, on any device. Every 10 minutes for the playlist that's playing and every hour for the others, it removes the songs Spotify's listening history shows were played from the playlist, and, while it plays, the songs before the playing one. A playlist with `radio_from` is a rolling radio: it's also refilled with radios seeded by random songs of that playlist, so `buffer` songs (default 200) stay ahead. See [config docs](docs/config.md#kept-playlists).

### Home cast

One session, running on an always-on machine, plays the music; every PC with `spotify_player` open plays it aloud, in sync with the others, and controls it. Which PC you sit at doesn't matter: close the app in one room and open it in the next, and the same queue keeps playing.

- **The session** is its own program, `spotify_player_session session` (the `spotify_player_session` package in [romaine-life/spt-session](https://forgejo.romaine.life/romaine-life/spt-session): the Rust crate, at the tag it pins, built with the `streaming` and `rustls-tls` features and without `tui`, since it has no screen). It runs the [librespot](https://github.com/librespot-org/librespot) player, the one Spotify Connect device for the house, named by `name` under `[device]`. It reports what it plays to Spotify, as Spotify's own apps do, so its plays show in your listening history. It also keeps its own history of every song it plays, in a SQLite database (`history.db` in its `--slots` folder): when it started and ended, how much played and how it ended (`finished`, `skipped`, `stopped`, or `cut_off` by a restart), the song's details, the radio it came from, and which PCs played it aloud. It writes its audio to stdout for [Snapcast](https://github.com/badaix/snapcast)'s server, which runs it as a `process` source (`codec=pcm`, `sampleformat=44100:16:2`) and streams it to the PCs. spt-session's chart runs both on the home cluster, with the image its CI builds, for the Rust release; in ix the session is on the PC the backend gives it to ([below](#the-session-in-ix-being-ported-ses-1020)).
- **A PC** runs `spotify_player`. It calls the PC the session is on for its audio, over the PCs' own link ([the session in ix](#the-session-in-ix-being-ported-ses-1020)), plays it on the system's default output (on Windows it follows a change of default output) and on any other outputs chosen on that PC, and controls the session like any Connect device. It never starts a player of its own and never picks another device to play on.
- **One copy on a PC**: a PC runs one terminal UI. A second `spotify_player` started while one is open (typed in a shell, run by a script) prints `spt is already open` and exits 1 at once. Only a copy that is ending, as one restarted for a release is, is waited for, up to 5 seconds. The [CLI commands](#cli-commands) and the session run beside it. The lock is [one-copy](https://forgejo.romaine.life/ix/one-copy)'s, named `spt`; `ONE_COPY_SCOPE` gives a test instance a lock of its own.
- **One Spotify sign-in**: only the session signs in to Spotify. A PC sends every Spotify request (the library, search, play, lyrics, covers) to the PC holding the session, over the PCs' own link (`src/relay.c`), which sends it on with the session's sign-in. The session doesn't poll what it plays: it asks Spotify when its player reports a change, and passes the playback to every PC with the [shared screen](#home-cast).
- **Play here**: the session is the one output device, and the music keeps playing there. Each PC chooses whether it plays it here: `PlayHere` (`H`) turns play here on or off. With it off, the PC still shows and controls the radio, and the other rooms play on; the playback window shows `play here: off`, and the visualization's transport line `play here off`. A PC with play here off still draws the [audio visualization](#audio-visualization).
- **Several outputs on one PC**: `PlayHereOutputs` (`D`) lists the PC's audio outputs; **enter** switches one other than Windows' default on or off, and the PC remembers the choice (`outputs.json` in its cache folder). Every output switched on plays the session too, in step with the default and the other PCs; one that isn't there yet (a TV that's off) starts playing when it appears. Play here still covers the whole PC: off silences every output on it.
- **Drive and follow**: spt drives the session: the radio, and where it is (the session's saved session). `FollowSpotify` (`F`) follows what Spotify plays elsewhere, on purpose: every PC shows what Spotify plays, on which device, and the radio stays where it was. Another device playing or merely active never starts this on its own, since only a deliberate act moves the radio; something else playing on the session's own speaker (a Jam) is followed, read from Spotify's own connect-state pushes. Play takes control back and resumes the radio; if Spotify kept playing inside the radio's playlist while the session followed, the radio picks up from where Spotify got to.
- **Play here on another PC**: `PlayHereOnPc` (`P`) lists the PCs playing the session and whether play here is on for each; **enter** turns it on or off for the selected one. Above the PCs, four entries set every PC at once: play here on every PC, on no PC (the session pauses), only on this PC, and on every PC but this one; each is also a command (`PlayHereEverywhere`, `PlayHereNowhere`, `PlayHereOnlyHere`, `PlayHereAllButHere`) and a palette entry. The request goes to the session, like every other, which tells that PC over its cast.
- **Pausing**: when no PC is left playing the session aloud (every PC quit or muted), the session pauses, and it pauses again any playback started while nobody listens. Resume from any PC. How a PC leaves matters: quitting (`q`) turns play here off on the way out, so the session pauses at once if no PC is left; a PC whose connection drops instead (restarted, crashed, off the network) still counts as listening for 30 seconds, so a restart doesn't stop the music. Each PC remembers play here across restarts (`play_here_off.json` in its cache folder).
- The session's last session is a record in spotify-player's database (`spotify-player.last-session`), so the radio and continue mode set from one PC are what the session continues with, whichever PC holds it; a PC keeps no file of it.
- **One screen**: every PC shows the same screen: the page and what's selected on it, popups and the command palette, whether the [audio visualization](#audio-visualization) is shown, and the ASCII cover's mode. The PC holding the session keeps it (a record in spotify-player's database, `spotify-player.screen`), so a PC opens on whatever was last on screen, or on the visualization the first time. One PC at a time is in control; the others show `locked: space to take control` at the top right and ignore every other key and the mouse. Space takes control there. A theme picked on one PC stays on that PC. A PC that can't reach the session is its own screen.
- **A page with nothing on it says why**: that it loads, that there is nothing (no saved albums, no lyrics, nothing queued), or why it couldn't be loaded, in Spotify's own words when it gave any. What wasn't loaded is asked for again every half minute while it is shown (`src/loads.c`).
- **Adding to a playlist** looks for the song there first: one it has already stays where it is, and spt says so.
- **Quitting** gives what changes something two seconds; what had no answer by then, or failed, is named when spt is next opened.
- **What's wrong shows on screen**: while anything is wrong, a red row at the top of every PC's screen says what, on every page. It covers the session (no Spotify player, the radio stopped on its own, its saved place unreadable, a kept playlist not refilling, the Spotify sign-in not renewing, a wait on Spotify's rate limit with the time left) and the PC itself (the session or its audio out of reach, a speaker that won't open, a command that failed or is still waiting for an answer after a second). Several take turns, numbered. Each clears itself once fixed, and a failed command after 15 seconds. `spotify_player get key app` lists them all.
- **Upgrades don't stop the music**: `spotify_player_session session --slots <folder> --release <version>` runs as one of two slots, which Snapcast's `meta` source joins as one stream. The slot that isn't the session waits; started on a newer release, it connects beside the session and takes the playback over at the next song change, or right away while paused. The session's pod runs both slots, and a new release's pin restarts only the waiting one.

### The session in ix (being ported, SES-1020)

spt-session's job moves into ix, piece by piece (the librespot census's P12 to P14). Until the switch-over puts the session's Spotify sign-in in ix/secrets, spt-session keeps playing, and spt in ix has no session and says so.

- **Its start** (`src/session_part.c`, P14): ix/ix's app table runs `spt_session_part_start` on every PC as the part `house-music`, a window open or not. It waits for `spotify-player/credentials` in ix/secrets, told as they come, then follows the backend's job. With no credentials it starts nothing, says so once in the log and in every window's problem row, and starts by itself once they come.
- **A job of the backend's** (`src/session_app.c`): `spt_session_app_start` follows the backend's job `spotify` (ix/house's `HOUSE_BACKEND_JOB_SPOTIFY`), which one PC that holds the databases has at a time, upstairspc first. That PC signs in with the stored credentials (ix/secrets' `spotify-player/credentials`, librespot's `credentials.json`; each login's new ones are kept in their place), and plays as the Connect device through [ix/librespot](https://forgejo.romaine.life/ix/librespot)'s player and Spirc, with a fresh device id each start. While a song plays, a move of the job to another PC waits for the song's end or a pause, and so does a release: the session's app is then in `busy` of ix's status.json, "a song" (`src/not_yet.c`), but for the first three seconds of each song, which is when a release takes over. A song longer than nine and a half minutes may be stopped after that (ix/house's `HOUSE_JOB_NOT_YET_MS`, less than the ten minutes genesis waits). A PC that is lost, shut down or signed out of is waited for no longer than any. Once it goes, the session stops within a second and records where it was in the song; the next PC plays on from there, a few seconds later. `spt_session_app_heard` says which PCs play it aloud: with none, a playing session pauses, and so does a song that starts.
- **Started again**: a session that didn't start (no network yet, Spotify refusing), or whose connection ended, starts again on the PC that has the job: after a second, then twice as long each time, a minute at most, for as long as the job is its. A song cut off so is taken up where it was.
- **The play report** (`src/play_report.c`, play_report.rs): each song played out, or skipped after 30 seconds, is reported to Spotify's event service over the session, so it shows in the listening history the kept playlists read.
- **The play history** (`src/history.c`, history.rs) is records in spotify-player's own database (below; `spotify-player.play`, `gen/history/records.proto`: history.db's columns), keyed by its id in twelve digits, which the database gives it: put as a song starts, its progress kept at a pause, ended `finished`, `skipped` or `stopped`; one the session's end cut off is marked `cut_off` as the next play starts, on whichever PC.
- **A play deleted for good** (`src/events_plays.c`, `DeletePlay`, "history" in the palette): every play, the newest first; the one picked, or every play of its song, once he says yes, with "No, keep it" first and what goes and stays beside it. It leaves both PCs, the logs, the nightly copies and Azure (`ForgetPlay`), and only its number is kept, so nothing brings it again. One deleted as it plays isn't kept as it ends. The popup is this PC's own, never the shared screen's.
- **The last session** (`src/last_session.c`, state/session.rs) is a record there too (`spotify-player.last-session`, keyed `last`: last_session.json's fields, and the state it was in), not a file on the NAS: shared data, so the PC that is given the session reads what the one before wrote. The session records where its player is at each play, pause, seek and song's end, and as it stops; the next PC loads it into Spirc at the same song and place, playing or paused as it was, or on to the next song when its own had played out. A playback started records its context or tracks (`spt_last_session_record_start`) when a PC starts it, keeping the continue mode and, for its own tracks, the radio's page. A window follows the record through ix/language's `follow.h`, so what one PC sets, and the next radio, show on every other.
- **The database** (`include/spt_database.h`, `src/backend.c`): these, the shared screen and how far the kept playlists are, are kept by ix's backend on the PCs that hold its databases, and asked by the named calls of `gen/history/calls.proto` (`src/asks.c`) over the line ix sets (`spt_line_set`). `WherePlays` tells a PC that keeps no copy of the backend's which PC the session is on. What lay on the house's log before it is brought in once a run of ix (`spt_bring_before`, `src/brought.c`), each record where there is none of its key; the session keeps no play until that is done, so none takes an old one's number. What spt-session kept outside ix (its plays, last session, screen and the playlists' marks) comes in a release's files (`genesis release --bring spotify`; `spt_session_born`, `src/born.c`): every play once under its old number, the rest only where ix has none, each read back after. ix numbers its own plays from 1,000,000, so an old one brought later still comes before them.
- **The session's Web API client** (`src/web_session.c`): rspotify's PKCE token under the account's client_id, kept in ix/secrets (`spotify-player/web-api-token`), refreshed through ix/librespot's `accounts` door when it has expired or Spotify answers 401, each request through its `web_api` door. The PCs' requests go through it (the relay, below), and the session's own; two at once never refresh the token twice. A renewal (`src/sign_in.c`) ends the refresh token before it, so nothing cuts one short: a session that stops goes, the renewal goes on until the new token is kept here and home has it, and until then the job isn't given to another PC and a release waits. None begins before this PC has home's newest token, nor once the job may go. A sign-in that doesn't renew is on every PC's screen.
- **The request budget** (`src/budget.c`, client/budget.rs): every Web API request of the house goes out at one pace, by the PC the session is on: 10 in any 30 seconds and 200 an hour, in the order asked, and the same change not twice in a second. Identical reads asked together are one request, whose answer each gets. After a 429 nothing goes out until Spotify's `Retry-After` has passed; the time left is on every PC's screen, and is passed on to the PC that asked, which tries again then: a change to the library or a playlist for as long as that takes, anything else for two minutes at most. The library's answers (`me/*`, playlists) are kept in the session's PC's memory until a change to them, a refresh (`R`) or the job going to another PC.
- **The next radio** (`src/radio_next.c`, continue_after_end): when the playback runs out, the session's PC makes the next one, 3 seconds after the last song's end, as the continue mode says: a radio of a random song of the playlist it came from, a radio of the song that ended, or nothing. It records the radio in the last session before it plays, and every PC's window goes on to its page. The songs' details come from the player's own metadata, so a radio costs two or three of the budget's requests, not fifty.
- **The kept playlists** (`src/keeper.c`, keeper.rs): the session's PC looks as its session starts and every ten minutes, and asks Spotify for nothing unless a kept playlist's song has moved on. How far each is kept is a record in the database (`spotify-player.kept-playlist`, keyed by the playlist: keeper.json's fields). Which ones are kept is `spt_kept_playlists` in that file.
- **Following** (`src/follow.c`, follow.rs): the session reads the Connect cluster Spotify pushes to it, and follows Spotify when a PC asks (`F`) or when something else plays on its own speaker (a Jam); another device starts nothing. While it follows Spotify playing inside the radio, the radio's place moves on with it; while it follows another device, a second player plays along with that device into the same sink, seeking when it drifts more than 3 s, and stops as soon as the radio's own player plays.
- **The cast** (`src/cast_serve.c`, P13): what Snapcast's server did beside spt-session, done by the session's PC over the PCs' own link (ix/auth-client's `authclient_link.h`), so no PC reaches a port of the session's. Both of the session's players write their PCM to its sink, cut into 20 ms chunks stamped with the session's PC's clock as they play, paced to play in real time; each PC calls the session's PC (`spotify-player.cast`, its hello and its own muting) and is sent Snapcast's server settings (buffer 600 ms), codec header and chunks, and syncs its clock with one call per time request (`spotify-player.cast-time`). A PC's muting is a call too (`spotify-player.cast-info`), and another PC muting it is the server settings sent to its stream. The PCs playing it aloud are told to the session app, which pauses when none does. Once the session stops running on a PC, every PC's stream ends and the PC calls its next PC, which it asks for (`src/cast.c`); the session's PC plays its own copy the same way, a call the link answers on its own PC.
- **The relay** (`src/relay_serve.c`, P13; relay/session.rs): a PC's request is one call to the session's PC (`spotify-player.relay`: a method, a path and a JSON body; its answer a line with the status, then the body). `/v1/*` goes to Spotify's Web API on the session's token, Spotify's own refusals passed back with their status; a track's lyrics, a radio's tracks and a cover come by the session's own sign-in (`src/relay_spotify.c`: spclient's lyrics, the autoplay station over Mercury, i.scdn.co); muting a PC, resuming and a refresh are the session's. No key and no port: the link proves the PC. While no PC holds the session, or its PC has just let it go, a request is tried again for 30 seconds; one the session may already have done isn't sent twice. A refresh (`R`) has the session's PC forget the library's kept answers.
- **The shared screen** (`src/screen_serve.c`, P13; screen/session.rs): each PC keeps one call open to the session's PC (`spotify-player.screen`), which sends the whole picture at once and at each change: who is in control, the screen, the PCs playing it, the playback. Taking control and sending a screen are calls of their own (`spotify-player.screen-say`), and the session's PC takes a screen only from the PC in control, by the name the link proves. The screen is a record in the database (`spotify-player.screen`), so the next holder starts with it; the PC in control takes control there again first, so its screen isn't changed under it. The playback is made from the session's PC's own player's events (`src/session_shown.c`), the song's details asked of the Web API once a song.
- `test/relay_test.c` and `test/screen_serve_test.c` prove both on a link of their own, which answers its own PC: every kind of request and what refuses it, the session moving under one, giving up in time; control taken, given up and kept over a handover, and what the PCs are shown.
- `test/cast_serve_test.c` proves the cast over three PCs' links on loopback (a stand-in proving who each is): a PC's clock synced to the session's PC's and the session's PC's PCM playing at the PC's output once due, the PC muting itself and the session's PC unmuting it, the session moving to another PC (the first's stream ends and the PC plays the next holder's), a call refused by a PC the session doesn't run on, and `F` asked of the session's PC.
- `test/pcs_test.c` proves the database on two PCs of a backend of three in ix/house's simulation: the plays and the last session from before brought in once, the history's records, what a release's files bring, twice, and the first PC off with a song playing, then the second going on from it; another PC's change of the last session told of, the shared screen, the next radio and the kept playlists, with Spotify's answers made up. It also proves the job's run with nothing answering in Spotify's place (tried, and ended within its second). `test/session_app_test.c` proves what is said while a song plays, on a clock of its own, the last session's edits and resume, following (follow.rs's own tests, and a cluster followed with a player playing along), the report's fields, and the stored credentials.
- `test/session_part_test.c` proves the part that starts the session: without a sign-in it says so and starts nothing, and it goes on by itself once one comes.

### Audio Visualization

Real-time audio visualization replaces the page and the playback window with ASCII frequency bars (64 log-scale bands from bass (left) to treble (right)), drawn from the [home cast](#home-cast)'s audio as it reaches this PC's speakers. A transport line beneath the bars shows the play state, the elapsed time on a progress line you can click to seek, the duration, then the volume, device and what plays next. It stays up while playback is paused, with the bars flat, until you toggle it off.

Set `enable_audio_visualization` to `true` in your config to enable this feature, or toggle it while the app runs with `V`. Each bar thins from `@` at its base toward `.`, its top follows its neighbours as `^ / \ _ - ~`, and a `'` marks its recent peak. The bars are colored by height in a gradient drawn from the album cover's colors (or a violet → rose → gold one when there's no cover), unless the active theme sets the `visualization` component style (`low`/`mid`/`high` colors); see [config docs](https://github.com/aome510/spotify-player/blob/master/docs/config.md).

![Audio Visualization](https://github.com/user-attachments/assets/8c21c1b0-5276-4a9e-b719-e0c2bd555537)

An ASCII rendering of the album cover, colored from the cover, fills up to half of the visualization, left of the bars, with the track, artists and album beneath it; the track title and the progress line take the bars' colors. In `Pulse` mode it brightens and thickens with the bass; in `Still` mode it is a plain picture. Pick the starting mode with `ascii_cover` (`Pulse`, `Still` or `Off`) and cycle it while the app runs with `CycleAsciiCover` (`I`).

### Media Control

Media control is enabled by default (`enable_media_control`). See [config docs](https://github.com/aome510/spotify-player/blob/master/docs/config.md#media-control).

Media control uses [MPRIS](https://wiki.archlinux.org/title/MPRIS) on Linux's session bus (ix/platform's own D-Bus subset) and the system media transport controls on Windows.

### Mouse support

Mouse support: You can seek to a position in the playback by left-clicking the progress bar.

### CLI Commands

`spotify_player` provides several CLI commands for interacting with Spotify:

- `get`: Get Spotify data (playlist/album/artist data, user's data, etc)
- `playback`: Interact with the playback (start a playback, play-pause, next, etc)
- `search`: Search spotify
- `like`: Like currently playing track
- `authenticate`: Says there's nothing to sign in to: the [home cast's](#home-cast) session holds the one Spotify sign-in
- `playlist`: Playlist editing (new, delete, import, fork, etc)
- `lyrics`: The lyrics of the playing track, or of one by its id or name
- `features`: The features this build has
- `quit`: Close the open `spotify_player`

For more details, run `spotify_player -h` or `spotify_player {command} -h`.

**Notes**

- A PC reaches Spotify only through the session's relay, so no command signs in.
- A command asks the `spotify_player` open in the same process by a call: in the world, a command in any pane reaches the open one, which answers one command at a time. No port is opened for it, so a command typed outside the world doesn't reach the one inside. If none is open, the command makes its own client, which sends its requests through the relay too and may increase latency. One that is closing finishes the command it is on, and any waiting behind it fail with `spt closed before it answered`.

#### Scripting

The command-line interface is script-friendly. Use the `search` subcommand to retrieve Spotify data in JSON format, which can be processed with tools like [jq](https://jqlang.github.io/jq/).

Example: Start playback for the first track from a search query:

```sh
read -p "Search spotify: " query
spotify_player playback start track --id $(spotify_player search "$query" | jq '.tracks.[0].id' | xargs)
```

## Commands

Press `?` or `C-h` to open the shortcut help page (default for `OpenCommandHelp`). Press `esc`, `?` or `backspace` to close it.

**Tips**:

- Use the command palette's "filter" (the `Search` command) to search in the shortcut help page and other pages.
- `RefreshPlayback` manually updates playback status.
- `RefreshLibrary` loads the library from Spotify again. The session keeps playlists, liked songs, albums and artists on disk until then, changing only what spt itself changes.

List of supported commands:

| Command                         | Description                                                                                        | Default shortcuts  |
| ------------------------------- | -------------------------------------------------------------------------------------------------- | ------------------ |
| `NextTrack`                     | next track                                                                                         | `n`                |
| `PreviousTrack`                 | previous track                                                                                     | `p`                |
| `ResumePause`                   | resume/pause based on the current playback                                                         | `space`            |
| `PlayRandom`                    | play a random track in the current context                                                         | `.`                |
| `Repeat`                        | cycle the repeat mode                                                                              | `C-r`              |
| `Shuffle`                       | toggle the shuffle mode                                                                            | `C-s`              |
| `VolumeChange`                  | change playback volume by an offset (default shortcuts use 5%)                                     | `+`, `-`           |
| `Mute`                          | toggle playback volume between 0% and previous level                                               | `_`                |
| `SeekStart`                     | seek start of current track                                                                        | `^`                |
| `SeekForward`                   | seek forward by a duration in seconds (defaults to `seek_duration_secs`, supports vim-style count) | `>`                |
| `SeekBackward`                  | seek backward by a duration in seconds (defaults to `seek_duration_secs`, supports vim-style count)| `<`                |
| `Quit`                          | quit the application                                                                               | `C-c`, `q`         |
| `ClosePopup`                    | close a popup                                                                                      | `esc`              |
| `SelectNextOrScrollDown`        | select the next item in a list/table or scroll down (supports vim-style count: 5j)                 | `j`, `C-n`, `down` |
| `SelectPreviousOrScrollUp`      | select the previous item in a list/table or scroll up (supports vim-style count: 10k)              | `k`, `C-p`, `up`   |
| `PageSelectNextOrScrollDown`    | select the next page item in a list/table or scroll a page down (supports vim-style count: 3C-f)   | `page_down`, `C-f` |
| `PageSelectPreviousOrScrollUp`  | select the previous page item in a list/table or scroll a page up (supports vim-style count: 2C-b) | `page_up`, `C-b`   |
| `SelectFirstOrScrollToTop`      | select the first item in a list/table or scroll to the top                                         | `g g`, `home`      |
| `SelectLastOrScrollToBottom`    | select the last item in a list/table or scroll to the bottom                                       | `G`, `end`         |
| `ChooseSelected`                | choose the selected item                                                                           | `enter`            |
| `RefreshPlayback`               | manually refresh the current playback                                                              | `r`                |
| `RefreshLibrary`                | load the library from Spotify again: playlists, liked songs, albums, artists                       | `R`                |
| `ShowActionsOnSelectedItem`     | open a popup showing actions on a selected item                                                    | `g a`, `C-space`   |
| `ShowActionsOnCurrentTrack`     | open a popup showing actions on the current track                                                  | `a`                |
| `ShowActionsOnCurrentContext`   | open a popup showing actions on the current context                                                | `A`                |
| `AddSelectedItemToQueue`        | add the selected item to queue                                                                     | `Z`, `C-z`         |
| `FocusNextWindow`               | focus the next focusable window (if any)                                                           | `tab`              |
| `FocusPreviousWindow`           | focus the previous focusable window (if any)                                                       | `backtab`          |
| `SwitchTheme`                   | open a popup for switching theme                                                                   | `T`                |
| `OpenCommandPalette`            | open the command palette: search and run what's in the menu                                        | `/`                |
| `Search`                        | open a popup for searching in the current page                                                     |                    |
| `BrowseUserPlaylists`           | open a popup for browsing user's playlists                                                         | `u p`              |
| `BrowseUserFollowedArtists`     | open a popup for browsing user's followed artists                                                  | `u a`              |
| `BrowseUserSavedAlbums`         | open a popup for browsing user's saved albums                                                      | `u A`              |
| `CurrentlyPlayingContextPage`   | go to the currently playing context page                                                           | `g space`          |
| `TopTrackPage`                  | go to the user top track page                                                                      | `g t`              |
| `RecentlyPlayedTrackPage`       | go to the user recently played track page                                                          | `g r`              |
| `LikedTrackPage`                | go to the user liked track page                                                                    | `g y`              |
| `LyricsPage`                    | go to the lyrics page of the current track                                                         | `g L`, `l`         |
| `LibraryPage`                   | go to the user library page                                                                        | `g l`              |
| `SearchPage`                    | go to the search page                                                                              | `g s`              |
| `BrowsePage`                    | go to the browse page                                                                              | `g b`              |
| `Queue`                         | go to the queue page                                                                               | `z`                |
| `OpenCommandHelp`               | go to the command help page                                                                        | `?`, `C-h`         |
| `PreviousPage`                  | go to the previous page                                                                            | `backspace`, `C-q` |
| `OpenLogs`                      | go the the application logs page                                                                   | `g o`              |
| `ToggleMouseCapture`            | toggle mouse capture (off: the terminal can select text again)                                     | `M`                |
| `CycleAsciiCover`               | cycle the ASCII cover beside the audio visualization (pulse, still, off)                           | `I`                |
| `PlayHere`                      | turn play here on or off: play the [home cast](#home-cast) on this PC, or only show it (`cast` feature only) | `H`                |
| `PlayHereOnPc`                  | turn play here on or off for any PC playing the [home cast](#home-cast) (`cast` feature only) | `P`                |
| `PlayHereOutputs`               | choose which of this PC's audio outputs play the [home cast](#home-cast) besides Windows' default (`cast` feature only) | `D`                |
| `DeletePlay`                    | pick a play of the play history and delete it for good |                    |
| `PlayHereEverywhere`            | turn play here on for every PC (`cast` feature only) |                    |
| `PlayHereNowhere`               | turn play here off for every PC; the session pauses (`cast` feature only) |                    |
| `PlayHereOnlyHere`              | turn play here on for this PC and off for every other (`cast` feature only) |                    |
| `PlayHereAllButHere`            | turn play here off for this PC and on for every other (`cast` feature only) |                    |
| `FollowSpotify`                 | follow what Spotify plays, wherever it's driven from, until play takes control back (`cast` only)  | `F`                |
| `OpenSpotifyLinkFromClipboard`  | open a Spotify link from clipboard                                                                 | `O`                |
| `SortTrackByTitle`              | sort the track table (if any) by track's title                                                     | `s t`              |
| `SortTrackByArtists`            | sort the track table (if any) by track's artists                                                   | `s a`              |
| `SortTrackByAlbum`              | sort the track table (if any) by track's album                                                     | `s A`              |
| `SortTrackByAddedDate`          | sort the track table (if any) by track's added date                                                | `s D`              |
| `SortTrackByDuration`           | sort the track table (if any) by track's duration                                                  | `s d`              |
| `SortLibraryAlphabetically`     | sort the library alphabetically                                                                    | `s l a`            |
| `SortLibraryByRecent`           | sort the library (playlists and albums) by recently added items                                    | `s l r`            |
| `ReverseOrder`                  | reverse the order of the track table (if any)                                                      | `s r`              |
| `MovePlaylistItemUp`            | move playlist item up one position                                                                 | `C-k`              |
| `MovePlaylistItemDown`          | move playlist item down one position                                                               | `C-j`              |
| `CreatePlaylist`                | create a new playlist                                                                              | `N`                |
| `JumpToCurrentTrackInContext`   | jump to the current track in the context                                                           | `g c`              |
| `JumpToHighlightTrackInContext` | jump to the currently highlighted search result in the context                                     | `C-g`              |

To add or modify shortcuts, see the [keymaps section](https://github.com/aome510/spotify-player/blob/master/docs/config.md#keymaps).

### Actions

Not all actions are available for every Spotify item. To see available actions, use `ShowActionsOnCurrentTrack` or `ShowActionsOnSelectedItem`, then press enter to trigger the action. Some actions may not appear in the popup but can be bound to shortcuts.

List of available actions:

- `GoToArtist`
- `GoToAlbum`
- `GoToRadio`
- `AddToLibrary`
- `AddToPlaylist`
- `AddToQueue`
- `AddToLiked`
- `DeleteFromLiked`
- `DeleteFromLibrary`
- `DeleteFromPlaylist`
- `ShowActionsOnAlbum`
- `ShowActionsOnArtist`
- `ShowActionsOnShow`
- `ToggleLiked`
- `CopyLink`
- `Follow`
- `Unfollow`

Actions can also be bound to shortcuts. To add new shortcuts, see the [actions section](https://github.com/aome510/spotify-player/blob/master/docs/config.md#actions).

### Search Page

When entering the search page, focus is on the search input. Enter text, use `backspace` to delete, and `enter` to search.

To move focus from the search input to other windows (track results, album results, etc.), use `FocusNextWindow` or `FocusPreviousWindow`.

## Configurations

spt reads no configuration file (kb config-is-ix-source-not-config-repos). Its settings are `Settings` in its save's definition, [`gen/save/save.proto`](gen/save/save.proto), each with its default beside it (Nelson's values); one changed while ix runs is kept in spt's save. The keymaps and themes are `src/config.c`'s, and the command palette's menu is `src/menu.yaml`. [docs/config.md](docs/config.md) says what each option means.

## Caches

By default, cache files are stored in `$HOME/.cache/spotify-player` (credentials, audio cache, etc.). Change this with `-C <FOLDER_PATH>` or `--cache-folder <FOLDER_PATH>`.

### Logging

The log is where the world has every app's (kb world-owns-every-log),
`%LOCALAPPDATA%\spotify-player\spotify-player.log`, in [logline](https://forgejo.romaine.life/ix/logline)'s
lines: the window's and the session's. ix keeps them for good, and `happened [<pc>] [<day>] [<HH:MM>]
[<minutes>m]` shows them as `spotify-player`. The logs page (`:` then
"logs") shows the run's recent lines.

## Not ported

The C build has everything above. Left in the Rust, in this repository's history:

- The session's own program, the `session` subcommand (`streaming`), with its two slots and Snapcast.
  romaine-life/spt-session runs it, at the tag it pins, until the switch-over; what it did is ported
  as [the session in ix](#the-session-in-ix-being-ported-ses-1020).
- The optional features the PCs' build never turned on: `image` (cover art through ratatui-image,
  with `sixel` and `pixelate`), `notify` (desktop notifications) and `fzf` (fuzzy search).
- A PC's own sign-in: there's no librespot on a PC, so `authenticate` only says the session holds
  it (see [Authentication](#authentication)).
- `generate`: shell completion scripts, which clap wrote for the Rust build.
- The open copy's restart onto a new release (`release.rs`) and its listening for the world's move
  (`world.rs`): the world's move carries the app across instead.
- Media control on macOS, which has no PC here.
- `RUST_LOG`'s levels and debug lines: the log has spt's own lines at info, warn and error.

Each difference in behavior is listed on the port's work package (ORD-593 and its chunks).

## Acknowledgement

`spotify_player` was written in [Rust](https://www.rust-lang.org) on top of libraries like [ratatui](https://github.com/ratatui/ratatui), [rspotify](https://github.com/ramsayleung/rspotify), [librespot](https://github.com/librespot-org/librespot), and more; this fork's C port follows it. It is inspired by [spotify-tui](https://github.com/Rigellute/spotify-tui) and [ncspot](https://github.com/hrkfdn/ncspot).

# AGENTS.md

This file guides coding agents when working in this repository.

## Project Overview

`spotify-player` is a terminal Spotify client (requires Spotify Premium), ported from Rust to C as a
component of the world (ix, ORD-593). In this fork it is a home radio with Spotify as its backend:
read `docs/design.md` before designing a feature. Every PC plays one shared session on the home
cluster (the home cast; see Fork notes). Until the switch-over (README, The session in ix) the session is
the Rust's, in romaine-life/spt-session at the tag it pins; its C port is here, run by a PC of the house. The Rust is in this repository's history: each C
file's comment names the Rust it ports, and README's "Not ported" lists what was left in it.

## Architecture

### Files in `src/`

| File                          | Responsibility                                                              |
| ----------------------------- | --------------------------------------------------------------------------- |
| `main.c`                      | The program's `main`: the process's stdout, stderr and log file             |
| `run.c`                       | `spt_run` (lib.rs's run): command line, folders, configs, subcommand or app |
| `include/spotify_player.h`    | `spt_world_app`: spt in the world's app table (in process, or typed outside) |
| `app.c`                       | `spt_app`: start, attach, the loop and its draws; the seam entry calls      |
| `app_state.c`                 | The shared state (UI, player, library) under one lock                       |
| `model.c`, `player.c`         | Spotify's model and the playback, read from the Web API's JSON              |
| `library.c`, `session.c`      | The library's cache files; the saved session                                |
| `ui_state.c`                  | Pages and their history, the popup, each window's place                     |
| `client.c`, `web_api.c`       | The app's requests, on a pool of workers, as Web API calls                  |
| `loads.c`                     | What a page waits for or couldn't be given, why, and when it is asked again  |
| `changes.c`                   | What he asked for that isn't done yet, for the save                          |
| `relay.c`                     | The session's relay, a PC's side: its only way to Spotify, calls on the PCs' link |
| `relay_serve.c`, `relay_spotify.c` | The relay on the session's holder: the Web API, lyrics, radios, covers (P13) |
| `requests.c`, `problem.c`     | Requests in flight and failed; what's wrong, for the problems row           |
| `config.c`, `gen/save/`       | The settings (the save's Settings, defaults in source), keymaps, themes     |
| `command.c`, `key.c`          | Commands and actions; keys and key sequences                                |
| `events*.c`                   | Keys, mouse and resizes; pages, popups and the command palette              |
| `ui*.c`                       | The screen: problems row, playback window, pages, popups, palette, info     |
| `viz.c`, `ui_viz.c`           | The audio visualization and the ASCII cover                                 |
| `cast*.c`                     | The home cast: a PC's side over the link, clock sync, outputs (`cast_os.c`) |
| `cast_serve.c`                | The home cast's server on the session's holder, over the PCs' link (P13)  |
| `screen_pc.c`, `screen_wire.c`| The shared screen, a PC's side, and what its calls carry                     |
| `screen_serve.c`              | The shared screen on the session's holder: who controls it, kept as a record (P13) |
| `session_shown.c`             | The playback the holder shows the PCs, made from its player's events (P13)  |
| `media.c`                     | OS media keys, through ix/platform's media controls                         |
| `cli*.c`                      | Subcommands, and the thread the open copy answers them on                   |
| `saved.c`                     | spt's save (ix/save): the world's restore, and the settings changed         |
| `session_app.c`               | The session in ix, a job of the backend's (P12): sign-in, player, Spirc, pause |
| `not_yet.c`                   | "Not yet" while a song plays: to the backend that asks for the job, and in ix's status.json |
| `play_report.c`, `history.c`  | The session's plays reported to Spotify; its play history as records        |
| `last_session.c`              | The last session as a record (P12b): recorded as it plays, resumed by the next PC |
| `backend.c`, `asks.c`, `brought.c` | Its database: the plays and the last session, the calls that ask it, and what lay on the house's log before |
| `follow.c`                    | The session following Spotify's cluster, and the player playing along (P12b)          |
| `web_session.c`               | The session's own Web API client: the PKCE token from ix/secrets, refreshed (P12b)     |
| `sign_in.c`                   | That token's renewal, which no stop cuts and the job waits for until home has it       |
| `session_part.c`              | What starts the session app on each PC, once its sign-in is in ix/secrets (P14)        |
| `budget.c`                    | The Web API's request budget: one pace, identical reads merged, 429s waited out (P14)  |
| `radio_next.c`, `keeper.c`    | The next radio when the playback runs out; the kept playlists (P14)                    |

### Concurrency model

Threads share the state behind its lock; nothing polls between them.

- **The loop** draws and handles the terminal's events between draws (ix/tui's native pane, or the
  console), and steps the page watcher and media controls.
- **Request workers** run the client's requests and update the state.
- **Cast threads** (the call for the session's stream, its time sync, the sound card's callback) and the
  visualization's analyzer.
- **Screen threads** keep the shared screen's call to the session's holder.
- **The CLI's thread** answers the subcommands run in this process, one at a time.

## Verifying changes

[TESTING.md](TESTING.md) is how to try a change without touching Nelson's music. Read it before
running spt or touching its window.

The build and tests are ix/builder's (README, Build and verify); CI is the C suite (topic `ci-c`).
Tests run against a recorded Web API and made-up sessions on a link of the test's own (`test/relay_test.c`); nothing
in a test calls Spotify, and fixtures are synthetic, never Nelson's data.

## Conventions

The world's C house rules (ix/c-checker and clang-tidy enforce them): every allocation through an
allocator, and tests leave nothing allocated; a switch over an enum lists every case with no
default; no pointer arithmetic; lines of 120 columns at most; non-static names prefixed `spt_`,
statics with a per-file prefix; the OS only in a file marked `// house: os`; the environment read
only through ix/platform's names; nothing sleeps outside ix/platform.

### Error handling

A call that can fail returns `STATUS enum status` and fills a `struct error`. At a long-running
loop's boundary, log and continue: one failure never ends the app.

### Logging

`spt_log(level, ...)`, never printf: its lines go to the log file and the logs page.

### Comments

- Reserve comments for non-obvious intent: invariants, ordering constraints, workarounds, edge cases.
- A header comment states the purpose and contract, and names the Rust it ports; implementation
  rationale belongs inline at the relevant line.
- A difference from the Rust is listed on the work package, and in the code where it matters.

## Keeping docs up to date

`README.md` and `docs/config.md` are the primary user-facing references. Update them on any user-visible change:

- **New feature / setting** — describe it in `README.md` (`Features`, `Configuration`, …); a setting is a field of `Settings` in `gen/save/save.proto`, with its default beside it (kb config-is-ix-source-not-config-repos).
- **Changed / removed behaviour** — update affected tables, command descriptions, and usage examples in both files.
- **New CLI subcommand** — document it under the CLI section of `README.md`.

Keep this `AGENTS.md` in sync when project structure, architecture, or conventions change significantly.

### Adding a new `Command`

1. Add it to `SPT_COMMANDS` in `src/command.h`, with its name and description.
2. Add a default keybinding in `src/config.c`'s keymap.
3. Update the command table in `README.md`.
4. Add it to the command palette's menu, `src/menu.yaml`.

## Writing PR descriptions

Base the description on the actual branch diff (`git diff master...<branch>`), not assumptions. Keep it clear and concise:

- **Summary** — 2-4 sentences: what problem the change solves and the approach. State the _why_ (the prior behaviour / bug) before the _what_.
- **Changes** — a bullet per logical change, each tagged with the affected module/file. Lead with the user-facing or architectural change, not mechanical edits.
- Prefer plain prose over filler; omit empty sections. Add a short **Notes** section only for non-obvious trade-offs or follow-ups.

Output the description as raw markdown in a fenced code block so it can be copied and pasted directly into the PR.
## Fork notes (ordos/spotify-player)

Spotify behaviors this fork depends on, each verified live (2026-10-23 to 10-25):

- **Spotify's own apps drop a bare track list.** `PUT /me/player/play` with `uris` on an
  official app returns 204 and plays nothing; `/me/player` then shows
  `currently_playing_type: unknown` and no item. Only the integrated player (librespot)
  plays one. A real playlist plays everywhere, which is why kept playlists exist.
- **librespot doesn't report plays** (librespot#913), so the integrated player's plays never
  reach the listening history. `play_report.rs` sends librespot-java's three events to
  `hm://event-service/v1/events` with method `POST`; `SEND`, librespot's public method,
  gets 404.
- **librespot keeps its old copy of a context it's told to play again**, so refilling a
  playlist and replaying its URI plays stale tracks. Adding songs ahead of the playing one
  and removing songs behind it are both picked up, by librespot and the official apps.
- **Playlists created through the API are public** whatever `public` says, on create and on
  update.
- **One broken playlist empties `/me/playlists`**: a page containing a playlist Spotify
  answers 502 for comes back with no items, so the library shows no playlists.
- **Recently played** keeps the last 50 plays, each with its context; skipped songs count.
- **A development-mode app has two limits**: the 30-second rate limit (waits of 4–29 s) and a
  quota shared by every development-mode app on the developer account, whose refusal body says
  `"reason": "QUOTA_EXCEEDED"`. Neither size is published. On 2026-10-26 a day of polling from
  three instances, then a publish whose restart burst the library load, earned a 68,401 s wait
  (about 19 h) on spt's app. The middleware now logs every refusal's body.
- **A Web API play of `uris` reaches the player under a placeholder context**,
  `spotify:webapi` (since 2026-11-17 also `spotify:webapi:<id>`), with the tracks inline.
  librespot 0.8.0 tries to resolve it, `context-resolve` answers 400, and the Web API returns
  403 "Restriction violated", so the radio (a song list) couldn't be resumed (SPT-41). The
  workspace patches in `vendor/librespot-connect`, 0.8.0 with only that fixed (it plays the
  inline tracks); drop the patch once a librespot release has librespot-org/librespot#1870.
- **ncspot's client ID accepts only `/ncspot_login`** as its redirect path (any loopback
  port); `/login` gets "redirect_uri: no matching configuration". Upstream still sends
  `/login` for the fallback client, which only shows on a first sign-in, since refreshing a
  cached token never checks the redirect URI.

Working on the fork:

- The session runs on the home cluster (SPT-35) from romaine-life/spt-session (SPT-42): its
  chart, its image (Snapcast, `run.sh`, and `stager.sh`, which stages the session release its
  `k8s/values.yaml` pins without restarting the pod) and the session's program, which takes this
  crate by tag. The stager checks the pinned release (its tag and commit, and the session
  binary's size and its SHA256 in `SHA256SUMS`), stages it, and restarts only the waiting
  slot, which takes over between songs. Nothing in ix reaches it: ix's PCs ask
  the PC the session is on, over their own link. It plays for the Rust release until P14's crossover.

- The repository lives on Forgejo (https://forgejo.romaine.life/ix/spotify-player,
  FORGEJO-3); GitHub is its push mirror, with Actions off. The repository has no workflows of
  its own.
- CI is pipeline-templates' C suite (topic `ci-c`) on every PR: the build and tests on Windows and
  Linux under the sanitizers, clang-tidy and the house checker. spt ships inside ix.exe; the
  installed `spotify_player.exe` stays the last Rust release until the world's birth.
- On Windows the cast's output follows the system's default output through Windows'
  default-device notice (`IMMNotificationClient`, ix/platform's audio watch, used in `src/cast_os.c`). cpal 0.16, the Rust's, only
  opens a fixed device, never a stream that follows the default. Polling the default was
  rejected by Nelson; so was a hand-written WASAPI sink.
- The home cast (decided 2026-10-25, OpenProject #71): spt on a PC has one mode. It never
  plays on its own; it attaches to the one session on the home cluster (romaine-life/spt-session), plays its
  audio in sync through Snapcast, and controls it through the session's relay. Only a PC with spt open
  is an output, and the session pauses when none plays it aloud. Kept playlists are a
  separate feature, and phones play only those.
- One screen (decided 2026-10-25, OpenProject #79): every PC shows the same screen, kept by
  the session (`screen/`), since Nelson is the only user and wants no drift between rooms.
  One PC at a time controls it, by his choice: the controller changes its own screen at once
  and sends it, and a locked PC takes control with space. Rejected: every PC sending commands
  to the session and drawing what comes back (consistent too, but each change waits on the
  session). The lock is plain text; a 🔒 emoji left a stray border character beside it.
- One Spotify sign-in (decided 2026-10-26, OpenProject #82): only the session talks to
  Spotify. Three instances polling `/me/player` every 5 s kept the account rate-limited all
  day. A PC sends its Web API requests, lyrics, radios and covers to the session's relay
  (`src/relay.c`, a call to the PC holding the session), which sends them on as its own; the session
  makes its playback from its player's events and pushes it to the PCs with the shared screen. A PC
  never signs in. spt-session's keeper runs in the slot that holds its relay's port, so only one slot
  keeps playlists.
- Our radio (decided 2026-10-26, OpenProject #86): spt is a radio built on Spotify, not a
  Spotify client. The PCs show only the radio: the session's own player while it plays, the
  saved session otherwise (`screen/` pushes it marked `left_off` when Spotify holds nothing
  for the session's player, as when Spotify drops the idle speaker). Spotify playing elsewhere,
  a phone say, changes nothing on screen. Play resumes the radio's song on the session's
  speaker, never on Spotify's active device. A PC's play asks the session to resume the radio
  (the relay's `/spt/resume`), so its resume logic applies wherever play is pressed.
- Spotify as a backend (decided 2026-10-27, OpenProject #88): spt is a home radio that uses
  Spotify as its backend, not a live Spotify player, so the library need not be current. The
  session keeps library answers on disk until a refresh (`R`) or until spt itself changes them
  (`client/budget.rs`), and sends every request under its own budget; a playlist edited on a phone
  shows in spt after a refresh. Don't make the library live again.
- Drive and follow (decided 2026-10-26, OpenProject #86): spt drives the session by default.
  The session follows on purpose (`F`), or when something else plays on its own speaker (a Jam),
  never because another device is active: on 10-27 Spotify's desktop app sitting paused on
  nelsonpc knocked the session into following after a handover, and `H` stopped meaning play
  here (`follow.rs`): it
  reads Spotify's connect-state pushes (`hm://connect-state/v1/cluster`, the dealer stream
  librespot's own spirc reads), so following costs no Web API calls, and the PCs show what
  Spotify plays while the radio stays put. Play takes control back. While following, Spotify
  playing inside the radio's playlist moves the radio's saved place (the catch-up). While
  following, a second player in the session (not a Connect device, so it never takes over;
  verified live 2026-10-26 against a playing phone) plays along with the followed device, so the
  PCs visualize it; it's silent on a PC until play here is switched on there. The keeper
  takes the radio's position from the session and never removes the radio's song: it had
  trimmed a half-played one by Spotify's listening history, leaving the saved place on nothing.
- The PCs' sync is snapclient's algorithm (`src/cast_sync.c`), timed from the sound card's callback
  timestamps (when the buffer reaches the speaker). WASAPI shared mode takes only the
  device's rate, so the 44.1 kHz stream is resampled to it on arrival (`src/cast_sync.c`).
- nelsonpc is the gaming PC: local builds run at four jobs (`-j 4`). The session's Linux build
  comes only from romaine-life/spt-session's release.

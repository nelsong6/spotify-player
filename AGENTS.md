# AGENTS.md

This file guides coding agents when working in this repository.

## Project Overview

`spotify-player` is a terminal Spotify client (requires Spotify Premium) written in Rust. In this fork it is a home radio with Spotify as its backend: read `docs/design.md` before designing a feature. It supports playback control, Spotify Connect, synced lyrics, desktop notifications, OS media controls, album art rendering, and a full CLI interface. In this fork every PC plays one shared session on the home cluster (the home cast; see Fork notes).

## Architecture

### Key modules in `spotify_player/src/`

| Module                        | Responsibility                                                              |
| ----------------------------- | --------------------------------------------------------------------------- |
| `lib.rs`                      | `run`, both programs' entry; wires threads/tasks; CLI parsing; logging init |
| `main.rs`                     | The client's `main`, which calls `run` (the session's is its package's)     |
| `state/`                      | Shared app state (`Arc<State>`): UI, player data, library caches, queue     |
| `state/model.rs`              | Core domain types: `Track`, `Album`, `Artist`, `Playlist`, `Playback`, etc. |
| `state/player.rs`             | `PlayerState`: current playback, devices, queue, progress estimation        |
| `state/data.rs`               | `AppData`: user library, TTL memory caches, file-cache persistence          |
| `state/ui/`                   | `UIState`: page history stack, popup state, key buffer, count prefix        |
| `client/mod.rs`               | `AppClient`: Spotify API calls, session management                          |
| `client/request.rs`           | `ClientRequest` / `PlayerRequest` enums (async message types)               |
| `client/handlers.rs`          | Tokio task: receives `ClientRequest`, dispatches API calls                  |
| `config/mod.rs`               | `Configs` loaded once into a `OnceLock`; read via `config::get_config()`    |
| `config/keymap.rs`            | Default keybindings and key sequence lookup                                 |
| `config/theme.rs`             | Theme definitions and style resolution                                      |
| `command.rs`                  | `Command` enum (all TUI commands), `Action` / `CommandOrAction`             |
| `key.rs`                      | `Key` / `KeySequence` types; vim-style key parsing (`C-x`, `M-x`)           |
| `event/mod.rs`                | crossterm input loop; routes events to page or popup handler                |
| `event/{page,popup}.rs`       | Key event dispatch per page / popup overlay                                 |
| `event/palette.rs`            | Command palette: opens fzt over `menu.yaml`, runs the picked entry          |
| `ui/mod.rs`                   | ratatui render loop; main layout dispatch                                   |
| `ui/{page,playback,popup}.rs` | Render functions for pages, playback bar, popups                            |
| `ui/palette.rs`               | Draws the command palette over the page from fzt's rows                     |
| `info.rs`, `ui/info.rs`       | The palette's info panel: CI's build stamps, this PC's install and checkout |
| `fzt.rs`                      | Loads home-sync's fzt (`fzt.dll`, `cmd/fztlib`) and wraps its JSON calls    |
| `keeper.rs`                   | The session's job of trimming played songs and refilling radio playlists    |
| `problem.rs`                  | What's wrong now, reported by the session and each PC, for the screen       |
| `ui/problems.rs`              | The red row at the top of the screen that says what's wrong                 |
| `relay/`                      | The session's relay: a PC's only way to Spotify, behind a key on the NAS    |
| `follow.rs`                   | Drive and follow: the session follows Spotify when something else drives it |
| `play_report.rs`              | Reports the session's plays to Spotify (feature-gated)                      |
| `history.rs`                  | The session's play history, a row per song in SQLite (feature-gated)        |
| `ui/streaming.rs`             | FFT audio visualizer: `Analyzer`, `VisBands`, visualization page            |
| `ui/ascii_cover.rs`           | ASCII album cover beside the bars, pulsing with the bass (feature-gated)    |
| `streaming.rs`                | The session's librespot player, its audio on stdout (feature-gated)         |
| `release.rs`                  | A PC restarts onto a new release (exit 75) when nothing plays               |
| `listeners.rs`                | Pauses the session when no PC plays it aloud (Snapcast's client list)       |
| `screen/`                     | One screen on every PC: the session keeps it, one PC at a time controls it  |
| `cast/`                       | A PC's side of the home cast: Snapcast client, clock sync, synced output    |
| `cli/`                        | Unix socket server and client for inter-process CLI commands                |
| `auth.rs`                     | OAuth scopes and librespot credential/session building                      |
| `media_control.rs`            | OS media key integration via `souvlaki` (feature-gated)                     |

### Concurrency model

Multiple OS threads communicate via `flume` channels and `Arc<State>`:

- **Event thread** — blocking `crossterm::event::read()` loop
- **UI thread** — poll-based ratatui render loop
- **Tokio runtime** — async tasks: client handler, socket listener, streaming
- **Player-event watcher** — polls librespot playback state, sends `ClientRequest`s
- **Media-control thread** — OS media key events (feature-gated)
- **Cast threads** (a PC) — the Snapcast connection, its time sync, the sound card's callback,
  and the visualization's analyzer
- **Screen threads** (a PC) — the shared screen's connection to the session, and its sender

Event/UI threads never call async functions directly. They send a `ClientRequest` over a `flume` channel; the async handler updates `Arc<State>`.

### Feature flags

| Feature                                                                                                                                 | Effect                                                   |
| --------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------- |
| `streaming`                                                                                                                             | The session: librespot player, the `session` subcommand  |
| `cast`                                                                                                                                  | A PC: plays the session from Snapcast, visualization     |
| `tui`                                                                                                                                   | The terminal UI: pages, keys, palette (part of `cast`)   |
| `media-control`                                                                                                                         | OS media key integration                                 |
| `image`                                                                                                                                 | Album art rendering                                      |
| `ascii-cover`                                                                                                                           | ASCII album cover in the visualization (default)         |
| `sixel`                                                                                                                                 | Sixel terminal image protocol (extends `image`)          |
| `pixelate`                                                                                                                              | Pixelated image rendering fallback (extends `image`)     |
| `notify`                                                                                                                                | Desktop notifications                                    |
| `fzf`                                                                                                                                   | Fuzzy search                                             |

Two programs, each its own workspace package built with plain defaults (as Snapcast ships snapserver and snapclient): the client, `spotify_player` (this crate's binary; default `cast` + `media-control` + `rustls-tls` + `ascii-cover`), which the PCs install; and the session, `spotify_player_session` (`spotify_player_session/`, a `main` that calls this crate's `run`), whose dependency on this crate turns on `rustls-tls` + `streaming` only, without `tui`, so the session's program holds no screen code and links no ALSA or D-Bus. The workspace's `default-members` is the client, so a plain `cargo build` builds it; `-p spotify_player_session` builds the session. Check and build each package on its own (`-p`): built together (`--workspace`), Cargo unifies their features into one build of this crate, so each program would carry the other's. Code that's the session's or a PC's alone lives in its own file (`relay/session.rs` and `relay/pc.rs`, `screen/session.rs` and `screen/pc.rs`, `client/session_side.rs` and `client/pc_side.rs`). CI distributes both builds through their Forgejo release. Gate feature-specific code with `#[cfg(feature = "...")]`.

## Verifying changes

[TESTING.md](TESTING.md) is how to try a change without touching Nelson's music (an
isolated instance on a throwaway tmux server), how to preview it for him, and how his
open window gets a new release. Read it before running spt or touching its window.

CI treats all warnings as errors. Before pushing, `pull-request check` runs what CI runs. By hand, each
package on its own, with its defaults:

```sh
cargo fmt --all                                                           # CI checks: cargo fmt --all -- --check
cargo clippy -j 4 -p spotify_player --all-targets -- -D warnings          # the client
cargo clippy -j 4 -p spotify_player_session --all-targets -- -D warnings  # the session
cargo test -j 4 -p spotify_player
cargo test -j 4 -p spotify_player_session
```

Code only one program uses is gated on its feature (`#[cfg(feature = "streaming")]` for the session's), so neither build warns about the other's dead code. Upstream's optional features lint with `cargo clippy -j 4 -p spotify_player --no-default-features --features streaming,cast,media-control,image,notify,fzf -- -D warnings`.

## Conventions

### Error handling

- Return `anyhow::Result<T>` from fallible functions.
- Add context with `.context("...")` / `.with_context(|| ...)`; early-exit with `anyhow::bail!("...")`.
- Format error chains with `{err:#}` (alternate Display), never `{err}`.
- At async task boundaries, log and continue — never let one failure crash a long-running task:
  ```rust
  if let Err(err) = do_something().await {
      tracing::error!("Failed to ...: {err:#}");
  }
  ```

### Logging

Use `tracing` exclusively — never `println!`, `eprintln!`, or the `log` crate.

```rust
tracing::info!("...");
tracing::error!("...: {err:#}");
tracing::debug!("{value:?}");
```

### Comments and doc comments

- Reserve comments for non-obvious intent: invariants, ordering constraints, workarounds, edge cases.
- Do not narrate the implementation. A doc comment states a type/function's purpose and contract (what callers need to know); leave the mechanics — which branch does what, field-by-field behaviour, control flow — to the code itself. Implementation rationale belongs in a focused inline comment at the relevant line, not in the doc comment.
- Keep comments concise and clear, avoid long paragraphs and try to keep comments up to date with code changes.

## Keeping docs up to date

`README.md` and `docs/config.md` are the primary user-facing references. Update them on any user-visible change:

- **New feature / config option** — describe it in `README.md` (`Features`, `Configuration`, …), document the field in `docs/config.md`, and update `examples/app.toml` if applicable.
- **Changed / removed behaviour** — update affected tables, command descriptions, and usage examples in both files.
- **New feature flag** — add it to the feature-flags table in `README.md`.
- **New CLI subcommand** — document it under the CLI section of `README.md`.

Keep `.github/copilot-instructions.md` and this `AGENTS.md` in sync when project structure, architecture, or conventions change significantly.

### Adding a new `Command`

1. Add the variant to `Command` in `command.rs` and update `Command::desc()`.
2. Add a default keybinding in `config/keymap.rs`.
3. Update the command table in `README.md`.
4. Add it to the command palette's default menu, `examples/menu.yaml` (and the shared
   `\\NelsonNAS\spt-config\menu.yaml`, which overrides it on the home PCs).

## Writing PR descriptions

Base the description on the actual branch diff (`git diff master...<branch>`), not assumptions. Keep it clear and concise:

- **Summary** — 2-4 sentences: what problem the change solves and the approach. State the _why_ (the prior behaviour / bug) before the _what_.
- **Changes** — a bullet per logical change, each tagged with the affected module/file. Lead with the user-facing or architectural change, not mechanical edits.
- Prefer plain prose over filler; omit empty sections. Add a short **Notes** section only for non-obvious trade-offs or follow-ups.

Output the description as raw markdown in a fenced code block so it can be copied and pasted directly into the PR.
## Fork notes (nelsong6/spotify-player)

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

- The session runs on the home cluster (SPT-35, `k8s/TAKEOVER.md`): `k8s/` is its chart and
  `k8s/image` its image (Snapcast, `run.sh`, and `stager.sh`, which stages the release
  `k8s/values.yaml` pins without restarting the pod). CI publishes complete Forgejo releases,
  starts the PCs' home-sync tasks, and proposes each release as a pin PR that merge-queue
  lands; the image is built again, and its pin moved, only when `k8s/image` changed. The stager checks the pinned release
  (its tag and commit, and the session binary's size and its SHA256 in `SHA256SUMS`), stages it, and restarts only the waiting
  slot, which takes over between songs. A change to `k8s/` outside `k8s/image`, or to Markdown, alone builds no spt and makes
  no release, so a docs change doesn't restart the PCs' windows. The PCs reach the session as `spt.home.romaine.life` on 1704, 1706 and 1707,
  k3s's service load balancer on the cluster's address.

- The repository lives on Forgejo (https://forgejo.romaine.life/nelsong6/spotify-player,
  FORGEJO-3); GitHub is its push mirror, with Actions off. CI is pipeline-templates' rust,
  release and cluster-service suites, set by its entry in pipeline-templates' `fleet.json`;
  the repository has no workflows of its own. Release assets are validated on PRs.
- CI's Windows and Linux build jobs run on PRs and master. Once every check passes, the release job publishes the exact source revision as `v0.25.1.N` (pipeline-templates' release-version, numbered on the upstream version in `spotify_player/Cargo.toml`; PR builds show `v0.25.1.N-prPR.RUN`), then home-sync installs the PCs and the pin PR moves the session.
- On Windows the cast's output follows the system's default output through Windows'
  default-device notice (`IMMNotificationClient`, in `cast/output.rs`). cpal 0.16 only
  opens a fixed device, never a stream that follows the default. Polling the default was
  rejected by Nelson; so was a hand-written WASAPI sink.
- The home cast (decided 2026-10-25, OpenProject #71): spt on a PC has one mode. It never
  plays on its own; it attaches to the one session on the home cluster (`k8s/`), plays its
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
  (`relay/`, port 1707), which sends them on as its own; the session asks for its playback
  only on its player's events and pushes it to the PCs over the screen connection. The relay
  takes only requests carrying `relay.key`, which the session keeps beside the saved session
  in the NAS's `spt` share, where only Nelson's account and the NAS admins can read it: a PC proves itself
  through his Windows login and never signs in. The keeper runs in the slot that holds the
  relay's port, so only one slot keeps playlists.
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
- The PCs' sync is snapclient's algorithm (`cast/stream.rs`), timed from cpal's callback
  timestamps (when the buffer reaches the speaker). WASAPI shared mode takes only the
  device's rate, so the 44.1 kHz stream is resampled to it on arrival (`cast/resample.rs`).
- To see the UI without touching the desktop or the music, run a test instance as
  TESTING.md's isolated check does: its own `-c`/`-C` folders, `client_port` and
  `session_file`, `cast_server` pointing at this PC, and `ONE_COPY_SCOPE` set (spt's
  terminal UI is one copy on a PC, FP-17), on a throwaway tmux server.
- nelsonpc is the gaming PC: local builds and Rust checks (`pull-request check` included) run at four
  jobs (`-j 4`). The session's Linux build comes only from CI's release build of the
  `spotify_player_session` package.

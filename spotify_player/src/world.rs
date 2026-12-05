//! The world this copy runs in (ATT-55): found by asking the worlds whether this process is
//! theirs (the language's `World::connect_caller`), never from an environment variable or a
//! world's name. Its move reaches the copy as a typed Moving (ordos.md 5.2, spt's move =
//! "message"), and the copy starts again on the new build when nothing plays.

#![cfg_attr(not(feature = "tui"), allow(dead_code))]

use std::sync::OnceLock;

/// The arguments this copy started with, for the restart.
static ARGS: OnceLock<Vec<String>> = OnceLock::new();

/// Remembers the arguments `run` was given.
pub fn started_with(args: &[std::ffi::OsString]) {
    let _ = ARGS.set(
        args.iter()
            .map(|a| a.to_string_lossy().into_owned())
            .collect(),
    );
}

/// Hands `target` (a link or a file) past the fence to the PC: the world this copy runs in
/// opens it outside every job it holds, as Explorer would, so the browser or editor is no
/// longer the world's and outlives spt's pane (kb ordos-windows-apps-handed-to-windows).
pub fn open_outside(target: &str) -> anyhow::Result<()> {
    let mine = at_language::World::connect_caller()?;
    mine.world.outside_open(at_language::OutsideOpen {
        program: Some(at_language::Program {
            argv: vec![target.to_string()],
            ..Default::default()
        }),
    })?;
    Ok(())
}

/// Listens, on a thread of its own, for the world's move to this copy, on one connection for
/// the world's life: the sessions role carries it across its own move, so its end means the
/// world is gone, which is logged once with what this copy no longer hears.
pub fn follow_moves(state: crate::state::SharedState) {
    std::thread::spawn(move || {
        let mine = match at_language::World::connect_caller() {
            Ok(mine) => mine,
            Err(e) => {
                tracing::info!("No world to hear ({e}): this copy hears no move");
                return;
            }
        };
        if mine.pane.is_none() {
            return;
        }
        let world = mine.world;
        let moves = match world.subscribe(at_language::Subscribe {
            events: vec![at_language::EventKind::EventMoving as i32],
            ..Default::default()
        }) {
            Ok(moves) => moves,
            Err(e) => {
                tracing::warn!(
                    "The world refused to tell this copy of its moves ({e}): it hears no move"
                );
                return;
            }
        };
        for event in moves {
            let Some(at_language::event::Event::Moving(m)) = event.event else {
                continue;
            };
            if m.role == "spt" {
                tracing::info!(
                    "The world is moving onto {}: restarting when nothing plays",
                    m.folder
                );
                state.moving(m.exe);
            }
        }
        tracing::warn!(
            "The world's connection ended, so its world is gone: this copy no longer hears the world's moves"
        );
    });
}

/// Starts this pane again on the build whose ordos.exe is `exe`, with the arguments this copy
/// started with: a typed `PaneRespawn` of the caller's pane, which ends this process.
pub fn respawn_onto(exe: &str) -> anyhow::Result<()> {
    let mine = at_language::World::connect_caller()?;
    let mut argv = vec![exe.to_string(), "spt".to_string()];
    argv.extend(ARGS.get().cloned().unwrap_or_default());
    mine.world.pane_respawn(at_language::PaneRespawn {
        target: Some(at_language::Target {
            target: Some(at_language::target::Target::Caller(at_language::Caller {})),
        }),
        kill: true,
        program: Some(at_language::Program {
            argv,
            ..Default::default()
        }),
    })?;
    // The world is ending this process.
    loop {
        std::thread::park();
    }
}

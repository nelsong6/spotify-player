//! Moving onto a new build: the world's move reaches the open copy as a typed Moving
//! (`world::follow_moves`, ordos.md 5.2), and the copy leaves when nothing plays, its pane
//! respawned from that build (`world::respawn_onto`).

use std::sync::atomic::{AtomicBool, Ordering};

/// Whether the world moves this copy, and whether it has started leaving for it
#[derive(Default)]
pub struct Release {
    ready: AtomicBool,
    leaving: AtomicBool,
    /// The build the world moves this copy onto: that build's ordos.exe, which this pane is
    /// respawned with once it leaves.
    moving: std::sync::Mutex<Option<String>>,
}

impl Release {
    /// The world's move reached this copy: it leaves now when nothing plays, else at the next
    /// stop or pause, and then starts again on the build whose ordos.exe is `exe`.
    pub fn moving(&self, exe: String, playing: bool) {
        *self.moving.lock().unwrap() = Some(exe);
        self.ready(playing);
    }

    fn ready(&self, playing: bool) {
        if !self.ready.swap(true, Ordering::SeqCst) && playing {
            tracing::info!(
                "The world is moving onto a new build: restarting onto it when playback stops"
            );
        }
        self.playback(playing);
    }

    /// The build the world moves this copy onto, if it does.
    pub fn moving_to(&self) -> Option<String> {
        self.moving.lock().unwrap().clone()
    }

    /// Told of the playback at each of its changes
    pub fn playback(&self, playing: bool) {
        if !playing
            && self.ready.load(Ordering::SeqCst)
            && !self.leaving.swap(true, Ordering::SeqCst)
        {
            tracing::info!("Restarting onto the new build: nothing is playing");
        }
    }

    /// Whether the UI is to end now for the new build
    pub fn leaving(&self) -> bool {
        self.leaving.load(Ordering::SeqCst)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const EXE: &str = r"C:\ordos\new\ordos.exe";

    #[test]
    fn without_the_move_nothing_restarts() {
        let release = Release::default();
        release.playback(true);
        release.playback(false);
        assert!(!release.leaving());
        assert_eq!(release.moving_to(), None);
    }

    #[test]
    fn the_move_while_nothing_plays_restarts_at_once() {
        let release = Release::default();
        release.moving(EXE.into(), false);
        assert!(release.leaving());
        assert_eq!(release.moving_to().as_deref(), Some(EXE));
    }

    #[test]
    fn the_move_while_playing_waits_for_the_stop() {
        let release = Release::default();
        release.moving(EXE.into(), true);
        assert!(!release.leaving());
        // a new song, a seek, a volume change: still playing
        release.playback(true);
        assert!(!release.leaving());
        release.playback(false);
        assert!(release.leaving());
    }

    #[test]
    fn the_move_twice_is_the_move_once() {
        let release = Release::default();
        release.moving(EXE.into(), true);
        release.moving(EXE.into(), true);
        assert!(!release.leaving());
        release.playback(false);
        assert!(release.leaving());
    }

    #[test]
    fn once_leaving_a_resume_does_not_take_it_back() {
        let release = Release::default();
        release.moving(EXE.into(), false);
        release.playback(true);
        assert!(release.leaving());
    }
}

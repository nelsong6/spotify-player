//! Moving onto a new release (AHT-231): at-update runs `spotify_player release-ready` once the
//! release is installed, and the open copy exits with [`RESTART_EXIT_CODE`] when nothing plays,
//! which at-tmux answers by starting the pane again on the new release.

use std::sync::atomic::{AtomicBool, Ordering};

/// The exit code at-tmux relaunches a pane on at once (`EX_TEMPFAIL`)
pub const RESTART_EXIT_CODE: i32 = 75;

/// Whether a release waits for this copy, and whether it has started leaving for it
#[derive(Default)]
pub struct Release {
    ready: AtomicBool,
    leaving: AtomicBool,
}

impl Release {
    /// A release is installed. Leaves now when nothing plays, else at the next stop or pause.
    pub fn ready(&self, playing: bool) {
        if !self.ready.swap(true, Ordering::SeqCst) && playing {
            tracing::info!("A new release is ready: restarting onto it when playback stops");
        }
        self.playback(playing);
    }

    /// Told of the playback at each of its changes
    pub fn playback(&self, playing: bool) {
        if !playing
            && self.ready.load(Ordering::SeqCst)
            && !self.leaving.swap(true, Ordering::SeqCst)
        {
            tracing::info!(
                "Restarting onto the new release (exit {RESTART_EXIT_CODE}): nothing is playing"
            );
        }
    }

    /// Whether the UI is to end now for the new release
    pub fn leaving(&self) -> bool {
        self.leaving.load(Ordering::SeqCst)
    }

    /// The process's exit code when its UI ends
    pub fn exit_code(&self) -> i32 {
        if self.leaving() {
            RESTART_EXIT_CODE
        } else {
            0
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn without_the_word_nothing_restarts() {
        let release = Release::default();
        release.playback(true);
        release.playback(false);
        assert!(!release.leaving());
        assert_eq!(release.exit_code(), 0);
    }

    #[test]
    fn the_word_while_nothing_plays_restarts_at_once() {
        let release = Release::default();
        release.ready(false);
        assert!(release.leaving());
        assert_eq!(release.exit_code(), RESTART_EXIT_CODE);
    }

    #[test]
    fn the_word_while_playing_waits_for_the_stop() {
        let release = Release::default();
        release.ready(true);
        assert!(!release.leaving());
        // a new song, a seek, a volume change: still playing
        release.playback(true);
        assert!(!release.leaving());
        assert_eq!(release.exit_code(), 0);
        release.playback(false);
        assert!(release.leaving());
        assert_eq!(release.exit_code(), RESTART_EXIT_CODE);
    }

    #[test]
    fn the_word_twice_is_the_word_once() {
        let release = Release::default();
        release.ready(true);
        release.ready(true);
        assert!(!release.leaving());
        release.playback(false);
        assert!(release.leaving());
    }

    #[test]
    fn once_leaving_a_resume_does_not_take_it_back() {
        let release = Release::default();
        release.ready(false);
        release.playback(true);
        assert!(release.leaving());
    }
}

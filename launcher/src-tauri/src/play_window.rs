//! The launcher's window while a game plays (core session.rs): out of the way once the game's
//! window shows frames, back when the player quits or the game ends. Hidden, never minimised:
//! Wayland does not let a program bring back a window it minimised itself.

use std::sync::{Arc, Mutex};

use tauri::{AppHandle, Runtime};

/// The plays that hid the window now; it comes back when the last one is over.
static HIDING: Mutex<usize> = Mutex::new(0);

/// Where one play is.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
enum Phase {
    /// The game is starting: its window shows nothing yet.
    #[default]
    Starting,
    /// The game's window shows frames and the launcher is hidden for it.
    Hiding,
    /// The player quit or the game ended: nothing hides the launcher for this play again.
    Over,
}

/// One play's part in hiding the window.
#[derive(Clone, Default)]
pub struct Play {
    phase: Arc<Mutex<Phase>>,
}

impl Play {
    /// The game's window shows frames: the launcher's window hides. A line read after the game
    /// quit or ended (its output is read on threads of its own) changes nothing.
    pub fn step_aside<R: Runtime>(&self, app: &AppHandle<R>) {
        if self.shown(&HIDING) {
            hide(app);
        }
    }

    /// The player quit or the game ended: the window comes back if this play hid it.
    pub fn come_back<R: Runtime>(&self, app: &AppHandle<R>) {
        if self.over(&HIDING) {
            show(app);
        }
    }

    /// Counts this play's "shown" in `hiding`; true when the window is to hide now.
    fn shown(&self, hiding: &Mutex<usize>) -> bool {
        let mut phase = self.phase.lock().unwrap();
        if *phase != Phase::Starting {
            return false;
        }
        *phase = Phase::Hiding;
        let mut hiding = hiding.lock().unwrap();
        *hiding += 1;
        // Only the first play hides it; the others are counted.
        *hiding == 1
    }

    /// Ends this play in `hiding`; true when the window is to come back now.
    fn over(&self, hiding: &Mutex<usize>) -> bool {
        let mut phase = self.phase.lock().unwrap();
        if std::mem::replace(&mut *phase, Phase::Over) != Phase::Hiding {
            return false;
        }
        let mut hiding = hiding.lock().unwrap();
        *hiding = hiding.saturating_sub(1);
        // Another play still shows its game.
        *hiding == 0
    }
}

/// macOS: a click on the Dock's icon while the window is hidden for a game brings it back.
#[cfg(target_os = "macos")]
pub fn reopen<R: Runtime>(app: &AppHandle<R>) {
    if *HIDING.lock().unwrap() > 0 {
        show(app);
    }
}

/// Hides the launcher's window (and, on macOS, the app).
#[cfg(desktop)]
fn hide<R: Runtime>(app: &AppHandle<R>) {
    use tauri::Manager;
    let Some(window) = app.get_webview_window("main") else { return };
    // Windows: WebView2 keeps drawing in a hidden window unless the webview itself is hidden.
    #[cfg(windows)]
    let _ = window.as_ref().hide();
    // macOS: the whole app, so that the Dock and the app switcher go to the game.
    #[cfg(target_os = "macos")]
    let _ = app.hide();
    let _ = window.hide();
}

/// Shows the launcher's window again, in front, also when the player had minimised it.
#[cfg(desktop)]
fn show<R: Runtime>(app: &AppHandle<R>) {
    use tauri::Manager;
    let Some(window) = app.get_webview_window("main") else { return };
    #[cfg(target_os = "macos")]
    let _ = app.show();
    #[cfg(windows)]
    let _ = window.as_ref().show();
    let _ = window.show();
    let _ = window.unminimize();
    let _ = window.set_focus();
}

// On Android the game is an activity in a task of its own: the launcher's window stays as it is.
#[cfg(mobile)]
fn hide<R: Runtime>(_app: &AppHandle<R>) {}

#[cfg(mobile)]
fn show<R: Runtime>(_app: &AppHandle<R>) {}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hides_once_and_comes_back_once() {
        let hiding = Mutex::new(0);
        let play = Play::default();
        assert!(play.shown(&hiding));
        assert!(!play.shown(&hiding));
        // "leaving", then the end of the job.
        assert!(play.over(&hiding));
        assert!(!play.over(&hiding));
        assert_eq!(*hiding.lock().unwrap(), 0);
    }

    #[test]
    fn a_late_shown_line_does_not_hide() {
        let hiding = Mutex::new(0);
        let play = Play::default();
        // A game that crashed before it showed anything: its end shows nothing either.
        assert!(!play.over(&hiding));
        assert!(!play.shown(&hiding));
        assert_eq!(*hiding.lock().unwrap(), 0);
    }

    #[test]
    fn the_last_of_two_plays_brings_it_back() {
        let hiding = Mutex::new(0);
        let (first, second) = (Play::default(), Play::default());
        assert!(first.shown(&hiding));
        assert!(!second.shown(&hiding));
        assert!(!first.over(&hiding));
        assert!(second.over(&hiding));
    }
}

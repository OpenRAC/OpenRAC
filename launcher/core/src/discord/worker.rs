//! The thread that keeps Discord's presence up to date.
//!
//! Discord can take seconds to answer and takes few updates, so nothing that changes the presence
//! waits for it or counts them: each change goes to one thread, in order, and the thread sends the
//! newest presence when the limit allows. What was overtaken while it waited is never sent.

use std::collections::VecDeque;
use std::sync::mpsc::{Receiver, RecvTimeoutError, Sender};
use std::time::{Duration, Instant};

use super::{now_sec, DiscordIpc, DiscordStatus, GameLog};

/// Discord takes five updates of a status in twenty seconds (its gateway's limit, which its own
/// client keeps for the programs on the socket) and drops the rest.
const UPDATES: usize = 5;
const WINDOW: Duration = Duration::from_secs(20);

/// When the last updates were sent, to keep inside the limit.
#[derive(Default)]
struct Limit {
    sent: VecDeque<Instant>,
}

impl Limit {
    /// How long from `now` until another update may be sent; zero when it may.
    fn wait(&self, now: Instant) -> Duration {
        if self.sent.len() < UPDATES {
            return Duration::ZERO;
        }
        (self.sent[0] + WINDOW).saturating_duration_since(now)
    }

    /// Notes an update sent at `now`.
    fn note(&mut self, now: Instant) {
        if self.sent.len() == UPDATES {
            self.sent.pop_front();
        }
        self.sent.push_back(now);
    }
}

/// A change of what the presence shows.
enum Change {
    /// The settings: whether it is shown at all, and the Discord application it is shown as.
    Settings { enabled: bool, client_id: String },
    /// What the launcher does now.
    Status(DiscordStatus),
    /// What the running game logged.
    Log(GameLog),
    /// The game ended.
    EndPlay,
}

/// The presence, as the launcher's commands change it. Each call returns at once.
#[derive(Clone)]
pub struct Presence {
    changes: Sender<Change>,
}

impl Presence {
    /// Starts the thread, showing the launcher idle since now when `enabled`.
    pub fn start(enabled: bool, client_id: String) -> Self {
        let (changes, received) = std::sync::mpsc::channel();
        let app_start = now_sec();
        let presence = Self { changes };

        presence.settings(enabled, client_id.clone());
        presence.status(DiscordStatus::Idle);
        let started = std::thread::Builder::new()
            .name("discord".into())
            .spawn(move || run(DiscordIpc::new(client_id), app_start, &received));
        if let Err(e) = started {
            eprintln!("[discord-rpc] no thread: {e}");
        }
        presence
    }

    /// The settings as saved: switched off, the presence is cleared at once; switched on, what
    /// there is to show is shown.
    pub fn settings(&self, enabled: bool, client_id: String) {
        self.change(Change::Settings { enabled, client_id });
    }

    pub fn status(&self, status: DiscordStatus) {
        self.change(Change::Status(status));
    }

    /// What a line of the running game's log said ([`super::read_game_log`]).
    pub fn game_log(&self, log: GameLog) {
        self.change(Change::Log(log));
    }

    /// A play job ended: what its game logged is forgotten and the launcher is shown again.
    pub fn end_play(&self) {
        self.change(Change::EndPlay);
    }

    /// A thread that is gone shows nothing, so there is nobody to tell.
    fn change(&self, change: Change) {
        let _ = self.changes.send(change);
    }
}

/// Takes the changes until the launcher lets go of the presence.
fn run(mut ipc: DiscordIpc, app_start: u64, changes: &Receiver<Change>) {
    let mut limit = Limit::default();
    let mut enabled = false;
    // Whether what Discord shows is older than what there is to show.
    let mut waiting = false;

    loop {
        let next = if waiting && enabled {
            changes.recv_timeout(limit.wait(Instant::now()))
        } else {
            changes.recv().map_err(|_| RecvTimeoutError::Disconnected)
        };

        match next {
            Ok(Change::Settings { enabled: on, client_id }) => {
                // Switched off, it goes away whatever the limit says.
                if enabled && !on {
                    let _ = ipc.clear();
                    limit.note(Instant::now());
                }
                waiting |= (on && !enabled) | ipc.set_client_id(client_id);
                enabled = on;
            }
            Ok(Change::Status(status)) => {
                ipc.set_status(status, app_start);
                waiting = true;
            }
            Ok(Change::Log(log)) => waiting |= ipc.on_game_log(log),
            Ok(Change::EndPlay) => {
                ipc.end_play(app_start);
                waiting = true;
            }
            Err(RecvTimeoutError::Timeout) => {
                waiting = false;
                // Nothing is sent while no Discord answers, and the limit is for what is.
                if ipc.show().is_ok() {
                    limit.note(Instant::now());
                }
            }
            Err(RecvTimeoutError::Disconnected) => return,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn five_updates_go_at_once_and_the_sixth_waits_for_the_first() {
        let mut limit = Limit::default();
        let start = Instant::now();

        for second in 0..5 {
            let now = start + Duration::from_secs(second);
            assert_eq!(limit.wait(now), Duration::ZERO);
            limit.note(now);
        }
        // The first was sent at 0 seconds, so the window is free again at 20.
        assert_eq!(limit.wait(start + Duration::from_secs(5)), Duration::from_secs(15));
        assert_eq!(limit.wait(start + Duration::from_secs(20)), Duration::ZERO);
        limit.note(start + Duration::from_secs(20));
        // The second was sent at 1 second.
        assert_eq!(limit.wait(start + Duration::from_secs(20)), Duration::from_secs(1));
    }
}

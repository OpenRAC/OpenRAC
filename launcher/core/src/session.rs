//! A play the launcher started, and the two lines the game writes about it on stderr
//! (docs/port/LAUNCHER_SESSION.md, port/platform/launcher_session.h): "shown" once its window
//! shows frames, when the launcher hides, and "leaving" when the player quits, when it comes back.
//! The game's exit is the last word: a game that crashes writes no "leaving".

use std::hash::{BuildHasher, Hasher};

/// The protocol the launcher speaks; a game that speaks another ignores the session.
pub const PROTOCOL: u32 = 1;

/// What the game's lines start with.
const PREFIX: &str = "openrac-session: ";

/// One of the game's lines about the session.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mark {
    /// The game's window shows frames: the launcher steps aside.
    Shown,
    /// The player quit: the launcher comes back before the game's window closes.
    Leaving,
}

/// A new session id: 16 hex digits, different for each play.
pub fn new_id() -> String {
    // RandomState is seeded at random for each one; the time and the process make it differ more.
    let mut hasher = std::collections::hash_map::RandomState::new().build_hasher();
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
    hasher.write_u128(now.as_nanos());
    hasher.write_u32(std::process::id());
    format!("{:016x}", hasher.finish())
}

/// What the game is given for session `id`: the session, and the launcher's process, which the
/// game lets take the focus back when it quits.
pub fn env(id: &str, launcher_pid: u32) -> Vec<(String, String)> {
    vec![
        ("OPENRAC_SESSION".to_string(), format!("{id}:{PROTOCOL}")),
        ("OPENRAC_LAUNCHER_PID".to_string(), launcher_pid.to_string()),
    ]
}

/// The mark in one line of the game's output for session `id`, or None. The log puts its level
/// before the text (`[info] openrac-session: shown <id>`); a line for another session is no mark.
pub fn read(line: &str, id: &str) -> Option<Mark> {
    let (_, rest) = line.split_once(PREFIX)?;
    let (event, line_id) = rest.trim_end().split_once(' ')?;
    if line_id != id {
        return None;
    }
    match event {
        "shown" => Some(Mark::Shown),
        "leaving" => Some(Mark::Leaving),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_the_games_lines() {
        assert_eq!(read("[info] openrac-session: shown ab12", "ab12"), Some(Mark::Shown));
        assert_eq!(read("[info] openrac-session: leaving ab12\r", "ab12"), Some(Mark::Leaving));
    }

    #[test]
    fn other_lines_are_no_mark() {
        assert_eq!(read("[info] openrac-session: shown other", "ab12"), None);
        assert_eq!(read("[info] openrac-session: shown ab123", "ab12"), None);
        assert_eq!(read("[info] openrac-session: started ab12", "ab12"), None);
        assert_eq!(read("[info] level 1 loaded", "ab12"), None);
        assert_eq!(read("[info] openrac-session: shown", "ab12"), None);
    }

    #[test]
    fn ids_are_plain_and_new() {
        let (a, b) = (new_id(), new_id());
        assert_eq!(a.len(), 16);
        assert!(a.chars().all(|c| c.is_ascii_hexdigit()));
        assert_ne!(a, b);
    }

    #[test]
    fn env_names_the_protocol() {
        let env = env("ab12", 42);
        assert!(env.contains(&("OPENRAC_SESSION".to_string(), "ab12:1".to_string())));
        assert!(env.contains(&("OPENRAC_LAUNCHER_PID".to_string(), "42".to_string())));
    }
}

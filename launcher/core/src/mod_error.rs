//! The one error type of the mod hub (index.rs, resolver.rs, index_apply.rs, deeplink.rs): what
//! went wrong, which mod, and the one action the page can offer for it. The rest of the launcher
//! keeps `Result<_, String>`; `From<String>` lets this meet that code.
//!
//! The page words each kind and action itself (src/lib/modsText.ts): `detail` is for the log and a
//! "Copy details" box, never the headline.

use serde::{Deserialize, Serialize};

/// The error classes of the mod hub (the plan's taxonomy): each is handled its own way.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub enum ModErrorKind {
    /// Offline, a timeout, GitHub down: try again, or use the cached list.
    Transient,
    /// A signature or a hash that does not match: never retried or bypassed.
    UpstreamBad,
    /// A conflict, no fitting version, the game running: the player can fix it.
    UserFixable,
    /// An unknown mod, a release that went away.
    NotFound,
    /// A file that is not a mod, or a mod whose files are broken: its author's to fix.
    BadMod,
    /// No space left to install it.
    DiskFull,
    /// Windows keeps a file of the mod busy: the game or another program has it open.
    FileInUse,
    /// The system does not let the launcher write its files.
    NoAccess,
    /// Something the launcher got wrong.
    Bug,
}

impl ModErrorKind {
    /// Whether the same install can work a moment later: a bad file or a mod that does not fit
    /// never does.
    pub fn can_retry(self) -> bool {
        matches!(
            self,
            ModErrorKind::Transient
                | ModErrorKind::DiskFull
                | ModErrorKind::FileInUse
                | ModErrorKind::NoAccess
                | ModErrorKind::Bug
        )
    }
}

/// The kind of a system error a sentence ends with (`... (os error 28)`), or None. Its number is
/// read, not its words: Windows says those in the player's language.
fn system_error(lower: &str, windows: bool) -> Option<ModErrorKind> {
    if lower.contains("no space left") || lower.contains("enospc") {
        return Some(ModErrorKind::DiskFull);
    }
    let (_, rest) = lower.split_once("(os error ")?;
    let code: u32 = rest.split_once(')')?.0.parse().ok()?;
    match (windows, code) {
        (true, 39 | 112) | (false, 28 | 122) => Some(ModErrorKind::DiskFull),
        // 5 (access denied) is also what a loaded library answers to a rename.
        (true, 5 | 32 | 33) => Some(ModErrorKind::FileInUse),
        (false, 1 | 13 | 30) => Some(ModErrorKind::NoAccess),
        _ => None,
    }
}

/// What the sentences of a mod or an address the player can do something about hold: shown as
/// they are.
const PLAYER_FIXABLE: [&str; 18] = [
    "for another game",
    "doesn't work with your disc",
    "this mod has no ",
    "don't work on this system",
    "needs a newer openrac",
    "made for an older openrac",
    "no release yet",
    "no release has this map",
    "must be named",
    "is installed from a release",
    "has no library built",
    "is not a .zip or a folder",
    "repository's address",
    "address of a repository",
    "repository's main page",
    "repository is private",
    "needs git",
    "let it update first",
];

/// What the sentences of a broken mod, or of a file that is none, hold.
const BAD_MOD: [&str; 14] = [
    "openrac-mod.json",
    "sha256sums",
    "the .zip ",
    "is not a .zip",
    "not an openrac mod",
    "it does not hold",
    "it is not installed",
    "is not installed",
    "is a data pack, not",
    "not the mod described",
    "too large to be",
    "archive is empty",
    "is a link: a mod holds",
    "larger than the launcher takes",
];

/// The one fix a page offers next to an error.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase", tag = "type")]
pub enum ModAction {
    Retry,
    UseCached,
    /// No version fits this launcher's mod interface, but one fits the dev build's.
    SwitchToDev,
    /// The mod needs the dev build: the newest version that fits this one.
    UseStableVersion {
        id: String,
        version: String,
    },
    /// Turn `replace` off and install `with` in its place.
    ReplaceConflict {
        replace: String,
        with: String,
    },
    TurnOff {
        ids: Vec<String>,
    },
    CloseGame,
    /// Open the mod's issue tracker with the details filled in.
    Report {
        url: String,
    },
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct ModError {
    pub kind: ModErrorKind,
    pub mod_id: Option<String>,
    /// The technical reason, for the log and "Copy details".
    pub detail: String,
    pub action: Option<ModAction>,
}

impl ModError {
    pub fn new(kind: ModErrorKind, detail: impl Into<String>) -> ModError {
        ModError { kind, mod_id: None, detail: detail.into(), action: None }
    }

    pub fn for_mod(mut self, id: &str) -> ModError {
        self.mod_id = Some(id.to_string());
        self
    }

    pub fn with(mut self, action: ModAction) -> ModError {
        self.action = Some(action);
        self
    }

    /// An error from older code that says only a sentence: sorted by what it says, so a failed
    /// download can be retried and a bad hash is never.
    pub fn from_text(text: &str) -> ModError {
        let lower = text.to_ascii_lowercase();
        let says = |words: &[&str]| words.iter().any(|w| lower.contains(w));
        if let Some(kind) = system_error(&lower, cfg!(windows)) {
            ModError::new(kind, text).with(ModAction::Retry)
        } else if says(&["sha-256", "signature", "not the file"]) {
            ModError::new(ModErrorKind::UpstreamBad, text)
        } else if lower.starts_with("github's limit") || lower.starts_with("github asked the launcher to slow down") {
            // GitHub's rate limit (remote::http_error): the sentence says when to try again.
            ModError::new(ModErrorKind::UserFixable, text).with(ModAction::Retry)
        } else if says(&PLAYER_FIXABLE) {
            ModError::new(ModErrorKind::UserFixable, text)
        } else if says(&["could not be fetched", "curl", "timed out"]) {
            ModError::new(ModErrorKind::Transient, text).with(ModAction::Retry)
        } else if says(&["not found", "has no release", "holds no mod", "has no mod in", "has no branch", "went away"])
        {
            ModError::new(ModErrorKind::NotFound, text)
        } else if says(&BAD_MOD) {
            ModError::new(ModErrorKind::BadMod, text)
        } else {
            ModError::new(ModErrorKind::Bug, text)
        }
    }
}

impl std::fmt::Display for ModError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match &self.mod_id {
            Some(id) => write!(f, "{id}: {}", self.detail),
            None => f.write_str(&self.detail),
        }
    }
}

impl From<String> for ModError {
    fn from(text: String) -> ModError {
        ModError::from_text(&text)
    }
}

impl From<&str> for ModError {
    fn from(text: &str) -> ModError {
        ModError::from_text(text)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn old_errors_are_sorted_by_what_they_say() {
        let hash = ModError::from("x.zip is not the file the release lists (its SHA-256 differs)".to_string());
        assert_eq!(hash.kind, ModErrorKind::UpstreamBad);
        assert_eq!(hash.action, None, "a bad hash is never retried");
        let net = ModError::from("https://x could not be fetched (timeout)");
        assert_eq!((net.kind, net.action), (ModErrorKind::Transient, Some(ModAction::Retry)));
        assert_eq!(ModError::from("https://x: not found").kind, ModErrorKind::NotFound);
        for limit in [
            "GitHub's limit of 60 requests an hour from this network is used up; try again in 12 minutes",
            "GitHub asked the launcher to slow down; try again in a minute",
        ] {
            let e = ModError::from(limit);
            assert_eq!((e.kind, e.action), (ModErrorKind::UserFixable, Some(ModAction::Retry)), "{limit}");
        }
        assert_eq!(ModError::from("something odd").kind, ModErrorKind::Bug);
    }

    #[test]
    fn a_mod_for_another_disc_or_computer_says_why() {
        for text in [
            "This mod doesn't work with your disc (PAL). It needs: NTSC-U.",
            "This mod is for another game.",
            "This mod has no Android version. It is made for: Linux, Windows.",
            "Mods that run code don't work on this system.",
            "This mod needs a newer OpenRAC. Update the launcher (it needs mod interface 1.99, yours is 1.1).",
            "No release yet: a native mod is installed built, from a release.",
            "Its release has m-v1.0.0-android-arm64.zip, which must be named m-1.0.0-android-arm64.zip: no \"v\" before the version.",
        ] {
            let e = ModError::from(text);
            assert_eq!(e.kind, ModErrorKind::UserFixable, "{text}");
            assert_eq!(e.detail, text);
        }
    }

    #[test]
    fn a_broken_mod_is_not_the_launchers_bug() {
        for text in [
            "there is no openrac-mod.json at its top: it is not an OpenRAC mod",
            "/home/me/a.zip is not a .zip (invalid Zip archive)",
            "The release has no SHA256SUMS: a.zip cannot be checked, so it is not installed.",
            "Seeker Fix names a library it does not hold (lib/a.so)",
        ] {
            let e = ModError::from(text);
            assert_eq!((e.kind, e.action), (ModErrorKind::BadMod, None), "{text}");
        }
        assert!(!ModErrorKind::BadMod.can_retry() && !ModErrorKind::UserFixable.can_retry());
    }

    #[test]
    fn a_system_error_is_read_by_its_number() {
        for (text, windows, kind) in [
            ("c:\\mods\\m: odmowa dostępu. (os error 5)", true, Some(ModErrorKind::FileInUse)),
            ("c:\\mods\\m: in use (os error 32)", true, Some(ModErrorKind::FileInUse)),
            ("c:\\mods\\m: full (os error 112)", true, Some(ModErrorKind::DiskFull)),
            ("/mods/m: no room (os error 28)", false, Some(ModErrorKind::DiskFull)),
            ("/mods/m: permission denied (os error 13)", false, Some(ModErrorKind::NoAccess)),
            ("/mods/m: input/output error (os error 5)", false, None),
            (
                "the download failed: write failed: enospc (no space left on device)",
                false,
                Some(ModErrorKind::DiskFull),
            ),
            ("something odd", false, None),
        ] {
            assert_eq!(system_error(text, windows), kind, "{text}");
        }
    }

    #[test]
    fn it_reads_as_json_the_page_can_act_on() {
        let e = ModError::new(ModErrorKind::UserFixable, "conflict")
            .for_mod("lock-strafe")
            .with(ModAction::ReplaceConflict { replace: "classic-controls".into(), with: "lock-strafe".into() });
        let json = serde_json::to_value(&e).unwrap();
        assert_eq!(json["kind"], "userFixable");
        assert_eq!(json["modId"], "lock-strafe");
        assert_eq!(json["action"]["type"], "replaceConflict");
        assert_eq!(e.to_string(), "lock-strafe: conflict");
    }
}

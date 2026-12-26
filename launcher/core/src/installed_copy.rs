//! The games an installed launcher carries, played from a checkout that has not built them.
//!
//! A checkout builds each game from source (tools/build_port.py: CMake and a C compiler, Visual
//! Studio on Windows), which takes long. When the launcher installed on the same computer
//! (tools/bundle_standalone.py's copy) carries a game built from what the checkout has now, the
//! checkout's launcher plays that game instead, as the installed launcher would, with no compiler to
//! install.
//!
//! "What the checkout has now": the game's decompilation and everything else it is built from
//! (port_build::BUILT_FROM, and the extractor, which writes the levels the game reads) are the same
//! in the checkout's working tree as at the copy's commit. A checkout with a current build of its
//! own plays that one.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

use crate::actions::{Action, ActionFile};
use crate::port_build;

/// The installed launcher's copy of OpenRAC on this computer, if there is one: the folder its
/// installer put the resources in (tauri.conf.json "productName", bundle "resources").
pub fn find() -> Option<PathBuf> {
    places().into_iter().find(|dir| is_copy(dir))
}

fn places() -> Vec<PathBuf> {
    const NAME: &str = "OpenRAC Launcher";
    let mut out = Vec::new();
    if let Some(dir) = std::env::var_os("OPENRAC_INSTALLED_COPY") {
        out.push(PathBuf::from(dir));
    }
    // The tests read the checkout's actions as it has them, whatever is installed on the machine.
    if cfg!(test) {
        return out;
    }
    if cfg!(windows) {
        // NSIS's install for the user, then for every user (NSIS and MSI).
        for var in ["LOCALAPPDATA", "ProgramFiles"] {
            if let Some(dir) = std::env::var_os(var) {
                out.push(PathBuf::from(dir).join(NAME).join("openrac"));
            }
        }
    } else if cfg!(target_os = "macos") {
        let app = format!("{NAME}.app/Contents/Resources/openrac");
        out.push(Path::new("/Applications").join(&app));
        if let Some(home) = std::env::var_os("HOME") {
            out.push(PathBuf::from(home).join("Applications").join(&app));
        }
    } else {
        // The .deb's and .rpm's place for the resources.
        out.push(Path::new("/usr/lib").join(NAME).join("openrac"));
    }
    out
}

fn is_copy(dir: &Path) -> bool {
    dir.join("STANDALONE").is_file() && dir.join(crate::actions::FILE).is_file()
}

/// The commit the copy was put together from (its STANDALONE file's `commit:` line).
pub fn commit(copy: &Path) -> Option<String> {
    let text = std::fs::read_to_string(copy.join("STANDALONE")).ok()?;
    text.lines().find_map(|line| {
        let sha = line.strip_prefix("commit:")?.trim();
        (sha.len() == 40 && sha.bytes().all(|b| b.is_ascii_hexdigit())).then(|| sha.to_string())
    })
}

/// What the game reads besides what it is built from: the levels' format (the checkout's extractor
/// writes the levels the copy's game will draw).
const READ_FROM: &[&str] = &["extractor"];

/// How long an answer of `same_inputs` is kept: the library asks on every refresh, and the working
/// tree can change between two.
const KEEP: Duration = Duration::from_secs(30);

/// Whether the checkout at `root` has, in its working tree, what game `game` (`rac3-pal`) is built
/// from and reads as at commit `commit`. False when git cannot tell (no git, a commit the checkout
/// does not have).
fn same_inputs(root: &Path, game: &str, commit: &str) -> bool {
    type Key = (PathBuf, String, String);
    static SEEN: OnceLock<Mutex<HashMap<Key, (Instant, bool)>>> = OnceLock::new();
    let key = (root.to_path_buf(), game.to_string(), commit.to_string());
    if let Some(&(at, same)) = SEEN.get_or_init(Default::default).lock().unwrap().get(&key) {
        if at.elapsed() < KEEP {
            return same;
        }
    }
    let family = game.split('-').next().unwrap_or(game);
    let mut cmd = crate::detect::quiet(Path::new("git"));
    // A submodule counts by the commit checked out in it, not by edits inside it.
    cmd.arg("-C").arg(root).args(["diff", "--quiet", "--ignore-submodules=dirty", commit, "--"]);
    cmd.arg(format!("games/{family}"));
    cmd.args(port_build::BUILT_FROM).args(READ_FROM);
    let same = crate::detect::run(cmd, Duration::from_secs(20)).is_ok();
    SEEN.get_or_init(Default::default).lock().unwrap().insert(key, (Instant::now(), same));
    same
}

/// `file` (the checkout's actions at `root`) with each version whose game the installed `copy`
/// carries and the checkout has not built (or built before a change) played from the copy.
pub fn apply(file: &mut ActionFile, root: &Path, copy: &Path) {
    let Some(commit) = commit(copy) else { return };
    let Ok(copied) = crate::actions::load_own(copy) else { return };
    for (key, list) in file.versions.iter_mut() {
        let Some(theirs) = copied.versions.get(key) else { continue };
        let game = key.replace('/', "-");
        let their_play = theirs.iter().find(|a| a.id == "play");
        if their_play.and_then(|a| a.artifact.as_deref()).and_then(|a| carried(copy, a)).is_none() {
            continue;
        }
        let own_play = list.iter().find(|a| a.id == "play");
        let own_built = own_play.and_then(|a| a.artifact.as_deref()).and_then(|a| carried(root, a)).is_some();
        if own_built && !port_build::outdated(root, &game) {
            continue;
        }
        if !same_inputs(root, &game, &commit) {
            continue;
        }
        play_from(list, copy);
    }
}

/// `artifact` (relative to `dir`, as actions.json names it) when the program is there.
fn carried(dir: &Path, artifact: &str) -> Option<PathBuf> {
    if artifact.contains('{') {
        return None;
    }
    let path = crate::under(dir, artifact);
    if path.is_file() {
        return Some(path);
    }
    // A program built here: without .exe, and on macOS in its application bundle (actions.rs).
    let without = artifact.strip_suffix(".exe")?;
    let path = crate::program_path(crate::under(dir, without));
    path.is_file().then_some(path)
}

/// `list` (one version's actions) playing the copy's programs: each action whose artifact is a
/// program the copy carries names that one.
fn play_from(list: &mut [Action], copy: &Path) {
    for action in list.iter_mut() {
        let Some(artifact) = action.artifact.as_deref() else { continue };
        if !artifact.starts_with(port_build::BUILD_DIR) {
            continue;
        }
        if let Some(path) = carried(copy, artifact) {
            action.artifact = Some(crate::detect::plain(&path).display().to_string());
            action.from_copy = true;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn action(json: serde_json::Value) -> Action {
        serde_json::from_value(json).unwrap()
    }

    /// A copy as bundle_standalone.py makes it, carrying Up Your Arsenal's program.
    fn copy(dir: &Path) {
        let exe = if cfg!(windows) { "openrac-rac3-pal.exe" } else { "openrac-rac3-pal" };
        std::fs::create_dir_all(dir.join("port/build/release")).unwrap();
        std::fs::write(dir.join("port/build/release").join(exe), "").unwrap();
        std::fs::write(dir.join("STANDALONE"), format!("version: 1.2.0\ncommit: {}\n", "a".repeat(40))).unwrap();
        let play = serde_json::json!({
            "id": "play", "label": "Play", "kind": "play", "program": "{artifact}",
            "args": ["--data", "{data}"], "requires": ["artifact"],
            "artifact": "port/build/release/openrac-rac3-pal.exe"});
        let file = serde_json::json!({"format": 1, "versions": {"rac3/pal": [play]}});
        std::fs::create_dir_all(dir.join("launcher")).unwrap();
        std::fs::write(dir.join(crate::actions::FILE), file.to_string()).unwrap();
    }

    fn checkout_actions() -> Vec<Action> {
        vec![
            action(serde_json::json!({
                "id": "port-build", "label": "Build", "kind": "build", "program": "{python}",
                "args": ["tools/build_port.py", "rac3-pal"], "requires": ["python"]})),
            action(serde_json::json!({
                "id": "play", "label": "Play", "kind": "play", "program": "{artifact}",
                "args": ["--data", "{data}", "--levels", "{root}/assets/port/rac3/pal"], "requires": ["artifact"],
                "artifact": "port/build/release/openrac-rac3-pal.exe"})),
            action(serde_json::json!({
                "id": "play-edited", "label": "Play with your edits", "kind": "play", "program": "{artifact}",
                "args": ["--data", "{data}", "--mods", "{data}/mods/pal"], "requires": ["artifact"],
                "artifact": "port/build/release/openrac-rac3-pal.exe"})),
        ]
    }

    #[test]
    fn plays_the_copys_game_with_the_checkouts_arguments() {
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path());
        let mut list = checkout_actions();
        play_from(&mut list, dir.path());
        assert_eq!(list.iter().map(|a| a.id.as_str()).collect::<Vec<_>>(), ["port-build", "play", "play-edited"]);
        assert!(!list[0].from_copy);
        for (play, before) in list[1..].iter().zip(&checkout_actions()[1..]) {
            assert!(play.from_copy, "{}", play.id);
            assert!(Path::new(play.artifact.as_deref().unwrap()).is_absolute());
            // Its levels and its mods stay.
            assert_eq!(play.args, before.args);
        }
    }

    #[test]
    fn reads_the_copys_commit() {
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path());
        assert_eq!(commit(dir.path()), Some("a".repeat(40)));
        std::fs::write(dir.path().join("STANDALONE"), "version: 1.2.0\n").unwrap();
        assert_eq!(commit(dir.path()), None);
    }

    #[test]
    fn a_matching_checkout_can_play_without_a_source_build() {
        let dir = tempfile::tempdir().unwrap();
        let root = tempfile::tempdir().unwrap();
        let git = |args: &[&str]| std::process::Command::new("git").arg("-C").arg(root.path()).args(args).output();
        if !git(&["init", "-q"]).is_ok_and(|out| out.status.success()) {
            return;
        }
        assert!(git(&["-c", "user.name=t", "-c", "user.email=t@t", "commit", "--allow-empty", "-qm", "base"])
            .unwrap()
            .status
            .success());
        let sha = String::from_utf8(git(&["rev-parse", "HEAD"]).unwrap().stdout).unwrap();
        copy(dir.path());
        std::fs::write(dir.path().join("STANDALONE"), format!("commit: {sha}")).unwrap();
        let mut file = ActionFile { format: 1, repository: vec![], versions: Default::default() };
        file.versions.insert("rac3/pal".into(), checkout_actions());
        apply(&mut file, root.path(), dir.path());
        let list = &file.versions["rac3/pal"];
        assert_eq!(list[0].id, "port-build");
        assert!(!list[0].from_copy);
        assert!(list[1..].iter().all(|a| a.from_copy));
    }

    #[test]
    fn a_checkout_unlike_the_copy_keeps_its_own_build() {
        // A commit this checkout does not have: git cannot say they match, so nothing changes.
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path());
        let mut file = ActionFile { format: 1, repository: vec![], versions: Default::default() };
        file.versions.insert("rac3/pal".into(), checkout_actions());
        apply(&mut file, &crate::testing::checkout(), dir.path());
        let ids: Vec<_> = file.versions["rac3/pal"].iter().map(|a| a.id.as_str()).collect();
        assert_eq!(ids, ["port-build", "play", "play-edited"]);
        assert!(file.versions["rac3/pal"].iter().all(|a| !a.from_copy));
    }
}

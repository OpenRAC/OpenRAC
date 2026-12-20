//! The games an installed launcher carries, played from a checkout that has not built them.
//!
//! A checkout builds each game from source (tools/build_port.py: CMake and a C compiler, Visual
//! Studio on Windows), which takes long. When the launcher installed on the same computer
//! (tools/bundle_standalone.py's copy) carries a game built from what the checkout has now, the
//! checkout's launcher plays that game instead, as the installed launcher would: Up Your Arsenal
//! then builds only its part from the disc (tools/asm_part.py, with the copy's Python and Zig),
//! a few minutes and no compiler to install.
//!
//! "What the checkout has now": the game's decompilation and everything else it is built from
//! (port_build::BUILT_FROM, and the extractor, which writes the levels the game reads) are the same
//! in the checkout's working tree as at the copy's commit. A checkout with a current build of its
//! own plays that one.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

use crate::actions::{Action, ActionFile, Need, Requirement};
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
        play_from(list, theirs, copy);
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
/// program the copy carries names that one; Play and Play with your edits take the part the copy
/// builds from the disc, and the copy's step that builds it comes before Play.
fn play_from(list: &mut Vec<Action>, theirs: &[Action], copy: &Path) {
    let plain = |p: PathBuf| crate::detect::plain(&p).display().to_string();
    // Validate the disc step before changing any paths. An incomplete installation
    // must leave Play, its dependencies and the checkout's own build together.
    let disc = if let Some(step) = theirs.iter().find(|a| a.id == "port-part") {
        let (Some(made), Some(python), [script, command, game, ..]) =
            (step.makes.clone(), crate::detect::bundled_python(copy), step.args.as_slice())
        else {
            return;
        };
        if made.is_empty()
            || script != "tools/asm_part.py"
            || command != "build"
            || !copy.join(script).is_file()
            || !copy.join("port/asm-part").join(game).join("kit.json").is_file()
        {
            return;
        }
        let mut part = step.clone();
        part.program = Some(python.display().to_string());
        part.cwd = Some(plain(copy.to_path_buf()));
        part.requires.retain(|r| *r != Requirement::Python);
        part.from_copy = true;
        Some((part, made))
    } else {
        if theirs.iter().any(|a| a.id == "play" && a.args.iter().any(|arg| arg == "--asm-part")) {
            return;
        }
        None
    };
    for action in list.iter_mut() {
        let Some(artifact) = action.artifact.as_deref() else { continue };
        if !artifact.starts_with(port_build::BUILD_DIR) {
            continue;
        }
        if let Some(path) = carried(copy, artifact) {
            action.artifact = Some(plain(path));
            action.from_copy = true;
        }
    }
    let Some((part, made)) = disc else { return };
    for action in
        list.iter_mut().filter(|a| a.from_copy && matches!(a.id.as_str(), "play" | "play-edited" | "interface-run"))
    {
        if !action.args.iter().any(|a| a == "--asm-part") {
            action.args.extend(["--asm-part".to_string(), made.clone()]);
        }
        if !action.needs.iter().any(|n| n.path == made) {
            action.needs.push(Need {
                path: made.clone(),
                from: "the game built from your disc (Build the game from your disc)".into(),
            });
        }
    }
    list.retain(|a| a.id != part.id);
    let at = list.iter().position(|a| a.id == "play").unwrap_or(list.len());
    list.insert(at, part);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn action(json: serde_json::Value) -> Action {
        serde_json::from_value(json).unwrap()
    }

    /// A copy as bundle_standalone.py makes it, carrying `game`'s program, with Up Your Arsenal's
    /// part step when `part`.
    fn copy(dir: &Path, part: bool) {
        let exe = if cfg!(windows) { "openrac-rac3-pal.exe" } else { "openrac-rac3-pal" };
        std::fs::create_dir_all(dir.join("port/build/release")).unwrap();
        std::fs::write(dir.join("port/build/release").join(exe), "").unwrap();
        let python = if cfg!(windows) { "python/python.exe" } else { "python/bin/python3" };
        std::fs::create_dir_all(dir.join(python).parent().unwrap()).unwrap();
        std::fs::write(dir.join(python), "").unwrap();
        std::fs::write(dir.join("STANDALONE"), format!("version: 1.2.0\ncommit: {}\n", "a".repeat(40))).unwrap();
        let made = "{data}/asm-part/0123456789abcdef/libopenrac-rac3-pal-part.dll";
        let mut actions = vec![];
        if part {
            for file in ["tools/asm_part.py", "port/asm-part/rac3-pal/kit.json"] {
                let path = dir.join(file);
                std::fs::create_dir_all(path.parent().unwrap()).unwrap();
                std::fs::write(path, "").unwrap();
            }
            actions.push(serde_json::json!({
                "id": "port-part", "label": "Build the game from your disc", "kind": "build",
                "program": "{python}", "args": ["tools/asm_part.py", "build", "rac3-pal", "--disc", "{disc}",
                "--out", "{data}/asm-part/0123456789abcdef"], "makes": made, "cwd": ".",
                "requires": ["disc", "python"]}));
        }
        let mut play = serde_json::json!({
            "id": "play", "label": "Play", "kind": "play", "program": "{artifact}",
            "args": ["--data", "{data}"], "requires": ["artifact"],
            "artifact": "port/build/release/openrac-rac3-pal.exe"});
        if part {
            play["args"] = serde_json::json!(["--data", "{data}", "--asm-part", made]);
        }
        actions.push(play);
        let file = serde_json::json!({"format": 1, "versions": {"rac3/pal": actions}});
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
    fn plays_the_copys_game_after_its_part() {
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path(), true);
        let theirs = crate::actions::load_own(dir.path()).unwrap().versions["rac3/pal"].clone();
        let mut list = checkout_actions();
        play_from(&mut list, &theirs, dir.path());
        let ids: Vec<_> = list.iter().map(|a| a.id.as_str()).collect();
        // The checkout's own build stays in the menu; the part comes just before Play.
        assert_eq!(ids, ["port-build", "port-part", "play", "play-edited"]);
        let part = &list[1];
        assert!(part.from_copy);
        assert!(!part.requires.contains(&Requirement::Python));
        assert!(Path::new(part.program.as_deref().unwrap()).starts_with(crate::detect::plain(dir.path())));
        assert_eq!(part.cwd.as_deref(), Some(crate::detect::plain(dir.path()).display().to_string().as_str()));
        let made = part.makes.clone().unwrap();
        for play in &list[2..] {
            assert!(play.from_copy, "{}", play.id);
            assert!(Path::new(play.artifact.as_deref().unwrap()).is_absolute());
            assert_eq!(play.args[play.args.len() - 2..], ["--asm-part".to_string(), made.clone()]);
            assert!(play.needs.iter().any(|n| n.path == made));
        }
        // The checkout's own arguments stay: its levels, its mods.
        assert!(list[2].args.contains(&"{root}/assets/port/rac3/pal".to_string()));
        assert!(list[3].args.contains(&"--mods".to_string()));
    }

    #[test]
    fn an_incomplete_copy_leaves_the_checkout_alone() {
        for missing in ["python", "tools/asm_part.py", "port/asm-part/rac3-pal/kit.json", "makes", "step"] {
            let dir = tempfile::tempdir().unwrap();
            copy(dir.path(), true);
            let mut theirs = crate::actions::load_own(dir.path()).unwrap().versions["rac3/pal"].clone();
            match missing {
                "step" => {
                    theirs.remove(0);
                }
                "makes" => theirs[0].makes = None,
                "python" => std::fs::remove_file(crate::detect::bundled_python(dir.path()).unwrap()).unwrap(),
                file => std::fs::remove_file(dir.path().join(file)).unwrap(),
            }
            let mut list = checkout_actions();
            play_from(&mut list, &theirs, dir.path());
            assert!(list.iter().all(|a| !a.from_copy), "{missing}");
            assert_eq!(list.len(), 3);
            assert_eq!(list[1].artifact, checkout_actions()[1].artifact);
        }
    }

    #[test]
    fn interface_routes_use_the_same_disc_part_as_play() {
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path(), true);
        let theirs = crate::actions::load_own(dir.path()).unwrap().versions["rac3/pal"].clone();
        let mut list = checkout_actions();
        let mut run = list[1].clone();
        run.id = "interface-run".into();
        list.push(run);
        play_from(&mut list, &theirs, dir.path());
        let run = list.last().unwrap();
        let path = theirs[0].makes.as_ref().unwrap();
        assert!(run.from_copy);
        assert_eq!(&run.args[run.args.len() - 2..], ["--asm-part", path.as_str()]);
        assert!(run.needs.iter().any(|n| &n.path == path));
    }

    #[test]
    fn a_game_with_no_part_only_takes_the_program() {
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path(), false);
        let theirs = crate::actions::load_own(dir.path()).unwrap().versions["rac3/pal"].clone();
        let mut list = checkout_actions();
        play_from(&mut list, &theirs, dir.path());
        assert_eq!(list.iter().map(|a| a.id.as_str()).collect::<Vec<_>>(), ["port-build", "play", "play-edited"]);
        assert!(list[1].from_copy);
        assert!(!list[1].args.contains(&"--asm-part".to_string()));
    }

    #[test]
    fn reads_the_copys_commit() {
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path(), true);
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
        copy(dir.path(), true);
        std::fs::write(dir.path().join("STANDALONE"), format!("commit: {sha}")).unwrap();
        let mut file = ActionFile { format: 1, repository: vec![], versions: Default::default() };
        file.versions.insert("rac3/pal".into(), checkout_actions());
        apply(&mut file, root.path(), dir.path());
        let list = &file.versions["rac3/pal"];
        assert_eq!(list[0].id, "port-build");
        assert!(!list[0].from_copy);
        assert_eq!(list[1].id, "port-part");
        assert!(list[1..].iter().all(|a| a.from_copy));
    }

    #[test]
    fn a_checkout_unlike_the_copy_keeps_its_own_build() {
        // A commit this checkout does not have: git cannot say they match, so nothing changes.
        let dir = tempfile::tempdir().unwrap();
        copy(dir.path(), true);
        let mut file = ActionFile { format: 1, repository: vec![], versions: Default::default() };
        file.versions.insert("rac3/pal".into(), checkout_actions());
        apply(&mut file, &crate::testing::checkout(), dir.path());
        let ids: Vec<_> = file.versions["rac3/pal"].iter().map(|a| a.id.as_str()).collect();
        assert_eq!(ids, ["port-build", "play", "play-edited"]);
        assert!(file.versions["rac3/pal"].iter().all(|a| !a.from_copy));
    }
}

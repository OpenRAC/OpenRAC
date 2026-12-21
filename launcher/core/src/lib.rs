//! The OpenRAC launcher's logic, without a window.
//!
//! Everything here reads the OpenRAC checkout the user points the launcher
//! at, or runs its tools; nothing is hard-coded about a game that its
//! `games/<game>/game.json` already says. The desktop app (`src-tauri/`)
//! exposes these functions as Tauri commands; this crate builds and tests on
//! any machine, without WebKit or a display.
//!
//! - [`catalog`]: the games and versions, from `games/*/game.json` and
//!   `progress/summary.json`.
//! - [`actions`]: what the launcher can run for each version, from
//!   `launcher/actions.json`, and how an action becomes a command line.
//! - [`status`]: what is in place for a version (disc, inputs, build output).
//! - [`config`]: the launcher's own settings file.
//! - [`detect`]: finding the checkout, Python and Docker.
//! - [`editor_install`]: OpenRAC Editor, the level editor, downloaded from its releases.
//! - [`desktop`]: the Linux desktop's menu entries and icons for the launcher and the games.
//! - [`install`]: setting a game up from the player's disc, OpenGOAL's way.
//! - [`installed_copy`]: a checkout playing the games the installed launcher carries, instead of building them.
//! - [`places`]: where a game lives: the install folder, another drive or an SD card, and moving it.
//! - [`storage`]: how much space a game takes, by part.
//! - [`disc_choice`]: for developers with two discs of a game, which one is played.
//! - [`controls`]: the player's controls files, global and per game, as the port reads them.
//! - [`differences`]: what the port does otherwise than the PS2 game, and the fixes a player switches back.
//! - [`jobs`]: running an action as a child process and streaming its output.
//! - [`appimage`]: the environment an AppImage hands over, and what the launcher takes back.
//! - [`webkit`]: the webview's own environment, on the systems that need it changed.
//! - [`window`]: the window's size on a screen too small for it.
//! - [`title_bar`]: the system's title bar or the launcher's, and where its buttons go.
//! - [`overrides`]: a game's overrides packs (replacement textures and models): list, order, on/off.
//! - [`plugins`]: a game's native mods (docs/port/MODS.md): install, list, order, on/off, settings.
//! - [`modset`]: mod codes, a host's mods at exact versions as a short or long code: review, apply.
//! - [`profile`]: the way back from a mod code: what the mods were, kept to restore.
//! - [`index`]: the signed mod index (openrac-mods), fetched, checked and cached; [`resolver`]: what
//!   installing mods from it takes; [`index_apply`]: doing it; [`deeplink`]: `openrac://` links;
//!   [`mod_error`]: their errors, with the fix the page offers.
//! - [`reset`]: starting the level editor over: what it removes, checked to stay in OpenRAC's folders.
//! - [`editor_state`]: where a player is with the level editor: outdated projects, edits not packed, the last update's notes.
//! - [`library`]: all of the above, put together for the UI.
//! - [`multiplayer`]: the player's name for online mods, and the variable the game gets it in.
//! - [`progress_sync`]: the decompilations' latest progress from bytematch.dev, kept for offline starts.
//! - [`reports`]: a game's session logs and crash reports, the text and the .zip players send.
//! - [`launcher_log`]: the launcher's own log, which goes in that .zip.
//! - [`update`]: the launcher's own updates on Android: the manifest and the signature check.

pub mod actions;
pub mod android;
pub mod appimage;
pub mod catalog;
pub mod chd;
pub mod config;
pub mod controls;
pub mod deeplink;
pub mod desktop;
pub mod detect;
pub mod differences;
pub mod disc_choice;
pub mod discord;
pub mod discs;
pub mod editor_install;
pub mod editor_state;
pub mod enhanced;
pub mod files;
pub mod hdr;
pub mod hook_ids;
pub mod index;
pub mod index_apply;
pub mod install;
pub mod installed_copy;
pub mod interface_runs;
pub mod jobs;
#[cfg(windows)]
mod junction;
pub mod key_shortcuts;
pub mod keyboard_mouse;
pub mod launcher_log;
pub mod library;
pub mod maps;
pub mod mod_error;
pub mod mod_save_data;
pub mod mod_summary;
pub mod mod_tools;
pub mod mod_updates;
pub mod modset;
pub mod multiplayer;
pub mod overrides;
pub mod pcsx2_card;
pub mod places;
pub mod player;
pub mod plugins;
pub mod port_build;
pub mod profile;
pub mod progress_sync;
pub mod rac2_flags;
pub mod remote;
pub mod reports;
pub mod reset;
pub mod resolver;
pub mod save_edit;
pub mod save_edit_rac2;
pub mod save_edit_rac2_extra;
pub mod save_edit_rac3;
pub mod save_transfer;
pub mod saves;
pub mod server_list;
pub mod session;
pub mod shortcut;
pub mod social;
pub mod status;
pub mod steam;
pub mod storage;
pub mod texture_packs;
pub mod theme;
pub mod title_bar;
mod transport;
pub mod update;
pub mod wad;
pub mod webkit;
pub mod window;

use std::path::{Path, PathBuf};

/// Whether `dir` looks like an OpenRAC checkout: it has `games/*/game.json`
/// and `tools/openrac.py`.
pub fn is_openrac_root(dir: &Path) -> bool {
    dir.join("tools").join("openrac.py").is_file() && dir.join("games").is_dir()
}

/// `rel` (a path with `/` separators, relative to the checkout) under `root`.
pub fn under(root: &Path, rel: &str) -> PathBuf {
    rel.split('/')
        .filter(|part| !part.is_empty() && *part != ".")
        .fold(root.to_path_buf(), |path, part| path.join(part))
}

/// The SHA-256 of `bytes`, as lowercase hex.
pub(crate) fn sha256_hex(bytes: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    Sha256::digest(bytes).iter().map(|b| format!("{b:02x}")).collect()
}

/// The program a build made at `path` (absolute, without `.exe` off Windows). On macOS a windowed
/// program is an application bundle named by its title, in a folder named after the program:
/// `<folder>/apps/<name>/<title>.app` (port/cmake/MacApp.cmake). The program is the bundle's
/// `CFBundleExecutable` in `Contents/MacOS`, and started from there the Dock, Cmd-Tab and Activity
/// Monitor show the game's name and icon. Elsewhere, or with no bundle, `path` itself.
pub fn program_path(path: PathBuf) -> PathBuf {
    if !cfg!(target_os = "macos") {
        return path;
    }
    let (Some(folder), Some(name)) = (path.parent(), path.file_name()) else { return path };
    let Ok(entries) = std::fs::read_dir(folder.join("apps").join(name)) else { return path };
    let mut bundles: Vec<PathBuf> = entries
        .filter_map(|entry| entry.ok().map(|e| e.path()))
        .filter(|p| p.extension().is_some_and(|ext| ext == "app") && p.is_dir())
        .collect();
    bundles.sort();
    bundles
        .iter()
        .find_map(|bundle| bundle_executable(bundle).map(|exe| bundle.join("Contents").join("MacOS").join(exe)))
        .unwrap_or(path)
}

/// The `CFBundleExecutable` of the application bundle `bundle`, from its `Contents/Info.plist`
/// (the XML form the port's build writes), when it is there.
fn bundle_executable(bundle: &Path) -> Option<String> {
    let plist = std::fs::read_to_string(bundle.join("Contents").join("Info.plist")).ok()?;
    let after = &plist[plist.find("<key>CFBundleExecutable</key>")?..];
    let start = after.find("<string>")? + "<string>".len();
    let end = start + after[start..].find("</string>")?;
    let name = after[start..end]
        .replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&quot;", "\"")
        .replace("&apos;", "'")
        .replace("&amp;", "&");
    let program = bundle.join("Contents").join("MacOS").join(&name);
    (!name.is_empty() && !name.contains('/') && program.is_file()).then_some(name)
}

#[cfg(test)]
mod program_tests {
    use super::*;

    #[test]
    fn a_bundle_beside_the_build_is_the_program_on_macos() {
        let dir = tempfile::tempdir().unwrap();
        let plain = dir.path().join("openrac-rac1-pal");
        let bundle = dir.path().join("apps/openrac-rac1-pal/Ratchet & Clank.app");
        let macos = bundle.join("Contents").join("MacOS");
        std::fs::create_dir_all(&macos).unwrap();
        std::fs::write(macos.join("Ratchet & Clank"), b"").unwrap();
        std::fs::write(
            bundle.join("Contents/Info.plist"),
            "<plist><dict><key>CFBundleName</key><string>x</string>\n\
             <key>CFBundleExecutable</key>\n\t<string>Ratchet &amp; Clank</string></dict></plist>",
        )
        .unwrap();
        let expected = if cfg!(target_os = "macos") { macos.join("Ratchet & Clank") } else { plain.clone() };
        assert_eq!(program_path(plain), expected);
    }

    #[test]
    fn without_a_bundle_the_path_is_the_program() {
        let dir = tempfile::tempdir().unwrap();
        let plain = dir.path().join("openrac-rac1-pal");
        assert_eq!(program_path(plain.clone()), plain);
        // A bundle naming a program it does not hold is not used.
        let bundle = dir.path().join("apps/openrac-rac1-pal/Ratchet & Clank.app");
        std::fs::create_dir_all(bundle.join("Contents")).unwrap();
        std::fs::write(bundle.join("Contents/Info.plist"), "<key>CFBundleExecutable</key><string>gone</string>")
            .unwrap();
        assert_eq!(program_path(plain.clone()), plain);
    }
}

#[cfg(test)]
pub(crate) mod testing {
    use std::path::PathBuf;

    /// The OpenRAC checkout this crate is part of (launcher/core/../..).
    pub fn checkout() -> PathBuf {
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("..").join("..")
    }
}

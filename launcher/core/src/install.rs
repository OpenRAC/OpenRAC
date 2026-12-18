//! Setting a game up from the player's own disc, the way OpenGOAL's launcher
//! does: the player picks the image, the launcher runs the extractor
//! (`tools/extractor.py`, OpenGOAL's `extractor`) as a job, and the game's
//! state on disk says how far it got. Layout, as OpenGOAL's:
//!
//! ```text
//! <install dir>/active/<game>/data/
//!     iso_data/<game>/        the disc's files, sectors.tsv, the image,     (extract)
//!                             buildinfo.json
//!     decompiler_out/<game>/  the assets in the port's formats              (decompile)
//!     out/<game>/             the built port                                (compile, not yet)
//! ```
//!
//! The install directory is chosen in Settings; by default it is the
//! `OpenRAC` folder in the user's home, and the launcher's per-user data
//! folder where that folder cannot be made ([`settle_install_dir`]). Nothing
//! goes into the OpenRAC checkout.

use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use crate::actions::Plan;
use crate::config::Config;

/// What `tools/extractor.py` writes to `iso_data/<game>/buildinfo.json` (one entry).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct BuildInfo {
    pub serial: String,
    /// The version it is, `rac1/pal`.
    pub version: String,
    #[serde(rename(deserialize = "elf_sha1"))]
    pub elf_sha1: String,
    pub files: u64,
    pub image: String,
}

/// How far a game's set-up got.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct InstallState {
    /// `<install dir>/active/<game>/data`.
    pub dir: PathBuf,
    /// The disc was extracted and validated: which build it is.
    pub extracted: Option<BuildInfo>,
    /// The assets were turned into the port's formats.
    pub decompiled: bool,
    /// The port was built.
    pub compiled: bool,
    /// Where the game is when not in the install folder (places.rs), and whether that is reachable.
    pub place: crate::places::GamePlace,
}

/// `<install dir>/active/<game>/data`, OpenGOAL's project path for one game.
pub fn data_dir(install: &Path, game: &str) -> PathBuf {
    install.join("active").join(game).join("data")
}

/// Where an installed launcher keeps what a checkout keeps under `assets/` (tools/bundle_standalone.py,
/// MOD_FOLDERS): `assets/levels|packed|port/<game>/<version>[/...]` is `<data>/levels|packed|port/<version>[/...]`
/// of that game, in the per-user install folder, since an installed launcher's own folder (an AppImage,
/// the macOS app) is read-only. None for any other path, or one that climbs out with `..`.
pub fn player_folder(install: &Path, rel: &str) -> Option<PathBuf> {
    let parts: Vec<&str> = rel.trim_end_matches('/').split('/').collect();
    match parts.as_slice() {
        ["assets", kind @ ("levels" | "packed" | "port"), game, version, rest @ ..]
            if check_game(game).is_ok()
                && check_game(version).is_ok()
                && rest.iter().all(|p| !p.is_empty() && *p != "." && *p != "..") =>
        {
            let mut out = data_dir(install, game).join(kind).join(version);
            for p in rest {
                out.push(p);
            }
            Some(out)
        }
        _ => None,
    }
}

fn check_game(game: &str) -> Result<&str, String> {
    let ok = !game.is_empty() && game.chars().all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-');
    if ok {
        Ok(game)
    } else {
        Err(format!("invalid game id {game:?}"))
    }
}

/// What the extractor wrote in `iso_data` (`buildinfo.json`): the disc a set-up was made from.
/// Read from `iso_data/<game>`, or from a set-up kept aside (`iso_data/<game>@<version>`,
/// disc_choice.rs).
pub fn build_info(iso_data: &Path) -> Option<BuildInfo> {
    let text = std::fs::read_to_string(iso_data.join("buildinfo.json")).ok()?;
    serde_json::from_str::<Vec<BuildInfo>>(&text).ok()?.into_iter().next()
}

/// The map from every sector of the disc to the file the extractor wrote it to
/// (tools/openrac_common/disc_files.py): what the game reads, in place of the image.
pub const SECTOR_MAP: &str = "sectors.tsv";

pub fn state(install: &Path, game: &str) -> InstallState {
    let dir = data_dir(install, game);
    let iso_data = dir.join("iso_data").join(game);
    // The game reads the disc's files by their map (SECTOR_MAP), so a set-up with them stays one
    // when its image is gone (on Android a link to the Disc images folder, which the player can
    // empty). One made before the extractor wrote the files needs its image: the step
    // "disc-files" (actions.json) writes them from it.
    let extracted =
        build_info(&iso_data).filter(|_| iso_data.join("disc.iso").is_file() || iso_data.join(SECTOR_MAP).is_file());
    let filled = |sub: &str| std::fs::read_dir(dir.join(sub).join(game)).is_ok_and(|mut d| d.next().is_some());
    let place = crate::places::of(install, game);
    InstallState { decompiled: filled("decompiler_out"), compiled: filled("out"), extracted, dir, place }
}

/// The disc image the extractor kept for version `version` (`rac1/pal`), if this game was set up
/// from that version: by the version, not the serial, which two releases can share (Going
/// Commando's v1.01 and v2.00).
pub fn disc_image(install: &Path, game: &str, version: &str) -> Option<PathBuf> {
    let state = state(install, game);
    let image = state.dir.join("iso_data").join(game).join("disc.iso");
    (state.extracted?.version == version && image.is_file()).then_some(image)
}

/// The job that extracts and validates `image` for `game`: OpenGOAL's
/// `extractor <iso> --extract --validate --proj-path <data>`.
pub fn plan_extract(config: &Config, install: &Path, game: &str, image: &Path) -> Result<Plan, String> {
    let root = config.root()?;
    let python = config.python.clone().ok_or("Python is not set (Settings)")?;
    let game = check_game(game)?;
    if !image.is_file() {
        return Err(format!("{} is not a file", image.display()));
    }
    let mut args: Vec<String> = vec![
        "tools/extractor.py".into(),
        image.display().to_string(),
        "--game".into(),
        game.into(),
        "--extract".into(),
        "--validate".into(),
        "--proj-path".into(),
        data_dir(install, game).display().to_string(),
    ];
    // Android lets no app make hard links, and the image is the launcher's own copy (the Disc
    // images folder): a link to it, not a second copy of a multi-gigabyte file.
    if crate::actions::Platform::current() == crate::actions::Platform::Android {
        args.push("--link-image".into());
    }
    Ok(Plan {
        title: format!("Setup {} from your disc", crate::catalog::short_name(root, game)),
        program: python,
        args,
        cwd: root.to_path_buf(),
        detached: false,
        env: Vec::new(),
        output: None,
    })
}

/// What [`tidy`] freed: bytes, and one line per change for the launcher's log.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Tidied {
    pub bytes: u64,
    pub lines: Vec<String>,
}

/// What a set-up made with tools/extractor.py --boot-only keeps of the disc beside the image, with
/// the boot executable, named by its serial. A set-up with a sector map keeps all its files: the
/// game reads them.
const KEPT_BESIDE_IMAGE: [&str; 3] = ["disc.iso", "buildinfo.json", "SYSTEM.CNF"];

/// Frees what older set-ups hold and nothing reads, in every set-up under `install` (the one in
/// place and those kept aside, `iso_data/<game>@<version>`): the disc's files beside the image,
/// which the extractor wrote before it kept only what the port reads (Going Commando's: 3.8 GB).
/// With `discs` (Android's Disc images folder), an image that is a second copy of the one there is
/// replaced by a link to it, as the extractor now makes (`--link-image`). Errors leave a file as it
/// was: the set-up still works, only larger.
pub fn tidy(install: &Path, discs: Option<&Path>) -> Tidied {
    let mut done = Tidied::default();
    let Ok(games) = std::fs::read_dir(install.join("active")) else { return done };
    for game in games.flatten() {
        let Ok(set_ups) = std::fs::read_dir(game.path().join("data").join("iso_data")) else { continue };
        for set_up in set_ups.flatten() {
            let dir = set_up.path();
            // `_temp` is a set-up being written; only a whole one, with its build info, is tidied.
            let whole =
                set_up.file_type().is_ok_and(|t| t.is_dir()) && !set_up.file_name().to_string_lossy().starts_with('_');
            let Some(info) = whole.then(|| build_info(&dir)).flatten() else { continue };
            drop_unread_files(&dir, &info, &mut done);
            if let Some(discs) = discs {
                link_to_kept_image(&dir, &info, discs, &mut done);
            }
        }
    }
    done
}

fn drop_unread_files(dir: &Path, info: &BuildInfo, done: &mut Tidied) {
    // The disc's files and their map: every one is read.
    if dir.join(SECTOR_MAP).is_file() {
        return;
    }
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    let (mut bytes, mut count) = (0, 0);
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        if KEPT_BESIDE_IMAGE.contains(&name.as_str()) || name == info.serial {
            continue;
        }
        let path = entry.path();
        let Ok(meta) = std::fs::symlink_metadata(&path) else { continue };
        let (size, removed) = if meta.is_dir() {
            (crate::reset::size(&path).0, std::fs::remove_dir_all(&path))
        } else {
            (meta.len(), std::fs::remove_file(&path))
        };
        if removed.is_ok() {
            bytes += size;
            count += 1;
        }
    }
    if count > 0 {
        done.bytes += bytes;
        done.lines.push(format!("{}: {count} disc files nothing reads removed, {} MB", dir.display(), bytes >> 20));
    }
}

/// `dir/disc.iso` as a link to `discs/<the image's name>` when the two are the same image (the same
/// size and the same bytes at 16 places, the first and last MB among them).
fn link_to_kept_image(dir: &Path, info: &BuildInfo, discs: &Path, done: &mut Tidied) {
    let image = dir.join("disc.iso");
    // The name the extractor wrote: a file's name alone, never a path out of the folder.
    if Path::new(&info.image).file_name() != Some(std::ffi::OsStr::new(&info.image)) {
        return;
    }
    let kept = discs.join(&info.image);
    let (Ok(a), Ok(b)) = (std::fs::symlink_metadata(&image), std::fs::symlink_metadata(&kept)) else { return };
    if !a.file_type().is_file() || !b.file_type().is_file() || a.len() != b.len() || same_file(&a, &b) {
        return;
    }
    let open = |p: &Path| std::fs::File::open(p);
    let same = (|| crate::android::same_samples(&open(&image)?, &open(&kept)?, a.len(), 16))();
    if !same.unwrap_or(false) {
        return;
    }
    let link = dir.join("disc.iso.link");
    let _ = std::fs::remove_file(&link);
    if symlink(&kept, &link).is_err() {
        return;
    }
    if std::fs::rename(&link, &image).is_err() {
        let _ = std::fs::remove_file(&link);
        return;
    }
    done.bytes += a.len();
    done.lines.push(format!(
        "{}: second copy of {} replaced by a link, {} MB",
        image.display(),
        kept.display(),
        a.len() >> 20
    ));
}

#[cfg(unix)]
fn symlink(target: &Path, link: &Path) -> std::io::Result<()> {
    std::os::unix::fs::symlink(target, link)
}

#[cfg(not(unix))]
fn symlink(_: &Path, _: &Path) -> std::io::Result<()> {
    Err(std::io::Error::other("no symbolic links here"))
}

/// One file under two names (a hard link): nothing to free.
#[cfg(unix)]
fn same_file(a: &std::fs::Metadata, b: &std::fs::Metadata) -> bool {
    use std::os::unix::fs::MetadataExt;
    a.dev() == b.dev() && a.ino() == b.ino()
}

#[cfg(not(unix))]
fn same_file(_: &std::fs::Metadata, _: &std::fs::Metadata) -> bool {
    false
}

/// Removes what set-up made for `game` (OpenGOAL's uninstall): its
/// `iso_data`, `decompiler_out` and `out` folders, and nothing else.
pub fn uninstall(install: &Path, game: &str) -> Result<(), String> {
    let dir = data_dir(install, check_game(game)?);
    for sub in ["iso_data", "decompiler_out", "out"] {
        let path = dir.join(sub).join(game);
        if path.exists() {
            std::fs::remove_dir_all(&path).map_err(|e| format!("cannot remove {}: {e}", path.display()))?;
        }
        // A developer's other disc's set-up waits beside it as <game>@<version> (disc_choice.rs).
        // It is what the set-up made as well, and goes with it.
        for other in kept_ones(&dir.join(sub), game) {
            std::fs::remove_dir_all(&other).map_err(|e| format!("cannot remove {}: {e}", other.display()))?;
        }
    }
    Ok(())
}

/// The folders of `game` that wait beside it under another name: `<game>@<version>`, the other
/// disc's set-up a developer keeps aside (disc_choice.rs).
fn kept_ones(dir: &Path, game: &str) -> Vec<PathBuf> {
    let prefix = format!("{game}@");
    std::fs::read_dir(dir)
        .map(|entries| {
            entries
                .flatten()
                .filter(|e| e.file_name().to_string_lossy().starts_with(&prefix))
                .map(|e| e.path())
                .filter(|p| p.is_dir())
                .collect()
        })
        .unwrap_or_default()
}

/// The install folder on a system that keeps it in one place of its own (Android: the folder
/// the Files app shows, OPENRAC_GAMES_DIR). A set-up made before in another folder (`earlier`:
/// the install folder the settings name, the launcher's data folder) is moved there when it can
/// be renamed, on one file system. One that cannot (shared storage's `OpenRAC`, another file
/// system, where the app may not even rename its own folders) stays where it is, unused: the
/// install folder is `wanted` all the same, and the game is set up again from its disc. (It once
/// stayed the install folder, and reading the levels again failed there.) Nothing is moved over a
/// set-up already in `wanted`.
pub fn settle_games_dir(wanted: &Path, earlier: &[PathBuf]) -> PathBuf {
    let active = wanted.join("active");
    if active.exists() {
        return wanted.to_path_buf();
    }
    for old in earlier.iter().filter(|old| old.as_path() != wanted) {
        let from = old.join("active");
        if !from.is_dir() {
            continue;
        }
        if std::fs::create_dir_all(wanted).and_then(|()| std::fs::rename(&from, &active)).is_ok() {
            break;
        }
    }
    wanted.to_path_buf()
}

/// The install folder at each start, before anything reads it (src-tauri's `setup`).
///
/// OpenGOAL asks for an install folder at first start; until the player picks one, games are set
/// up in the `OpenRAC` folder of `home` (`/home/<user>/OpenRAC`, `/Users/<user>/OpenRAC`,
/// `C:\Users\<user>\OpenRAC`), made here when it is missing and only then. Launchers before that folder kept them
/// in `local_data`, the launcher's per-user data folder: a config that still names it, or names
/// none, is moved to the `OpenRAC` folder, its `active/` renamed there when the `OpenRAC` folder
/// has none yet, and the config saved to `config_file`. A folder the player chose is left as it is.
/// When the `OpenRAC` folder cannot be made (no home, a home that cannot be written), a config
/// naming no folder takes `local_data`, unsaved, as launchers did before.
///
/// Nothing here fails: a rename or a save that does not go through leaves the files where they are
/// and the config in memory pointing at the `OpenRAC` folder, as at every start since.
pub fn settle_install_dir(
    config: &mut Config,
    home: Option<&Path>,
    local_data: Option<&Path>,
    config_file: Option<&Path>,
) {
    if config.install_dir.is_some() && config.install_dir.as_deref() != local_data {
        return;
    }
    let openrac_home = home.and_then(|home| crate::detect::ensure_openrac_dir_in(home).ok());
    let Some(openrac_dir) = openrac_home else {
        if config.install_dir.is_none() {
            config.install_dir = local_data.map(Path::to_path_buf);
        }
        return;
    };
    if let Some(data) = local_data {
        let old_active = data.join("active");
        let new_active = openrac_dir.join("active");
        if old_active.exists() && !new_active.exists() {
            let _ = std::fs::rename(&old_active, &new_active);
        }
    }
    config.install_dir = Some(openrac_dir);
    if let Some(file) = config_file {
        let _ = crate::config::save(file, config);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn extracted(install: &Path, game: &str, serial: &str) {
        let iso_data = data_dir(install, game).join("iso_data").join(game);
        std::fs::create_dir_all(&iso_data).unwrap();
        std::fs::write(iso_data.join("disc.iso"), b"image").unwrap();
        std::fs::write(
            iso_data.join("buildinfo.json"),
            format!(
                r#"[{{"serial": "{serial}", "version": "rac1/pal", "elf_sha1": "ab", "files": 3,
                     "contents": "cd", "image": "mine.iso"}}]"#
            ),
        )
        .unwrap();
    }

    #[test]
    fn a_set_up_whose_image_is_gone_is_none() {
        let dir = tempfile::tempdir().unwrap();
        extracted(dir.path(), "rac1", "SCES_509.16");
        std::fs::remove_file(data_dir(dir.path(), "rac1").join("iso_data/rac1/disc.iso")).unwrap();
        assert_eq!(state(dir.path(), "rac1").extracted, None);
    }

    #[test]
    fn a_set_up_with_the_disc_files_needs_no_image() {
        let dir = tempfile::tempdir().unwrap();
        extracted(dir.path(), "rac1", "SCES_509.16");
        let iso_data = data_dir(dir.path(), "rac1").join("iso_data/rac1");
        std::fs::write(iso_data.join(SECTOR_MAP), "").unwrap();
        std::fs::remove_file(iso_data.join("disc.iso")).unwrap();
        assert!(state(dir.path(), "rac1").extracted.is_some());
        assert_eq!(disc_image(dir.path(), "rac1", "rac1/pal"), None);
    }

    #[test]
    fn tidy_removes_the_disc_files_nothing_reads() {
        let dir = tempfile::tempdir().unwrap();
        let install = dir.path();
        extracted(install, "rac1", "SCES_509.16");
        let iso_data = data_dir(install, "rac1").join("iso_data");
        let set_up = iso_data.join("rac1");
        for name in ["SCES_509.16", "SYSTEM.CNF", "IOPRP243.IMG"] {
            std::fs::write(set_up.join(name), b"file").unwrap();
        }
        std::fs::create_dir_all(set_up.join("G")).unwrap();
        std::fs::write(set_up.join("G/MPEG.WAD"), vec![0; 4096]).unwrap();
        // A set-up kept aside is tidied too; one being written (_temp) is left alone.
        let kept = iso_data.join("rac1@ntsc");
        std::fs::create_dir_all(&kept).unwrap();
        std::fs::copy(set_up.join("buildinfo.json"), kept.join("buildinfo.json")).unwrap();
        std::fs::write(kept.join("IOPRP243.IMG"), b"file").unwrap();
        std::fs::create_dir_all(iso_data.join("_temp")).unwrap();
        std::fs::write(iso_data.join("_temp/IOPRP243.IMG"), b"file").unwrap();

        let done = tidy(install, None);
        assert_eq!(done.bytes, 4 + 4096 + 4);
        let mut left: Vec<String> =
            std::fs::read_dir(&set_up).unwrap().map(|e| e.unwrap().file_name().to_string_lossy().into()).collect();
        left.sort();
        assert_eq!(left, ["SCES_509.16", "SYSTEM.CNF", "buildinfo.json", "disc.iso"]);
        assert!(!kept.join("IOPRP243.IMG").exists());
        assert!(iso_data.join("_temp/IOPRP243.IMG").exists());
        assert!(state(install, "rac1").extracted.is_some());
        assert_eq!(tidy(install, None), Tidied::default(), "nothing more the second time");
    }

    #[test]
    fn tidy_keeps_the_disc_files_the_game_reads() {
        let dir = tempfile::tempdir().unwrap();
        let install = dir.path();
        extracted(install, "rac1", "SCES_509.16");
        let set_up = data_dir(install, "rac1").join("iso_data").join("rac1");
        std::fs::create_dir_all(set_up.join("lumps/global")).unwrap();
        std::fs::write(set_up.join("lumps/global/000.bin"), vec![0; 2048]).unwrap();
        std::fs::write(set_up.join("IOPRP243.IMG"), b"file").unwrap();
        std::fs::write(set_up.join(SECTOR_MAP), b"# openrac sector map 1\n").unwrap();
        assert_eq!(tidy(install, None), Tidied::default());
        assert!(set_up.join("lumps/global/000.bin").is_file());
        assert!(set_up.join("IOPRP243.IMG").is_file());
    }

    #[cfg(unix)]
    #[test]
    fn tidy_links_a_second_copy_of_the_kept_image() {
        let dir = tempfile::tempdir().unwrap();
        let install = dir.path().join("games");
        let discs = dir.path().join("discs");
        std::fs::create_dir_all(&discs).unwrap();
        extracted(&install, "rac1", "SCES_509.16");
        let image = data_dir(&install, "rac1").join("iso_data/rac1/disc.iso");
        let bytes: Vec<u8> = (0..3 << 20).map(|i: u32| (i * 7 % 251) as u8).collect();
        std::fs::write(&image, &bytes).unwrap();
        std::fs::write(discs.join("mine.iso"), &bytes).unwrap();

        let done = tidy(&install, Some(&discs));
        assert_eq!(done.bytes, bytes.len() as u64);
        assert!(std::fs::symlink_metadata(&image).unwrap().file_type().is_symlink());
        assert_eq!(std::fs::read(&image).unwrap(), bytes);
        assert!(state(&install, "rac1").extracted.is_some());
        assert_eq!(tidy(&install, Some(&discs)), Tidied::default(), "a link is left as it is");
    }

    #[cfg(unix)]
    #[test]
    fn tidy_keeps_a_copy_that_differs_from_the_kept_image() {
        let dir = tempfile::tempdir().unwrap();
        let install = dir.path().join("games");
        let discs = dir.path().join("discs");
        std::fs::create_dir_all(&discs).unwrap();
        extracted(&install, "rac1", "SCES_509.16");
        let image = data_dir(&install, "rac1").join("iso_data/rac1/disc.iso");
        let bytes = vec![1u8; 3 << 20];
        std::fs::write(&image, &bytes).unwrap();
        let mut other = bytes.clone();
        other[(3 << 20) - 1] = 2;
        std::fs::write(discs.join("mine.iso"), &other).unwrap();
        // Another image of the same name and size, and none at all: the copy stays.
        assert_eq!(tidy(&install, Some(&discs)), Tidied::default());
        std::fs::remove_file(discs.join("mine.iso")).unwrap();
        assert_eq!(tidy(&install, Some(&discs)), Tidied::default());
        assert!(std::fs::symlink_metadata(&image).unwrap().file_type().is_file());
    }

    #[test]
    fn reads_how_far_set_up_got_and_undoes_it() {
        let dir = tempfile::tempdir().unwrap();
        let install = dir.path();
        assert_eq!(state(install, "rac1").extracted, None);
        assert_eq!(disc_image(install, "rac1", "rac1/pal"), None);

        extracted(install, "rac1", "SCES_509.16");
        let got = state(install, "rac1");
        assert_eq!(got.extracted.as_ref().unwrap().serial, "SCES_509.16");
        assert_eq!(got.extracted.as_ref().unwrap().elf_sha1, "ab");
        assert!(!got.decompiled && !got.compiled);
        assert!(disc_image(install, "rac1", "rac1/pal").is_some());
        assert_eq!(disc_image(install, "rac1", "rac1/ntsc"), None);

        let keep = data_dir(install, "rac1").join("saves");
        std::fs::create_dir_all(&keep).unwrap();
        uninstall(install, "rac1").unwrap();
        assert_eq!(state(install, "rac1").extracted, None);
        assert!(keep.exists(), "uninstall removes only what set-up made");
        assert!(uninstall(install, "../rac1").is_err());
    }

    #[test]
    fn removes_the_other_discs_set_up_too() {
        let dir = tempfile::tempdir().unwrap();
        let install = dir.path();
        extracted(install, "rac1", "SCES_509.16");
        // The other disc's set-up waits beside it (disc_choice.rs).
        let kept = data_dir(install, "rac1").join("iso_data").join("rac1@pal");
        std::fs::create_dir_all(&kept).unwrap();
        std::fs::write(kept.join("disc.iso"), b"image").unwrap();

        uninstall(install, "rac1").unwrap();
        assert!(!kept.exists(), "the other disc's set-up goes with it");
        assert_eq!(state(install, "rac1").extracted, None);
    }

    #[test]
    fn plans_the_extractor() {
        let dir = tempfile::tempdir().unwrap();
        let image = dir.path().join("my disc.iso");
        std::fs::write(&image, b"x").unwrap();
        let config =
            Config { root: Some("/openrac".into()), python: Some("/usr/bin/python3".into()), ..Config::default() };
        let plan = plan_extract(&config, Path::new("/data"), "rac1", &image).unwrap();
        assert_eq!(plan.program, PathBuf::from("/usr/bin/python3"));
        assert_eq!(plan.args[0], "tools/extractor.py");
        assert_eq!(plan.args[1], image.display().to_string());
        assert_eq!(plan.args[2..7], ["--game", "rac1", "--extract", "--validate", "--proj-path"]);
        // Joined as the system joins paths: with backslashes on Windows.
        let data = Path::new("/data").join("active").join("rac1").join("data");
        assert_eq!(plan.args[7], data.display().to_string());
        // The disc's files and their sector map, which the game reads: not --boot-only.
        assert_eq!(plan.args.len(), if cfg!(target_os = "android") { 9 } else { 8 });
        assert!(!plan.args.iter().any(|a| a == "--boot-only"));
        assert_eq!(plan.cwd, PathBuf::from("/openrac"));
        // No checkout at /openrac: the title falls back to the id.
        assert_eq!(plan.title, "Setup rac1 from your disc");
        assert!(plan_extract(&Config::default(), Path::new("/data"), "rac1", &image).is_err());
        assert!(plan_extract(&config, Path::new("/data"), "rac 1", &image).is_err());
    }

    /// A home, a launcher data folder and a config file path in one temporary folder.
    struct Start {
        _dir: tempfile::TempDir,
        home: PathBuf,
        data: PathBuf,
        file: PathBuf,
    }

    impl Start {
        fn new() -> Start {
            let dir = tempfile::tempdir().unwrap();
            let home = dir.path().join("home");
            let data = dir.path().join("data");
            std::fs::create_dir_all(&home).unwrap();
            std::fs::create_dir_all(&data).unwrap();
            let file = dir.path().join("config").join("launcher.json");
            Start { home, data, file, _dir: dir }
        }

        fn openrac(&self) -> PathBuf {
            self.home.join("OpenRAC")
        }

        fn settle(&self, config: &mut Config) {
            settle_install_dir(config, Some(&self.home), Some(&self.data), Some(&self.file));
        }
    }

    /// A game set up in `install`, as the extractor leaves it: its disc image under `iso_data`.
    fn set_up_game(install: &Path) {
        let marker = data_dir(install, "rac1").join("iso_data").join("rac1").join("disc.iso");
        std::fs::create_dir_all(marker.parent().unwrap()).unwrap();
        std::fs::write(&marker, b"image").unwrap();
    }

    /// Whether [`set_up_game`]'s game is set up in `install`.
    fn set_up_game_is_in(install: &Path) -> bool {
        data_dir(install, "rac1").join("iso_data").join("rac1").join("disc.iso").is_file()
    }

    #[test]
    fn a_fresh_start_makes_the_openrac_folder_the_install_folder() {
        let start = Start::new();
        let mut config = Config::default();
        start.settle(&mut config);
        assert!(start.openrac().is_dir());
        assert_eq!(config.install_dir, Some(start.openrac()));
        assert_eq!(crate::config::load(&start.file).install_dir, Some(start.openrac()), "saved");
    }

    #[test]
    fn the_data_folders_games_move_into_the_openrac_folder() {
        let start = Start::new();
        set_up_game(&start.data);
        let mut config = Config { install_dir: Some(start.data.clone()), ..Config::default() };
        start.settle(&mut config);
        assert!(!start.data.join("active").exists());
        assert!(set_up_game_is_in(&start.openrac()));
        assert_eq!(config.install_dir, Some(start.openrac()));
        assert_eq!(crate::config::load(&start.file).install_dir, Some(start.openrac()));
    }

    #[test]
    fn an_install_folder_already_moved_is_left_as_it_is() {
        let start = Start::new();
        std::fs::create_dir_all(start.openrac()).unwrap();
        set_up_game(&start.openrac());
        let mut config = Config { install_dir: Some(start.openrac()), ..Config::default() };
        start.settle(&mut config);
        assert_eq!(config.install_dir, Some(start.openrac()));
        assert!(set_up_game_is_in(&start.openrac()));
        assert!(!start.file.exists(), "nothing to save");
    }

    #[test]
    fn games_in_both_folders_stay_where_they_are() {
        let start = Start::new();
        set_up_game(&start.data);
        set_up_game(&start.openrac());
        let mut config = Config::default();
        start.settle(&mut config);
        assert!(set_up_game_is_in(&start.data), "the OpenRAC folder's active/ is never replaced");
        assert!(set_up_game_is_in(&start.openrac()));
        assert_eq!(config.install_dir, Some(start.openrac()));
        assert_eq!(crate::config::load(&start.file).install_dir, Some(start.openrac()));
    }

    #[test]
    fn a_folder_the_player_chose_is_kept() {
        let start = Start::new();
        set_up_game(&start.data);
        let chosen = start.home.join("Games");
        let mut config = Config { install_dir: Some(chosen.clone()), ..Config::default() };
        start.settle(&mut config);
        assert_eq!(config.install_dir, Some(chosen));
        assert!(set_up_game_is_in(&start.data));
        assert!(!start.openrac().exists(), "no OpenRAC folder appears in the player's home");
        assert!(!start.file.exists());
    }

    #[test]
    fn without_an_openrac_folder_the_data_folder_is_the_install_folder() {
        let start = Start::new();
        // A home that is a file: the OpenRAC folder cannot be made in it, on any system.
        let home = start.home.join("not a folder");
        std::fs::write(&home, b"").unwrap();
        let mut config = Config::default();
        settle_install_dir(&mut config, Some(&home), Some(&start.data), Some(&start.file));
        assert_eq!(config.install_dir, Some(start.data.clone()));
        assert!(!start.file.exists(), "not saved");

        let mut config = Config::default();
        settle_install_dir(&mut config, None, Some(&start.data), Some(&start.file));
        assert_eq!(config.install_dir, Some(start.data.clone()));

        let chosen = start.home.join("Games");
        let mut config = Config { install_dir: Some(chosen.clone()), ..Config::default() };
        settle_install_dir(&mut config, None, Some(&start.data), Some(&start.file));
        assert_eq!(config.install_dir, Some(chosen));
        assert!(!start.file.exists());
    }

    #[cfg(unix)]
    #[test]
    fn a_rename_that_fails_still_points_at_the_openrac_folder() {
        use std::os::unix::fs::PermissionsExt;
        let start = Start::new();
        set_up_game(&start.data);
        let mode = |m| std::fs::Permissions::from_mode(m);
        std::fs::set_permissions(&start.data, mode(0o555)).unwrap();
        // Someone who writes anywhere (root) renames all the same: nothing to see then.
        let writable = std::fs::write(start.data.join("probe"), b"").is_ok();
        let mut config = Config::default();
        start.settle(&mut config);
        std::fs::set_permissions(&start.data, mode(0o755)).unwrap();
        if writable {
            return;
        }
        assert!(set_up_game_is_in(&start.data), "left where it was");
        assert!(!start.openrac().join("active").exists());
        assert_eq!(config.install_dir, Some(start.openrac()));
        assert_eq!(crate::config::load(&start.file).install_dir, Some(start.openrac()));
    }

    #[test]
    fn an_installed_launchers_folders_are_in_the_data_folder() {
        let install = Path::new("/home/me/OpenRAC");
        let data = data_dir(install, "rac1");
        assert_eq!(player_folder(install, "assets/levels/rac1/pal"), Some(data.join("levels").join("pal")));
        assert_eq!(player_folder(install, "assets/packed/rac1/ntsc/"), Some(data.join("packed").join("ntsc")));
        assert_eq!(
            player_folder(install, "assets/port/rac1/pal/level_00"),
            Some(data.join("port").join("pal").join("level_00"))
        );
        assert_eq!(player_folder(install, "assets/levels/rac1"), None);
        assert_eq!(player_folder(install, "assets/levels/rac1/pal/../../x"), None);
        assert_eq!(player_folder(install, "assets/godot/rac1/pal"), None);
        assert_eq!(player_folder(install, "extractor/README.md"), None);
    }

    #[test]
    fn an_earlier_set_up_moves_into_the_wanted_install_folder() {
        let tmp = std::env::temp_dir().join(format!("openrac-settle-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&tmp);
        let wanted = tmp.join("files").join("games");
        let old = tmp.join("data");
        // Nothing yet: the wanted folder, made on the first set-up.
        assert_eq!(settle_games_dir(&wanted, std::slice::from_ref(&old)), wanted);
        // A game set up in the launcher's data folder moves, with what it holds.
        std::fs::create_dir_all(old.join("active/rac1/data/iso_data")).unwrap();
        std::fs::write(old.join("active/rac1/data/iso_data/buildinfo.json"), "{}").unwrap();
        assert_eq!(settle_games_dir(&wanted, std::slice::from_ref(&old)), wanted);
        assert!(wanted.join("active/rac1/data/iso_data/buildinfo.json").is_file());
        assert!(!old.join("active").exists());
        // A set-up in the wanted folder is never replaced by an older one.
        std::fs::create_dir_all(old.join("active/rac2")).unwrap();
        assert_eq!(settle_games_dir(&wanted, &[old.clone(), wanted.clone()]), wanted);
        assert!(old.join("active/rac2").is_dir() && !wanted.join("active/rac2").exists());
        std::fs::remove_dir_all(&tmp).unwrap();
    }

    /// A set-up that cannot be moved (shared storage, where the app cannot rename its folders) is
    /// left where it is, and the install folder is the wanted one all the same.
    #[cfg(unix)]
    #[test]
    fn a_set_up_that_cannot_move_is_left_behind() {
        use std::os::unix::fs::PermissionsExt;
        let tmp = tempfile::tempdir().unwrap();
        let (wanted, old) = (tmp.path().join("files/games"), tmp.path().join("shared/OpenRAC"));
        std::fs::create_dir_all(old.join("active/rac1/data")).unwrap();
        std::fs::set_permissions(&old, std::fs::Permissions::from_mode(0o555)).unwrap();
        let stuck = std::fs::rename(old.join("active"), old.join("probe")).is_err();
        let settled = settle_games_dir(&wanted, std::slice::from_ref(&old));
        std::fs::set_permissions(&old, std::fs::Permissions::from_mode(0o755)).unwrap();
        assert_eq!(settled, wanted);
        if stuck {
            // (Root renames whatever its permissions say.)
            assert!(old.join("active/rac1/data").is_dir() && !wanted.join("active").exists());
        }
    }
}

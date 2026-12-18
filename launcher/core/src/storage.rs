//! How much space a game takes, by part: the disc image, the levels, the built game, mods, texture
//! packs, lighting, saves, logs. The game page's Storage tile shows it as a bar with a share each.
//!
//! The parts are read from the game's folder (`<install>/active/<game>/data`, install.rs) and from
//! the player's own folders (saves, saved textures). What every game shares (the shader caches,
//! the mods' own files) is listed apart and counts in no game's total.

use std::path::{Path, PathBuf};

use serde::Serialize;

/// One part of a game's space.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct StoragePart {
    /// A fixed name the page picks a colour by: `image`, `disc-files`, `levels`, `cache`, ...
    pub id: String,
    pub label: String,
    /// One short line on what it is.
    pub help: String,
    #[ts(type = "number")]
    pub bytes: u64,
}

/// A game's space, and what is shared by every game.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct StorageView {
    /// The game's own parts, the most needed first (`ORDER`); empty ones left out.
    pub parts: Vec<StoragePart>,
    #[ts(type = "number")]
    pub total: u64,
    /// Shared by every game: in no game's total.
    pub shared: Vec<StoragePart>,
    /// Free space where the game is.
    #[ts(type = "number | null")]
    pub free: Option<u64>,
}

/// What a game's space is read from.
pub struct Inputs<'a> {
    /// `<install>/active/<game>/data`.
    pub data: &'a Path,
    /// The memory card folder of each of the game's discs (saves.rs card_dir_in).
    pub card_dirs: Vec<PathBuf>,
    /// The saved-textures folder of each version (texture_packs.rs dump_dir).
    pub dump_dirs: Vec<PathBuf>,
    /// The games' shared cache folder (shader and pipeline caches; port common/cache_folder.cpp).
    pub cache: Option<PathBuf>,
    /// The mods' own files, every game's (`<data home>/mod-data`).
    pub mod_data: Option<PathBuf>,
}

/// The parts of the game folder: (id, label, help, the top-level folders in it).
const PARTS: [(&str, &str, &str, &[&str]); 8] = [
    ("levels", "Game levels", "The levels from your disc, changed into the format OpenRAC plays.", &["port"]),
    ("built", "Built game", "The game built on this computer.", &["out", "decompiler_out"]),
    ("lighting", "Enhanced lighting", "Lighting baked for Enhanced graphics.", &["probes", "probe"]),
    ("textures", "Texture packs", "Texture and model packs.", &["texture_packs", "overrides"]),
    ("mods", "Mods", "This game's mods.", &["plugins", "mods", "ng-plus-plus"]),
    ("editor", "Editor projects", "Levels from the level editor.", &["levels", "packed"]),
    ("exports", "Exports", "Models, textures and sounds you exported.", &["exports", "interface_runs"]),
    ("logs", "Logs and crash reports", "A log each time you play, and crash reports.", &["crashes"]),
];

/// The parts in the order the page lists them: what the game needs first, then what the player
/// added, then what only piles up.
const ORDER: [&str; 13] = [
    "image",
    "levels",
    "disc-files",
    "built",
    "lighting",
    "saves",
    "textures",
    "mods",
    "editor",
    "exports",
    "dumps",
    "logs",
    "other",
];

fn part(id: &str, label: &str, help: &str, bytes: u64) -> StoragePart {
    StoragePart { id: id.into(), label: label.into(), help: help.into(), bytes }
}

/// The space of one game, by part.
pub fn of(inputs: &Inputs) -> StorageView {
    let mut parts = Vec::new();
    let (image, disc_files) = iso_data(&inputs.data.join("iso_data"));
    parts.push(part("image", "Disc image", "A copy of your disc, kept to read its levels again.", image));
    parts.push(part(
        "disc-files",
        "Game program",
        "The game's own program and files, unpacked from your disc.",
        disc_files,
    ));

    let mut other = 0;
    let mut logs = 0;
    let mut counted = vec![0u64; PARTS.len()];
    for entry in std::fs::read_dir(inputs.data).into_iter().flatten().flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        if name == "iso_data" {
            continue;
        }
        let bytes = entry_size(&entry.path());
        if let Some(i) = PARTS.iter().position(|(_, _, _, dirs)| dirs.contains(&name.as_str())) {
            counted[i] += bytes;
        } else if name.ends_with(".log") || name.ends_with(".txt") || name.ends_with(".json") {
            // The session logs and the game's small state files sit at the folder's top.
            logs += bytes;
        } else {
            other += bytes;
        }
    }
    for (i, (id, label, help, _)) in PARTS.iter().enumerate() {
        let extra = if *id == "logs" { logs } else { 0 };
        parts.push(part(id, label, help, counted[i] + extra));
    }
    let sum = |dirs: &[PathBuf]| dirs.iter().map(|d| crate::places::size_of(d)).sum();
    parts.push(part("saves", "Saves", "Your memory cards for this game.", sum(&inputs.card_dirs)));
    parts.push(part("dumps", "Saved textures", "Textures saved to make a pack.", sum(&inputs.dump_dirs)));
    parts.push(part("other", "Other", "Anything else in the game's folder.", other));

    parts.retain(|p| p.bytes > 0);
    parts.sort_by_key(|p| ORDER.iter().position(|id| *id == p.id).unwrap_or(ORDER.len()));
    let total = parts.iter().map(|p| p.bytes).sum();

    let mut shared = Vec::new();
    if let Some(cache) = &inputs.cache {
        shared.push(part(
            "cache",
            "Shader cache",
            "Saved shaders, so games start and run smoothly.",
            crate::places::size_of(cache),
        ));
    }
    if let Some(mod_data) = &inputs.mod_data {
        shared.push(part("mod-data", "Mod files", "Files mods keep for themselves.", crate::places::size_of(mod_data)));
    }
    shared.retain(|p| p.bytes > 0);

    StorageView { parts, total, shared, free: crate::places::free_bytes(inputs.data) }
}

/// The disc image (each `disc.iso`, a link counted as the file it points to) and the rest of
/// `iso_data`, in bytes.
fn iso_data(dir: &Path) -> (u64, u64) {
    let (mut image, mut rest) = (0, 0);
    for entry in std::fs::read_dir(dir).into_iter().flatten().flatten() {
        let path = entry.path();
        let Ok(kind) = entry.file_type() else { continue };
        if kind.is_dir() {
            let (i, r) = iso_data(&path);
            image += i;
            rest += r;
        } else if entry.file_name() == "disc.iso" {
            image += std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
        } else {
            rest += entry_size(&path);
        }
    }
    (image, rest)
}

/// A folder's bytes, or a file's.
fn entry_size(path: &Path) -> u64 {
    if path.is_dir() {
        crate::places::size_of(path)
    } else {
        std::fs::metadata(path).map(|m| m.len()).unwrap_or(0)
    }
}

/// The games' shared cache folder, as the port names it (port/common/cache_folder.cpp): `home` is
/// HOME, or USERPROFILE on Windows; `xdg` is XDG_CACHE_HOME.
pub fn cache_folder(home: &Path, xdg: Option<&Path>) -> PathBuf {
    if cfg!(any(target_os = "macos", target_os = "ios")) {
        return home.join("Library/Caches/OpenRAC");
    }
    if cfg!(target_os = "android") {
        return home.join("cache");
    }
    match xdg.filter(|x| !x.as_os_str().is_empty()) {
        Some(xdg) => xdg.join("openrac"),
        None => home.join(".cache/openrac"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn write(path: &Path, bytes: usize) {
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, vec![0u8; bytes]).unwrap();
    }

    #[test]
    fn each_folder_counts_in_its_part_in_the_fixed_order() {
        let dir = tempfile::tempdir().unwrap();
        let data = dir.path().join("data");
        write(&data.join("iso_data/rac1/disc.iso"), 5000);
        write(&data.join("iso_data/rac1/SCES_509.16"), 300);
        write(&data.join("port/pal/level_00/a.glb"), 2000);
        write(&data.join("probes/pal/level_00.bin"), 100);
        write(&data.join("plugins/gravity/mod.so"), 50);
        write(&data.join("openrac-rac1-pal.log"), 10);
        write(&data.join("weird/x"), 7);
        let cards = dir.path().join("memcard/SCES_509.16");
        write(&cards.join("card.ps2"), 40);
        let cache = dir.path().join("cache");
        write(&cache.join("vulkan_pipelines.bin"), 900);

        let view = of(&Inputs {
            data: &data,
            card_dirs: vec![cards],
            dump_dirs: vec![dir.path().join("none")],
            cache: Some(cache),
            mod_data: None,
        });
        let got: Vec<_> = view.parts.iter().map(|p| (p.id.as_str(), p.bytes)).collect();
        assert_eq!(
            got,
            [
                ("image", 5000),
                ("levels", 2000),
                ("disc-files", 300),
                ("lighting", 100),
                ("saves", 40),
                ("mods", 50),
                ("logs", 10),
                ("other", 7)
            ]
        );
        assert_eq!(view.total, 7507);
        assert_eq!(view.shared.iter().map(|p| (p.id.as_str(), p.bytes)).collect::<Vec<_>>(), [("cache", 900)]);
    }

    #[cfg(unix)]
    #[test]
    fn a_linked_image_counts_as_the_image() {
        let dir = tempfile::tempdir().unwrap();
        let data = dir.path().join("data");
        write(&dir.path().join("discs/game.iso"), 4096);
        std::fs::create_dir_all(data.join("iso_data/rac2")).unwrap();
        std::os::unix::fs::symlink(dir.path().join("discs/game.iso"), data.join("iso_data/rac2/disc.iso")).unwrap();
        let view = of(&Inputs { data: &data, card_dirs: vec![], dump_dirs: vec![], cache: None, mod_data: None });
        assert_eq!(view.parts.iter().map(|p| (p.id.as_str(), p.bytes)).collect::<Vec<_>>(), [("image", 4096)]);
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//! A version's PCSX2 texture pack: a folder of PCSX2 replacements the game reads at the next Play.
//!
//! On desktop the player picks the pack's folder and the game reads it in place. On Android the
//! picker gives no folder path, so the player picks the pack's .zip and [`import_zip`] unpacks its
//! pictures into `<data home>/pcsx2_texture_packs/<id>/replacements`.
//!
//! The launcher checks a pack before it is used ([`check_folder`]) and the game's log after a
//! Play ([`session_problem`]), so a pack that changes nothing always says why.

use std::collections::BTreeSet;
use std::io::Read;
use std::path::{Path, PathBuf};

use serde::Serialize;

pub const ENV: &str = "OPENRAC_PCSX2_TEXTURE_PACK";

/// The largest pack a .zip may unpack to, and the largest single picture in it.
const MAX_BYTES: u64 = 32 * 1024 * 1024 * 1024;
const MAX_PICTURE: u64 = 256 * 1024 * 1024;

/// The game's log lines about the pack (port/renderer/textures/pcsx2_pack.cpp).
const LOG_LOADED: &str = "indexed replacements";
const LOG_USED: &str = "PCSX2 texture pack: first texture replaced";
const LOG_NOTHING: &str = "no pictures it can use";
const LOG_UNREADABLE: &str = "the folder cannot be read";
const LOG_LEVEL: &str = "now playing level ";

fn packs_dir(home: &Path) -> PathBuf {
    home.join("pcsx2_texture_packs")
}

fn selection_file(home: &Path, game: &str, version: &str) -> Result<PathBuf, String> {
    Ok(packs_dir(home).join(format!("{}.json", super::id(game, version)?)))
}

/// Where [`import_zip`] keeps a version's unpacked pack.
fn imported_dir(home: &Path, game: &str, version: &str) -> Result<PathBuf, String> {
    Ok(packs_dir(home).join(super::id(game, version)?))
}

pub fn selected(home: &Path, game: &str, version: &str) -> Result<Option<PathBuf>, String> {
    let file = selection_file(home, game, version)?;
    match std::fs::read_to_string(&file) {
        Ok(text) => serde_json::from_str(&text).map_err(|e| format!("{}: {e}", file.display())),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(format!("{}: {e}", file.display())),
    }
}

fn save(home: &Path, game: &str, version: &str, folder: Option<&Path>) -> Result<(), String> {
    let file = selection_file(home, game, version)?;
    let text = serde_json::to_string(&folder).map_err(|e| e.to_string())?;
    crate::differences::write_settings(&file, &text)
}

/// `SCUS_971.99` -> `SCUS-97199`, the name of a pack's folder.
fn folder_serial(serial: &str) -> String {
    serial.replace('_', "-").replace('.', "")
}

/// A disc serial as PCSX2 names a pack's folder: `SCES-50916`.
fn is_serial(name: &str) -> bool {
    let b = name.as_bytes();
    b.len() == 10 && b[..4].iter().all(u8::is_ascii_alphabetic) && b[4] == b'-' && b[5..].iter().all(u8::is_ascii_digit)
}

fn other_disc(found: &str, serial: &str) -> String {
    format!("This PCSX2 pack is made for the disc {found}, but this game is {serial}. Choose a pack made for {serial}.")
}

/// What kind of picture a pack file is, by its name, as the game reads it (pcsx2_pack.cpp).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Kind {
    /// A whole 8-bit texture: the game replaces it.
    Usable,
    /// A part of an 8-bit interface texture (`-r<hex>`): the game replaces it.
    Cropped,
    /// An extra mipmap level (`-mip1`): the game makes its own.
    Mipmap,
    /// A 4-bit texture: not replaced yet.
    FourBit,
    /// A texture without a palette (16, 24 or 32-bit): not replaced yet.
    DirectColour,
    /// A part named by its size only (`-r64x32`): not replaced.
    SizeOnly,
    /// A PCSX2 name of another kind.
    Other,
    /// Not a PCSX2 replacement at all (a readme, a preview picture).
    NotPicture,
}

fn hex(part: &str) -> bool {
    !part.is_empty() && part.len() <= 16 && part.bytes().all(|b| b.is_ascii_hexdigit())
}

/// `64x32`: a part named by its size only.
fn is_size(part: &str) -> bool {
    part.split_once('x').is_some_and(|(w, h)| w.parse::<u32>().is_ok() && h.parse::<u32>().is_ok())
}

fn kind_of_bits(bits: &str, cropped: bool) -> Kind {
    let Ok(bits) = u32::from_str_radix(bits, 16) else { return Kind::Other };
    let (psm, tw, th) = (bits & 63, (bits >> 6) & 15, (bits >> 10) & 15);
    match psm {
        _ if tw > 10 || th > 10 => Kind::Other,
        0x13 if cropped => Kind::Cropped,
        0x13 | 0x1b if !cropped => Kind::Usable,
        0x14 | 0x24 | 0x2c => Kind::FourBit,
        0x00 | 0x01 | 0x02 | 0x0a => Kind::DirectColour,
        _ => Kind::Other,
    }
}

fn classify(file_name: &str) -> Kind {
    let Some((stem, extension)) = file_name.rsplit_once('.') else { return Kind::NotPicture };
    if !extension.eq_ignore_ascii_case("png") && !extension.eq_ignore_ascii_case("dds") {
        return Kind::NotPicture;
    }
    let mut parts: Vec<&str> = stem.split('-').collect();
    let mipmap = parts.last().and_then(|p| p.strip_prefix("mip")).is_some_and(|n| n.parse::<u32>().is_ok());
    if mipmap {
        parts.pop();
    }
    let kind = match parts.as_slice() {
        [texture, palette, bits] if hex(texture) && hex(palette) && bits.len() == 8 => kind_of_bits(bits, false),
        [texture, bits] if hex(texture) && bits.len() == 8 && hex(bits) => Kind::DirectColour,
        [texture, palette, region, bits] if hex(texture) && hex(palette) && bits.len() == 8 => {
            match region.strip_prefix('r') {
                Some(r) if hex(r) => kind_of_bits(bits, true),
                Some(r) if is_size(r) => Kind::SizeOnly,
                _ => Kind::Other,
            }
        }
        [texture, region, bits] if hex(texture) && region.starts_with('r') && bits.len() == 8 => Kind::DirectColour,
        _ => Kind::NotPicture,
    };
    match kind {
        Kind::NotPicture => Kind::NotPicture,
        _ if mipmap => Kind::Mipmap,
        kind => kind,
    }
}

/// What a pack holds, by what the game can do with each picture.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, ts_rs::TS)]
#[ts(rename = "Pcsx2PackCheck")]
#[serde(rename_all = "camelCase")]
pub struct Check {
    /// Pictures the game uses.
    pub usable: u32,
    /// Pictures the game leaves out (extra mipmap levels included).
    pub skipped: u32,
    /// A line for the player when part of the pack (or all of it) cannot be used.
    pub warning: Option<String>,
}

#[derive(Default)]
struct Counts {
    usable: u32,
    mipmap: u32,
    four_bit: u32,
    direct: u32,
    size_only: u32,
    other: u32,
}

impl Counts {
    fn add(&mut self, kind: Kind) {
        match kind {
            Kind::Usable | Kind::Cropped => self.usable += 1,
            Kind::Mipmap => self.mipmap += 1,
            Kind::FourBit => self.four_bit += 1,
            Kind::DirectColour => self.direct += 1,
            Kind::SizeOnly => self.size_only += 1,
            Kind::Other => self.other += 1,
            Kind::NotPicture => {}
        }
    }

    fn check(&self) -> Check {
        // Mipmap levels are not needed (the game makes its own), so they are not a warning.
        let unused = self.four_bit + self.direct + self.size_only + self.other;
        let mut reasons = Vec::new();
        for (count, what) in [
            (self.four_bit, "4-bit textures"),
            (self.direct, "textures without a palette"),
            (self.size_only, "parts named by size only"),
            (self.other, "other texture formats"),
        ] {
            if count > 0 {
                reasons.push(format!("{count} {what}"));
            }
        }
        let reasons = reasons.join(", ");
        let warning = if self.usable == 0 {
            Some(if unused == 0 {
                "This folder has no PCSX2 replacement pictures (PNG or DDS named by PCSX2).".to_string()
            } else {
                format!("OpenRAC cannot use any picture of this PCSX2 pack yet: it holds only {reasons}.")
            })
        } else if unused > 0 {
            Some(format!(
                "OpenRAC uses {} pictures of this PCSX2 pack. It cannot use {unused} yet ({reasons}): those textures stay as on the disc.",
                self.usable
            ))
        } else {
            None
        };
        Check { usable: self.usable, skipped: unused + self.mipmap, warning }
    }
}

/// Every picture under `folder`, checked by its name.
pub fn check_folder(folder: &Path) -> Result<Check, String> {
    let mut counts = Counts::default();
    let mut pending = vec![folder.to_path_buf()];
    while let Some(dir) = pending.pop() {
        for entry in std::fs::read_dir(&dir).map_err(|e| format!("{}: {e}", dir.display()))? {
            let entry = entry.map_err(|e| e.to_string())?;
            let kind = entry.file_type().map_err(|e| e.to_string())?;
            if kind.is_dir() {
                pending.push(entry.path());
            } else if kind.is_file() {
                counts.add(classify(&entry.file_name().to_string_lossy()));
            }
        }
    }
    Ok(counts.check())
}

/// The serial folder names under `dir` and in it, for a pack picked for the wrong disc.
fn serials_near(dir: &Path) -> BTreeSet<String> {
    let mut found = BTreeSet::new();
    for path in [Some(dir), dir.parent()].into_iter().flatten() {
        if let Some(name) = path.file_name().map(|n| n.to_string_lossy().into_owned()) {
            if is_serial(&name) {
                found.insert(name);
            }
        }
    }
    if let Ok(entries) = std::fs::read_dir(dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if is_serial(&name) && entry.path().is_dir() {
                found.insert(name);
            }
        }
    }
    found
}

/// Picks a pack folder: the textures root, the matching serial folder, or its replacements folder.
/// An empty `source` clears the selection, and removes a pack [`import_zip`] unpacked.
pub fn select(home: &Path, game: &str, version: &str, serial: &str, source: &str) -> Result<Option<Check>, String> {
    if source.is_empty() {
        remove_imported(home, game, version)?;
        save(home, game, version, None)?;
        return Ok(None);
    }
    let source = Path::new(source);
    let serial = folder_serial(serial);
    let folder = if source.join(&serial).join("replacements").is_dir() {
        source.join(&serial).join("replacements")
    } else if source.file_name().is_some_and(|name| name == serial.as_str()) {
        source.join("replacements")
    } else if source.file_name().is_some_and(|name| name == "replacements")
        && source.parent().and_then(Path::file_name).is_some_and(|name| name == serial.as_str())
    {
        source.to_path_buf()
    } else {
        let others: Vec<String> = serials_near(source).into_iter().filter(|s| *s != serial).collect();
        return Err(match others.first() {
            Some(found) => other_disc(found, &serial),
            None => format!("Choose the pack's textures folder, its {serial} folder, or its replacements folder."),
        });
    };
    if !folder.is_absolute() || !folder.is_dir() {
        return Err(format!("The {serial} folder has no replacements folder."));
    }
    let check = check_folder(&folder)?;
    if check.usable == 0 {
        return Err(check.warning.unwrap_or_default());
    }
    save(home, game, version, Some(&folder))?;
    Ok(Some(check))
}

fn remove_imported(home: &Path, game: &str, version: &str) -> Result<(), String> {
    let dir = imported_dir(home, game, version)?;
    match std::fs::remove_dir_all(&dir) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(format!("{}: {e}", dir.display())),
        _ => Ok(()),
    }
}

/// The part of a .zip's paths that leads to its pictures: `textures/SCUS-97199/replacements/`.
fn zip_prefix(names: &[String], serial: &str) -> Result<String, String> {
    let ours = names.iter().find_map(|name| {
        let at = name.find(&format!("{serial}/replacements/"))?;
        (at == 0 || name.as_bytes()[at - 1] == b'/')
            .then(|| name[..at + serial.len() + "/replacements/".len()].to_string())
    });
    if let Some(prefix) = ours {
        return Ok(prefix);
    }
    let others: BTreeSet<&str> =
        names.iter().flat_map(|n| n.split('/')).filter(|part| is_serial(part) && *part != serial).collect();
    if let Some(found) = others.first() {
        return Err(other_disc(found, serial));
    }
    // A pack zipped from inside its folder: the pictures are at the top or under `replacements/`.
    Ok(names
        .iter()
        .find_map(|name| {
            let at = name.find("replacements/")?;
            (at == 0 || name.as_bytes()[at - 1] == b'/').then(|| name[..at + "replacements/".len()].to_string())
        })
        .unwrap_or_default())
}

fn write_error(target: &Path, e: std::io::Error) -> String {
    if e.kind() == std::io::ErrorKind::StorageFull {
        "Not enough free space to unpack the PCSX2 pack. Free some space and try again.".to_string()
    } else {
        format!("{}: {e}", target.display())
    }
}

/// Unpacks a PCSX2 pack's .zip (Android, where the picker gives no folder) and selects it. Only
/// the pictures of this disc's `replacements` folder are kept; the rest of the .zip is left out.
pub fn import_zip(home: &Path, game: &str, version: &str, serial: &str, zip: &Path) -> Result<Check, String> {
    let serial = folder_serial(serial);
    let file = std::fs::File::open(zip).map_err(|e| format!("{}: {e}", zip.display()))?;
    let mut archive = zip::ZipArchive::new(file)
        .map_err(|_| "This file is not a .zip. Unpack a .7z or .rar pack and zip its folder first.".to_string())?;
    let mut names = Vec::with_capacity(archive.len());
    for i in 0..archive.len() {
        let entry = archive.by_index_raw(i).map_err(|e| e.to_string())?;
        names.push(entry.name().map_err(|e| e.to_string())?.replace('\\', "/"));
    }
    let prefix = zip_prefix(&names, &serial)?;

    let dest = imported_dir(home, game, version)?;
    let staging = packs_dir(home).join(format!(".{}.importing", super::id(game, version)?));
    let _ = std::fs::remove_dir_all(&staging);
    let mut counts = Counts::default();
    let mut total: u64 = 0;
    let unpack = |archive: &mut zip::ZipArchive<std::fs::File>, counts: &mut Counts, total: &mut u64| {
        for (i, name) in names.iter().enumerate() {
            let Some(rel) = name.strip_prefix(&prefix) else { continue };
            let file_name = rel.rsplit('/').next().unwrap_or_default();
            let kind = classify(file_name);
            if kind == Kind::NotPicture || rel.split('/').any(|p| p == ".." || p.is_empty()) || rel.contains(':') {
                continue;
            }
            let mut entry = archive.by_index(i).map_err(|e| e.to_string())?;
            if entry.is_dir() || entry.is_symlink() || entry.enclosed_name().is_none() {
                continue;
            }
            *total = total.saturating_add(entry.size());
            if *total > MAX_BYTES || entry.size() > MAX_PICTURE {
                return Err("The .zip is too large to be a PCSX2 texture pack.".to_string());
            }
            counts.add(kind);
            if kind == Kind::Mipmap {
                // The game makes its own mipmaps: the extra levels would only take space.
                continue;
            }
            let target = staging.join("replacements").join(rel);
            if let Some(parent) = target.parent() {
                std::fs::create_dir_all(parent).map_err(|e| write_error(parent, e))?;
            }
            let mut out = std::fs::File::create(&target).map_err(|e| write_error(&target, e))?;
            std::io::copy(&mut (&mut entry).take(MAX_PICTURE + 1), &mut out).map_err(|e| write_error(&target, e))?;
        }
        Ok::<(), String>(())
    };
    if let Err(e) = unpack(&mut archive, &mut counts, &mut total) {
        let _ = std::fs::remove_dir_all(&staging);
        return Err(e);
    }
    let check = counts.check();
    if check.usable == 0 {
        let _ = std::fs::remove_dir_all(&staging);
        return Err(check.warning.unwrap_or_default());
    }
    remove_imported(home, game, version)?;
    std::fs::rename(&staging, &dest).map_err(|e| {
        let _ = std::fs::remove_dir_all(&staging);
        format!("{}: {e}", dest.display())
    })?;
    save(home, game, version, Some(&dest.join("replacements")))?;
    Ok(check)
}

/// Why the selected pack changed nothing in the last Play, read from the game's log
/// (`<data>/openrac-<id>.log`); None when it worked, or there is nothing to tell.
pub fn session_problem(home: &Path, data: &Path, game: &str, version: &str) -> Result<Option<String>, String> {
    let Some(folder) = selected(home, game, version)? else { return Ok(None) };
    let id = super::id(game, version)?;
    let log = data.join(format!("openrac-{id}.log"));
    let modified = |p: &Path| std::fs::metadata(p).and_then(|m| m.modified()).ok();
    // A log from before the pack was picked says nothing about it.
    match (modified(&log), modified(&selection_file(home, game, version)?)) {
        (Some(played), Some(picked)) if played >= picked => {}
        _ => return Ok(None),
    }
    let text = std::fs::read(&log).map_err(|e| format!("{}: {e}", log.display()))?;
    let text = String::from_utf8_lossy(&text);
    let about = |marker: &str| text.lines().any(|l| l.contains("PCSX2 texture pack") && l.contains(marker));
    Ok(if text.contains(LOG_USED) {
        None
    } else if about(LOG_UNREADABLE) || !folder.is_dir() {
        Some("The game could not read the PCSX2 pack's folder. Choose the pack again.".to_string())
    } else if about(LOG_NOTHING) {
        Some("The game found no pictures it can use in the PCSX2 pack.".to_string())
    } else if !about(LOG_LOADED) {
        // Mods were off for this Play, or the game is older than the pack check.
        None
    } else if text.contains(LOG_LEVEL) {
        Some(
            "The game read the PCSX2 pack, but none of its pictures matched a texture. The pack is probably made for another version or region of the game."
                .to_string(),
        )
    } else {
        None
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    fn selection_accepts_each_folder_level_and_persists_per_version() {
        let temp = tempfile::tempdir().unwrap();
        let root = temp.path().join("HD pack with spaces");
        let serial = root.join("SCUS-97199");
        let folder = serial.join("replacements");
        std::fs::create_dir_all(folder.join("Interface")).unwrap();
        std::fs::write(folder.join("Interface/abc-def-r1000000100000-00005153.DDS"), b"DDS ").unwrap();
        let home = temp.path().join("home");
        for source in [&root, &serial, &folder] {
            select(&home, "rac1", "ntsc", "SCUS_971.99", source.to_str().unwrap()).unwrap();
            assert_eq!(selected(&home, "rac1", "ntsc").unwrap(), Some(folder.clone()));
        }
        assert_eq!(selected(&home, "rac1", "pal").unwrap(), None);
        // Invalid selections preserve the last working pack.
        assert!(select(&home, "rac1", "ntsc", "SCUS_971.99", home.to_str().unwrap()).is_err());
        assert_eq!(selected(&home, "rac1", "ntsc").unwrap(), Some(folder.clone()));
        select(&home, "rac1", "ntsc", "SCUS_971.99", "").unwrap();
        assert_eq!(selected(&home, "rac1", "ntsc").unwrap(), None);
        // Clearing a picked folder never touches it.
        assert!(folder.is_dir());
    }

    #[test]
    fn selection_rejects_other_discs_and_folders_without_replacements() {
        let temp = tempfile::tempdir().unwrap();
        let root = temp.path().join("textures");
        let folder = root.join("SCES-50916/replacements");
        std::fs::create_dir_all(&folder).unwrap();
        let home = temp.path().join("home");
        assert!(select(&home, "rac1", "pal", "SCES_509.16", root.to_str().unwrap()).is_err());
        std::fs::write(folder.join("abc-def-00001153.png"), b"PNG").unwrap();
        select(&home, "rac1", "pal", "SCES_509.16", root.to_str().unwrap()).unwrap();
        for source in [&root, &folder] {
            let error = select(&home, "rac1", "ntsc", "SCUS_971.99", source.to_str().unwrap()).unwrap_err();
            assert!(error.contains("SCES-50916") && error.contains("SCUS-97199"), "{error}");
        }
        assert_eq!(selected(&home, "rac1", "ntsc").unwrap(), None);
    }

    #[test]
    fn names_are_sorted_as_the_game_reads_them() {
        assert_eq!(classify("93d27a94c8e1f0a4-1a2b3c4d5e6f7081-00005153.png"), Kind::Usable);
        assert_eq!(classify("abc-def-0000515b.dds"), Kind::Usable);
        assert_eq!(classify("abc-def-r1000000100000-00005153.DDS"), Kind::Cropped);
        assert_eq!(classify("abc-def-00005153-mip1.png"), Kind::Mipmap);
        assert_eq!(classify("abc-def-00005154.png"), Kind::FourBit);
        assert_eq!(classify("abc-00005140.png"), Kind::DirectColour);
        assert_eq!(classify("abc-def-r64x32-00005153.png"), Kind::SizeOnly);
        assert_eq!(classify("abc-def-00005111.png"), Kind::Other);
        assert_eq!(classify("preview.png"), Kind::NotPicture);
        assert_eq!(classify("abc-def-00005153.jpg"), Kind::NotPicture);
    }

    #[test]
    fn a_pack_of_unusable_pictures_is_refused_and_a_mixed_one_warns() {
        let temp = tempfile::tempdir().unwrap();
        let folder = temp.path().join("SCUS-97199/replacements");
        std::fs::create_dir_all(&folder).unwrap();
        std::fs::write(folder.join("abc-def-00005154.png"), b"").unwrap();
        std::fs::write(folder.join("abd-00005140.png"), b"").unwrap();
        let home = temp.path().join("home");
        let error = select(&home, "rac1", "ntsc", "SCUS_971.99", folder.to_str().unwrap()).unwrap_err();
        assert!(error.contains("1 4-bit textures") && error.contains("without a palette"), "{error}");
        std::fs::write(folder.join("abc-def-00005153.png"), b"").unwrap();
        std::fs::write(folder.join("abc-def-00005153-mip1.png"), b"").unwrap();
        let check = select(&home, "rac1", "ntsc", "SCUS_971.99", folder.to_str().unwrap()).unwrap().unwrap();
        assert_eq!((check.usable, check.skipped), (1, 3));
        assert!(check.warning.unwrap().contains("cannot use 2 yet"));
    }

    fn zip_of(path: &Path, files: &[&str]) {
        let mut zip = zip::ZipWriter::new(std::fs::File::create(path).unwrap());
        for name in files {
            zip.start_file(*name, zip::write::SimpleFileOptions::default()).unwrap();
            zip.write_all(b"picture").unwrap();
        }
        zip.finish().unwrap();
    }

    #[test]
    fn a_zip_unpacks_only_its_disc_pictures_and_clearing_removes_them() {
        let temp = tempfile::tempdir().unwrap();
        let home = temp.path().join("home");
        let pack = temp.path().join("pack.zip");
        zip_of(
            &pack,
            &[
                "HD Pack/textures/SCUS-97199/replacements/Interface/abc-def-00005153.png",
                "HD Pack/textures/SCUS-97199/replacements/abc-def-00005153-mip1.png",
                "HD Pack/textures/SCUS-97199/replacements/abc-def-00005154.png",
                "HD Pack/readme.txt",
            ],
        );
        let check = import_zip(&home, "rac1", "ntsc", "SCUS_971.99", &pack).unwrap();
        assert_eq!(check.usable, 1);
        assert!(check.warning.is_some());
        let folder = selected(&home, "rac1", "ntsc").unwrap().unwrap();
        assert!(folder.join("Interface/abc-def-00005153.png").is_file());
        assert!(!folder.join("abc-def-00005153-mip1.png").exists());
        assert!(!home.join("pcsx2_texture_packs/rac1-ntsc/readme.txt").exists());
        assert_eq!(check_folder(&folder).unwrap().usable, 1);

        let error = import_zip(&home, "rac1", "pal", "SCES_509.16", &pack).unwrap_err();
        assert!(error.contains("SCUS-97199") && error.contains("SCES-50916"), "{error}");

        select(&home, "rac1", "ntsc", "SCUS_971.99", "").unwrap();
        assert!(!folder.exists());
        assert_eq!(selected(&home, "rac1", "ntsc").unwrap(), None);
    }

    #[test]
    fn a_zip_of_the_replacements_folder_itself_is_taken_whole() {
        let temp = tempfile::tempdir().unwrap();
        let home = temp.path().join("home");
        let pack = temp.path().join("pack.zip");
        zip_of(&pack, &["abc-def-00005153.png", "Shared/abd-def-00005153.dds"]);
        assert_eq!(import_zip(&home, "rac1", "pal", "SCES_509.16", &pack).unwrap().usable, 2);
        let only_four_bit = temp.path().join("four.zip");
        zip_of(&only_four_bit, &["replacements/abc-def-00005154.png"]);
        assert!(import_zip(&home, "rac1", "pal", "SCES_509.16", &only_four_bit).is_err());
        // A refused .zip leaves the pack before it.
        assert!(selected(&home, "rac1", "pal").unwrap().unwrap().join("abc-def-00005153.png").is_file());
    }

    #[test]
    fn the_last_play_says_why_a_pack_changed_nothing() {
        let temp = tempfile::tempdir().unwrap();
        let home = temp.path().join("home");
        let data = temp.path().join("data");
        std::fs::create_dir_all(&data).unwrap();
        let folder = temp.path().join("SCUS-97199/replacements");
        std::fs::create_dir_all(&folder).unwrap();
        std::fs::write(folder.join("abc-def-00005153.png"), b"").unwrap();
        let problem = |log: &str| {
            std::fs::write(data.join("openrac-rac1-ntsc.log"), log).unwrap();
            session_problem(&home, &data, "rac1", "ntsc").unwrap()
        };
        assert_eq!(problem("[info] now playing level 3\n"), None);
        select(&home, "rac1", "ntsc", "SCUS_971.99", folder.to_str().unwrap()).unwrap();
        let loaded = "[info] PCSX2 texture pack /p: 10 indexed replacements, 0 cropped\n";
        assert_eq!(problem(&format!("{loaded}[info] {LOG_USED}\n[info] now playing level 3\n")), None);
        assert!(problem(&format!("{loaded}[info] now playing level 3\n"))
            .unwrap()
            .contains("another version or region"));
        // Still at the title screen: too early to tell.
        assert_eq!(problem(loaded), None);
        assert!(problem("[warn] PCSX2 texture pack /p: no pictures it can use\n").is_some());
        // Mods off for that Play: the game never read the pack.
        assert_eq!(problem("[info] now playing level 3\n"), None);
        std::fs::remove_dir_all(&folder).unwrap();
        assert!(problem(loaded).unwrap().contains("could not read"));
    }
}

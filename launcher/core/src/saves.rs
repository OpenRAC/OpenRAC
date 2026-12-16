// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

//! Save file management prototype for OpenRAC games.
//!
//! The PC runtime answers memory card requests from a directory on the host:
//! - macOS: `~/Library/Application Support/OpenRAC/memcard/<SERIAL>`
//! - Windows: `%LOCALAPPDATA%\openrac\memcard\<SERIAL>`
//! - Linux/other: `~/.local/share/openrac/memcard/<SERIAL>` (or `$XDG_DATA_HOME/openrac/memcard/<SERIAL>`)
//!
//! Inside each game's serial folder, the PS2 memory card folder (e.g. `BESCES-50916RATCHET`)
//! holds `icon.sys`, `static.ico`, and save files `save0.bin` ... `save4.bin`.
//! This module reads, backs up, restores, and inspects these save files.

use serde::{Deserialize, Serialize};
use std::ffi::OsString;
use std::fs;
use std::path::{Path, PathBuf};

/// One mod a save was played with, as the mark beside it names it (`save0.mods`).
#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct SaveMod {
    pub id: String,
    #[serde(default)]
    pub version: Option<String>,
}

/// The mark the game writes beside a save that has mods in it (port/game/common/lib/mc.c).
/// The save file itself is never changed: its header has no room and every section carries a CRC,
/// and a real memory card must still take the file.
#[derive(Debug, Clone, Deserialize)]
struct SaveMark {
    #[serde(default)]
    format: u32,
    #[serde(default)]
    mods: Vec<SaveMod>,
}

/// The mark format that names only mods that changed the game. Older marks also named the
/// port's built-ins and input mods, so they say nothing about the save.
const SAVE_MARK_FORMAT: u32 = 2;

/// The mods a save has in it, from `<save>.mods` beside it; `None` when there is no mark
/// (nothing modded the game), when the mark is of an older format and when it cannot be read.
fn save_mods(save_path: &Path) -> Option<Vec<SaveMod>> {
    let mark = PathBuf::from(format!("{}.mods", save_path.to_string_lossy()));
    let text = fs::read_to_string(mark).ok()?;
    let read: SaveMark = serde_json::from_str(&text).ok()?;
    (read.format == SAVE_MARK_FORMAT && !read.mods.is_empty()).then_some(read.mods)
}

#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct SaveSlotInfo {
    pub slot_index: usize,
    pub filename: String,
    pub path: String,
    pub size: u64,
    pub exists: bool,
    pub is_empty: bool,
    /// Number of bolts collected in this save file.
    pub bolts: Option<u32>,
    /// Planet ID where save was created.
    pub planet_id: Option<u32>,
    /// Human-readable planet name (e.g. Veldin, Novalis, Kerwan).
    pub planet_name: Option<String>,
    /// ISO-8601 formatted timestamp if decoded from in-game save metadata or file mtime.
    pub timestamp: Option<String>,
    pub modified_millis: Option<u64>,
    /// The save editor can open it (a game in it, and a game whose saves it knows).
    pub editable: bool,
    /// The mods this save was last written with, from the mark beside it; `None` for a save
    /// played without mods. Editing a save here neither adds nor clears the mark.
    pub mods: Option<Vec<SaveMod>>,
}

/// A save of a party's, in the co-op folder beside the game's (`<game's folder>-coop`). The game
/// writes these while a party plays, never the player's own slots (port/game/common/lib/mc.c); they
/// are started from the game's Multiplayer pages, so this list only shows them.
#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct CoopSaveInfo {
    pub slot_index: usize,
    pub path: String,
    pub bolts: Option<u32>,
    pub planet_name: Option<String>,
    pub timestamp: Option<String>,
    /// Whose party it was, from the note beside the save (`save0.bin.party`: the multiplayer mod's).
    pub host: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct SaveBackupInfo {
    pub name: String,
    pub path: String,
    /// What the backup is called, for people: the note it was taken with ("before the last boss",
    /// "Before editing slot 2"); None when it was taken without one. See [`backup_note`].
    #[serde(default)]
    pub note: Option<String>,
    pub created_millis: u64,
    pub total_size: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct GameSaveStatus {
    pub serial: String,
    pub memcard_dir: String,
    pub exists: bool,
    pub game_folder_name: Option<String>,
    pub title: Option<String>,
    pub slots: Vec<SaveSlotInfo>,
    /// The parties' saves; the player's own are `slots`.
    #[serde(default)]
    pub coop_saves: Vec<CoopSaveInfo>,
    pub backups: Vec<SaveBackupInfo>,
}

/// The player's own save folder (Settings, `Config::save_dir`), as the app last set it: what
/// [`get_memcard_dir`] answers from, for the save manager's every page.
static CARD_ROOT: std::sync::RwLock<Option<PathBuf>> = std::sync::RwLock::new(None);

/// Sets the player's own save folder, or with `None` goes back to the default. The app calls it
/// when the settings are read and each time they are saved.
pub fn set_card_root(dir: Option<PathBuf>) {
    *CARD_ROOT.write().unwrap_or_else(|e| e.into_inner()) = dir.filter(|d| !d.as_os_str().is_empty());
}

#[cfg(test)]
thread_local! {
    /// The save folder `custom_card_root()` answers on this test's thread instead of the app's.
    static TEST_CARD_ROOT: std::cell::RefCell<Option<PathBuf>> = const { std::cell::RefCell::new(None) };
}

/// Runs `f` with `custom_card_root()` answering `dir` on the calling thread; tests only.
#[cfg(test)]
pub fn with_card_root<T>(dir: &Path, f: impl FnOnce() -> T) -> T {
    TEST_CARD_ROOT.with(|cell| *cell.borrow_mut() = Some(dir.to_path_buf()));
    let result = f();
    TEST_CARD_ROOT.with(|cell| *cell.borrow_mut() = None);
    result
}

/// The player's own save folder, if one is set.
pub fn custom_card_root() -> Option<PathBuf> {
    #[cfg(test)]
    if let Some(dir) = TEST_CARD_ROOT.with(|cell| cell.borrow().clone()) {
        return Some(dir);
    }
    CARD_ROOT.read().unwrap_or_else(|e| e.into_inner()).clone()
}

/// The folder that holds every game's memory card: the player's own, or `<data_home>/memcard`.
pub fn card_root_in(data_home: &Path) -> PathBuf {
    custom_card_root().unwrap_or_else(|| data_home.join("memcard"))
}

/// A game's memory card folder under the save folder `save_dir` (the settings' own, or `None`
/// for the default under the data home).
pub fn card_dir_in(save_dir: Option<&Path>, serial: &str) -> PathBuf {
    match save_dir.filter(|d| !d.as_os_str().is_empty()) {
        Some(dir) => dir.join(serial),
        None => data_home().join("memcard").join(serial),
    }
}

/// Returns the host directory where OpenRAC stores memory cards for the given serial: the
/// player's own save folder if one is set, else the default under the data home.
pub fn get_memcard_dir(serial: &str) -> PathBuf {
    card_root_in(&data_home()).join(serial)
}

/// Copies only the per-disc cards into a new save root, keeping both existing saves and the
/// old copies. The new root may be inside the old root, but never inside one of its cards.
pub fn copy_cards(from: &Path, to: &Path) -> Result<usize, String> {
    if !from.is_dir() {
        return Ok(0);
    }
    let from = fs::canonicalize(from).map_err(|e| e.to_string())?;
    let to = copy_destination(to)?;
    if from == to {
        return Ok(0);
    }
    // Snapshot the cards before creating anything. A home folder chosen by mistake must not
    // bring along its documents, or the new destination itself on a later change of folder.
    let mut cards = Vec::new();
    let mut entries = Vec::new();
    for entry in fs::read_dir(&from).map_err(|e| e.to_string())? {
        let entry = entry.map_err(|e| e.to_string())?;
        let name = entry.file_name();
        if !name.to_str().is_some_and(|s| crate::save_transfer::card_folder_name(s).is_some()) {
            continue;
        }
        let kind = entry.file_type().map_err(|e| e.to_string())?;
        if kind.is_symlink() {
            return Err(format!("{} is a link, not a memory card folder", entry.path().display()));
        }
        if !kind.is_dir() {
            continue;
        }
        cards.push(fs::canonicalize(entry.path()).map_err(|e| e.to_string())?);
        card_copy_entries(&from, Path::new(&name), &mut entries)?;
    }
    // Resolve aliases, including an existing ancestor of a not-yet-created destination.
    // Check every card before writing: an error must not leave some cards migrated already.
    if cards.iter().any(|card| to.starts_with(card)) {
        return Err("The save folder can't be inside a game's memory card folder.".into());
    }
    for (relative, _) in &entries {
        let mut destination = to.clone();
        for part in relative.components() {
            destination.push(part);
            match fs::symlink_metadata(&destination) {
                Ok(meta) if meta.file_type().is_symlink() => {
                    return Err(format!("{} is a link, not a save destination", destination.display()));
                }
                Err(e) if e.kind() != std::io::ErrorKind::NotFound => return Err(e.to_string()),
                _ => {}
            }
        }
        if cards.iter().any(|card| destination.starts_with(card)) {
            return Err("The save destination overlaps an existing memory card.".into());
        }
    }
    let mut copied = 0;
    for (relative, directory) in entries {
        let (src, dst) = (from.join(&relative), to.join(&relative));
        if directory {
            fs::create_dir_all(&dst).map_err(|e| e.to_string())?;
        } else {
            // create_new also keeps a save created since the preflight; never overwrite it.
            let mut output = match fs::File::options().write(true).create_new(true).open(&dst) {
                Ok(file) => file,
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e.to_string()),
            };
            let mut input = fs::File::open(&src).map_err(|e| e.to_string())?;
            std::io::copy(&mut input, &mut output).map_err(|e| e.to_string())?;
            if let Ok(time) = input.metadata().and_then(|m| m.modified()) {
                let _ = output.set_modified(time);
            }
            copied += 1;
        }
    }
    Ok(copied)
}

/// Resolve existing ancestors without creating the destination, respecting links before `..`.
fn copy_destination(path: &Path) -> Result<PathBuf, String> {
    let mut resolved = PathBuf::new();
    for component in std::path::absolute(path).map_err(|e| e.to_string())?.components() {
        match component {
            std::path::Component::ParentDir => {
                resolved.pop();
            }
            std::path::Component::CurDir => {}
            _ => resolved.push(component),
        }
        match fs::canonicalize(&resolved) {
            Ok(path) => resolved = path,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(e.to_string()),
        }
    }
    Ok(resolved)
}

/// Include backups and mod sidecars within a card, but never follow links into other data.
fn card_copy_entries(root: &Path, relative: &Path, entries: &mut Vec<(PathBuf, bool)>) -> Result<(), String> {
    entries.push((relative.to_path_buf(), true));
    for entry in fs::read_dir(root.join(relative)).map_err(|e| e.to_string())? {
        let entry = entry.map_err(|e| e.to_string())?;
        let kind = entry.file_type().map_err(|e| e.to_string())?;
        let relative = relative.join(entry.file_name());
        if kind.is_dir() {
            card_copy_entries(root, &relative, entries)?;
        } else if kind.is_file() {
            entries.push((relative, false));
        } else {
            return Err(format!("{} is not a regular save file or folder", root.join(relative).display()));
        }
    }
    Ok(())
}

#[cfg(test)]
thread_local! {
    /// The data folder `data_home()` answers on this test's thread instead of the user's, so a
    /// test never reads the settings of whoever runs it (`with_data_home`).
    static TEST_DATA_HOME: std::cell::RefCell<Option<PathBuf>> = const { std::cell::RefCell::new(None) };
}

/// Runs `f` with `data_home()` answering `home` on the calling thread; tests only.
#[cfg(test)]
pub fn with_data_home<T>(home: &Path, f: impl FnOnce() -> T) -> T {
    TEST_DATA_HOME.with(|cell| *cell.borrow_mut() = Some(home.to_path_buf()));
    let result = f();
    TEST_DATA_HOME.with(|cell| *cell.borrow_mut() = None);
    result
}

/// OpenRAC's data folder, where the games keep their memory cards (`memcard/`) and settings
/// (`settings/`): the port's own `data_home()` (port/game/common/program/options.cpp), from the
/// same variables.
pub fn data_home() -> PathBuf {
    #[cfg(test)]
    if let Some(home) = TEST_DATA_HOME.with(|cell| cell.borrow().clone()) {
        return home;
    }
    if cfg!(any(target_os = "macos", target_os = "ios")) {
        return dirs_home().join("Library/Application Support/OpenRAC");
    }
    // Windows: %LOCALAPPDATA%\openrac, whatever folder the game was started in (at its start,
    // the game moves there what it kept before in HOME's or that folder's .local/share/openrac).
    if cfg!(windows) {
        if let Some(home) = windows_data_home(std::env::var_os("LOCALAPPDATA"), crate::detect::home_dir()) {
            return home;
        }
    }
    std::env::var_os("XDG_DATA_HOME")
        .filter(|xdg| !xdg.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| dirs_home().join(".local/share"))
        .join("openrac")
}

/// The Windows data folder from `%LOCALAPPDATA%` (`local_app_data`, unless empty), else from the
/// user's profile folder (`profile`); `None` with neither.
fn windows_data_home(local_app_data: Option<OsString>, profile: Option<PathBuf>) -> Option<PathBuf> {
    if let Some(local) = local_app_data.filter(|value| !value.is_empty()) {
        return Some(PathBuf::from(local).join("openrac"));
    }
    profile.map(|profile| profile.join("AppData").join("Local").join("openrac"))
}

fn dirs_home() -> PathBuf {
    std::env::var_os("HOME").map(PathBuf::from).unwrap_or_else(|| PathBuf::from("."))
}

/// The folders some development builds of the launcher kept in the install folder: the memory
/// cards and the settings, which belong in [`data_home`].
const INSTALL_FOLDERS: [&str; 2] = ["memcard", "settings"];

/// Moves the memory cards and settings found in the install folder `install` into `to`'s
/// `migrated/`, beside the ones in use, which it never replaces: a file already in `migrated/` is
/// kept. A folder leaves `install` only once each of its files is copied, so a copy that failed is
/// tried again at the next start. Returns how many files were copied.
pub fn migrate_install_saves(install: &Path, to: &Path) -> Result<usize, String> {
    let target = to.join("migrated");
    let mut copied = 0;
    for name in INSTALL_FOLDERS {
        let from = install.join(name);
        if !from.is_dir() || from == to.join(name) {
            continue;
        }
        copied += copy_missing(&from, &target.join(name))?;
        fs::remove_dir_all(&from).map_err(|e| format!("{} is copied but stays: {e}", from.display()))?;
    }
    Ok(copied)
}

/// Copies the files of `from` into `to` that `to` does not have yet, keeping their times (the Saves
/// page shows them). Returns how many were copied.
fn copy_missing(from: &Path, to: &Path) -> Result<usize, String> {
    fs::create_dir_all(to).map_err(|e| format!("{}: {e}", to.display()))?;
    let mut copied = 0;
    for entry in fs::read_dir(from).map_err(|e| format!("{}: {e}", from.display()))?.flatten() {
        let (src, dst) = (entry.path(), to.join(entry.file_name()));
        if src.is_dir() {
            copied += copy_missing(&src, &dst)?;
        } else if !dst.exists() {
            fs::copy(&src, &dst).map_err(|e| format!("{}: {e}", src.display()))?;
            if let Ok(time) = entry.metadata().and_then(|m| m.modified()) {
                let _ = fs::File::options().write(true).open(&dst).and_then(|f| f.set_modified(time));
            }
            copied += 1;
        }
    }
    Ok(copied)
}

/// Decode BCD (Binary Coded Decimal) byte: e.g. 0x26 -> 26.
fn decode_bcd(byte: u8) -> Option<u32> {
    let high = (byte >> 4) as u32;
    let low = (byte & 0x0F) as u32;
    if high <= 9 && low <= 9 {
        Some(high * 10 + low)
    } else {
        None
    }
}

/// The save's clock (record 4): the console clock as sceCdReadClock gives it, BCD
/// `stat, second, minute, hour, pad, day, month, year`. None when unset or invalid.
fn parse_save_clock(clock: &[u8]) -> Option<String> {
    if clock.len() < 8 || clock.iter().all(|&b| b == 0) {
        return None;
    }
    let s = decode_bcd(clock[1])?;
    let m = decode_bcd(clock[2])?;
    let h = decode_bcd(clock[3])?;
    let d = decode_bcd(clock[5])?;
    let mo = decode_bcd(clock[6])?;
    let y = decode_bcd(clock[7])?;
    if !(1..=12).contains(&mo) || !(1..=31).contains(&d) || h > 23 || m > 59 || s > 59 {
        return None;
    }
    Some(format!("{:04}-{mo:02}-{d:02} {h:02}:{m:02}:{s:02}", 2000 + y))
}

/// Ratchet & Clank 1 planet names by level number, as the game's own planet list names them.
pub const RAC1_PLANETS: &[&str] = &[
    "Veldin",        // 0
    "Novalis",       // 1
    "Aridia",        // 2
    "Kerwan",        // 3
    "Eudora",        // 4
    "Rilgar",        // 5
    "Nebula G34",    // 6
    "Umbris",        // 7
    "Batalia",       // 8
    "Gaspar",        // 9
    "Orxon",         // 10
    "Pokitaru",      // 11
    "Hoven",         // 12
    "Oltanis Orbit", // 13
    "Oltanis",       // 14
    "Quartu",        // 15
    "Kalebo III",    // 16
    "Veldin Orbit",  // 17
    "Veldin",        // 18
];

/// Where on the planet each level is, as the game's list of locations names it.
pub const RAC1_LOCATIONS: &[&str] = &[
    "Kyzil Plateau",    // 0
    "Tobruk Crater",    // 1
    "Outpost X11",      // 2
    "Metropolis",       // 3
    "Logging Site",     // 4
    "Blackwater City",  // 5
    "Blarg Station",    // 6
    "Qwark's HQ",       // 7
    "Fort Krontos",     // 8
    "Blarg Depot",      // 9
    "Kogor Refinery",   // 10
    "Jowai Resort",     // 11
    "Bomb Factory",     // 12
    "Gemlik Base",      // 13
    "Gorda City Ruins", // 14
    "Robot Plant",      // 15
    "Gadgetron Site",   // 16
    "Drek's Fleet",     // 17
    "Kyzil Plateau",    // 18
];

/// Going Commando (NTSC-U) planet names by level number, as its level headers number them (the
/// launcher's labels.ts and extractor/games.py name them the same).
pub const RAC2_PLANETS: &[(u32, &str)] = &[
    (0, "Aranos Tutorial"),
    (1, "Oozla"),
    (2, "Maktar Nebula"),
    (3, "Endako"),
    (4, "Barlow"),
    (5, "Feltzin System"),
    (6, "Notak"),
    (7, "Siberius"),
    (8, "Tabora"),
    (9, "Dobbo"),
    (10, "Hrugis Cloud"),
    (11, "Joba"),
    (12, "Todano"),
    (13, "Boldan"),
    (14, "Aranos Prison"),
    (15, "Gorn"),
    (16, "Snivelak"),
    (17, "Smolg"),
    (18, "Damosel"),
    (19, "Grelbin"),
    (20, "Yeedil"),
    (22, "Dobbo Orbit"),
    (23, "Damosel Orbit"),
    (24, "Ship Shack"),
    (25, "Wupash Nebula"),
    (26, "Jamming Array"),
    (30, "Insomniac Museum"),
];

/// Going Commando's planet for level `level`, if it is one of its levels.
pub fn rac2_planet(level: u32) -> Option<&'static str> {
    RAC2_PLANETS.iter().find(|(id, _)| *id == level).map(|(_, name)| *name)
}

/// Up Your Arsenal's story levels by level number, as its level files number them (the launcher's
/// labels.ts and port/game/rac3-pal/host/play.c name them the same); a save resumes on one of them.
pub const RAC3_PLANETS: &[(u32, &str)] = &[
    (1, "Veldin"),
    (2, "Florana"),
    (3, "Starship Phoenix"),
    (4, "Marcadia"),
    (5, "Daxx"),
    (6, "Starship Phoenix (Under Attack)"),
    (7, "Annihilation Nation"),
    (8, "Aquatos"),
    (9, "Tyhrranosis"),
    (10, "Zeldrin Starport"),
    (11, "Obani Moons"),
    (12, "Rilgar"),
    (13, "Holostar Studios Ratchet"),
    (14, "Koros"),
    (16, "Kerwan"),
    (17, "Crash Site"),
    (18, "Aridia"),
    (19, "Thran Asteroid Belt"),
    (20, "Final Boss"),
    (21, "Obani Draco"),
    (22, "Mylon"),
    (23, "Holostar Studios Clank"),
    (24, "Insomniac Museum"),
    (26, "Kerwan Ranger Missions"),
    (27, "Aquatos Base"),
    (28, "Aquatos Sewers"),
    (29, "Tyhrranosis Ranger Missions"),
    (30, "Vid-Comic Unnamed"),
    (31, "Vid-Comic 1"),
    (32, "Vid-Comic 4"),
    (33, "Vid-Comic 2"),
    (34, "Vid-Comic 3"),
    (35, "Vid-Comic 5"),
    (36, "Vid-Comic 1 Special Edition"),
];

/// Whether `serial` is an Up Your Arsenal disc: PAL (`SCES_524.56`), whose save tables put the
/// level in record 0, the bolts first in record 39 and the clock in record 4, as Going Commando's
/// do (save_edit_rac3.rs), and NTSC-U (`SCUS_973.53`), read the same way.
fn is_rac3(serial: &str) -> bool {
    serial.contains("524.56") || serial.contains("973.53")
}

/// Whether `serial` is a Going Commando disc, whose save records the launcher reads: v1.01 and
/// v2.00 (`SCUS_972.68`) and the PAL release (`SCES_516.07`), whose save tables are the same
/// (`save_edit_rac2::edits_serial`).
fn is_rac2(serial: &str) -> bool {
    serial.contains("972.68") || serial.contains("516.07")
}

/// How many save slots the game on `serial` has: Going Commando and Up Your Arsenal have four
/// (`save0.bin` to `save3.bin`), Ratchet & Clank five. Other games: five, until their saves are
/// known.
pub fn slot_count(serial: &str) -> usize {
    if is_rac2(serial) || is_rac3(serial) {
        4
    } else {
        5
    }
}

pub fn get_planet_name(serial: &str, planet_id: u32) -> Option<String> {
    if serial.contains("509.16") || serial.contains("971.99") || serial.contains("150.37") {
        if let Some(&name) = RAC1_PLANETS.get(planet_id as usize) {
            return Some(name.to_string());
        }
    }
    if is_rac3(serial) {
        if let Some((_, name)) = RAC3_PLANETS.iter().find(|(id, _)| *id == planet_id) {
            return Some(name.to_string());
        }
    }
    if is_rac2(serial) {
        if let Some((_, name)) = RAC2_PLANETS.iter().find(|(id, _)| *id == planet_id) {
            return Some(name.to_string());
        }
    }
    Some(format!("Planet #{planet_id}"))
}

/// The save record whose first word is the bolt count: Ratchet & Clank's 1 (gBolts); Going
/// Commando's 39 (its global save table at 0x00256138 puts g_boltCount, 0x001A79F8, there).
fn bolts_record(serial: &str) -> i32 {
    if is_rac2(serial) || is_rac3(serial) {
        39
    } else {
        1
    }
}

#[derive(Debug, Default)]
struct SaveGameplayInfo {
    bolts: Option<u32>,
    planet_id: Option<u32>,
    /// Record 0 is -1 in a slot never saved to.
    empty: bool,
    timestamp: Option<String>,
}

/// Parses internal records from serialized Ratchet & Clank save data:
/// - Record 0: Current planet ID (D_0015EE84; Going Commando's level index, 0x001A79F0)
/// - Record `bolts` (bolts_record): Current bolt count (gBolts, D_0015EE98)
/// - Record 4: the clock when saved (parse_save_clock; Going Commando's g_saveClock too)
fn parse_save_gameplay_info(bytes: &[u8], bolts: i32) -> SaveGameplayInfo {
    if bytes.len() < 24 {
        return SaveGameplayInfo::default();
    }

    let mut info = SaveGameplayInfo::default();
    let mut cursor = 16; // Skip size_a (4), size_b (4), prep_size (4), prep_csum (4)

    while cursor + 8 <= bytes.len() {
        let rec_id = i32::from_le_bytes(bytes[cursor..cursor + 4].try_into().unwrap());
        let rec_size = i32::from_le_bytes(bytes[cursor + 4..cursor + 8].try_into().unwrap());

        if rec_id == -1 || rec_size < 0 {
            break;
        }

        let sz = rec_size as usize;
        let data_start = cursor + 8;
        let data_end = data_start + sz;

        if data_end > bytes.len() {
            break;
        }

        if rec_id == 0 && sz >= 4 {
            let pid = u32::from_le_bytes(bytes[data_start..data_start + 4].try_into().unwrap());
            info.empty = pid == u32::MAX;
            if pid < 50 {
                info.planet_id = Some(pid);
            }
        } else if rec_id == bolts && sz >= 4 {
            let b = u32::from_le_bytes(bytes[data_start..data_start + 4].try_into().unwrap());
            info.bolts = Some(b);
        } else if rec_id == 4 {
            info.timestamp = parse_save_clock(&bytes[data_start..data_end]);
        }

        cursor = data_start + ((sz + 3) & !3);
    }

    info
}
pub fn inspect_saves(serial: &str) -> GameSaveStatus {
    inspect_card(&get_memcard_dir(serial), serial)
}

/// The card at `card_dir`: its slots, its title and its backups.
fn inspect_card(card_dir: &Path, serial: &str) -> GameSaveStatus {
    let exists = card_dir.is_dir();

    let mut game_folder_name = None;
    let mut title = None;
    let mut slots = Vec::new();
    let mut backups = Vec::new();

    if exists {
        // The game's own folder inside the serial directory (e.g. BESCES-50916RATCHET): the
        // one the save editor opens, so the list of slots and the editor never show
        // different saves of the same card.
        game_folder_name =
            find_game_folder(card_dir).and_then(|p| p.file_name().map(|n| n.to_string_lossy().to_string()));

        // The backups on the card.
        if let Ok(entries) = fs::read_dir(card_dir) {
            for entry in entries.flatten() {
                let path = entry.path();
                let file_name = entry.file_name().to_string_lossy().to_string();

                if file_name.starts_with(".backup_") && path.is_dir() {
                    let total_size = dir_size(&path);
                    let mtime = path
                        .metadata()
                        .ok()
                        .and_then(|m| m.modified().ok())
                        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
                        .map(|d| d.as_millis() as u64)
                        .unwrap_or(0);

                    backups.push(SaveBackupInfo {
                        note: backup_note(&file_name),
                        name: file_name,
                        path: path.to_string_lossy().to_string(),
                        created_millis: mtime,
                        total_size,
                    });
                }
            }
        }

        if let Some(ref folder) = game_folder_name {
            let target_dir = card_dir.join(folder);

            // Read Shift-JIS title from icon.sys if present
            let icon_sys = target_dir.join("icon.sys");
            if let Ok(bytes) = fs::read(&icon_sys) {
                if bytes.len() >= 0x100 {
                    // Title string starts around 0xc0
                    let raw_title = &bytes[0xc0..std::cmp::min(bytes.len(), 0x100)];
                    let null_end = raw_title.iter().position(|&b| b == 0).unwrap_or(raw_title.len());
                    title = decode_shift_jis_or_ascii(&raw_title[..null_end]);
                }
            }

            // The game's slots: save0.bin onwards.
            for i in 0..slot_count(serial) {
                let fname = format!("save{i}.bin");
                let save_path = target_dir.join(&fname);
                let (exists, size, mtime, is_empty, timestamp, bolts, planet_id, planet_name) = if save_path.is_file() {
                    let meta = save_path.metadata().ok();
                    let sz = meta.as_ref().map(|m| m.len()).unwrap_or(0);
                    let mt = meta
                        .as_ref()
                        .and_then(|m| m.modified().ok())
                        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
                        .map(|d| d.as_millis() as u64);

                    let data = fs::read(&save_path).unwrap_or_default();
                    let g = parse_save_gameplay_info(&data, bolts_record(serial));
                    let empty = g.empty || g.timestamp.is_none();
                    let ts = if empty { None } else { g.timestamp.clone() };

                    let (b, pid, pname) = if !empty {
                        let pn = g.planet_id.and_then(|p| get_planet_name(serial, p));
                        (g.bolts, g.planet_id, pn)
                    } else {
                        (None, None, None)
                    };

                    (true, sz, mt, empty, ts, b, pid, pname)
                } else {
                    (false, 0, None, true, None, None, None, None)
                };

                slots.push(SaveSlotInfo {
                    slot_index: i,
                    filename: fname,
                    path: save_path.to_string_lossy().to_string(),
                    size,
                    exists,
                    is_empty,
                    bolts,
                    planet_id,
                    planet_name,
                    timestamp,
                    modified_millis: mtime,
                    editable: exists
                        && !is_empty
                        && (crate::save_edit::edits_serial(serial)
                            || crate::save_edit_rac2::edits_serial(serial)
                            || crate::save_edit_rac3::edits_serial(serial)),
                    mods: if exists && !is_empty { save_mods(&save_path) } else { None },
                });
            }
        }
    }

    backups.sort_by_key(|b| std::cmp::Reverse(b.created_millis));
    let coop_saves = if exists { coop_saves(card_dir, serial) } else { Vec::new() };

    GameSaveStatus {
        serial: serial.to_string(),
        memcard_dir: card_dir.to_string_lossy().to_string(),
        exists,
        game_folder_name,
        title,
        slots,
        coop_saves,
        backups,
    }
}

/// What ends the name of a card's co-op folder.
const COOP_FOLDER_SUFFIX: &str = "-coop";

/// The host named in the note beside a co-op save: a `host=` line.
fn coop_host(save_path: &Path) -> Option<String> {
    let note = fs::read_to_string(format!("{}.party", save_path.to_string_lossy())).ok()?;
    let host = note.lines().find_map(|line| line.strip_prefix("host="))?.trim();
    (!host.is_empty()).then(|| host.to_string())
}

/// The saves in the card's co-op folder. A write stopped between its two renames leaves the save
/// before it as `<save>.bak` (mc.c), which counts for it.
fn coop_saves(card_dir: &Path, serial: &str) -> Vec<CoopSaveInfo> {
    // The game's own folder's: <game>-coop beside it, as mc.c names it, not any folder ending so.
    // A card with a party's saves and none of the player's has only that folder.
    let folder = match find_game_folder(card_dir) {
        Some(game) => {
            let mut name = game.file_name().unwrap_or_default().to_os_string();
            name.push(COOP_FOLDER_SUFFIX);
            card_dir.join(name)
        }
        None => {
            let Ok(entries) = fs::read_dir(card_dir) else { return Vec::new() };
            let mut folders: Vec<PathBuf> = entries
                .flatten()
                .filter(|e| e.file_name().to_string_lossy().ends_with(COOP_FOLDER_SUFFIX))
                .map(|e| e.path())
                .filter(|p| p.is_dir())
                .collect();
            folders.sort();
            let Some(first) = folders.into_iter().next() else { return Vec::new() };
            first
        }
    };
    if !folder.is_dir() {
        return Vec::new();
    }
    (0..slot_count(serial))
        .filter_map(|i| {
            let path = folder.join(format!("save{i}.bin"));
            let read = if path.is_file() { path.clone() } else { folder.join(format!("save{i}.bin.bak")) };
            let info = parse_save_gameplay_info(&fs::read(read).ok()?, bolts_record(serial));
            if info.empty || info.timestamp.is_none() {
                return None;
            }
            Some(CoopSaveInfo {
                slot_index: i,
                host: coop_host(&path),
                path: path.to_string_lossy().to_string(),
                bolts: info.bolts,
                planet_name: info.planet_id.and_then(|p| get_planet_name(serial, p)),
                timestamp: info.timestamp,
            })
        })
        .collect()
}

/// Creates a snapshot backup of the current save state.
pub fn backup_saves(serial: &str, note: Option<&str>) -> Result<SaveBackupInfo, String> {
    let card_dir = get_memcard_dir(serial);
    if !card_dir.is_dir() {
        return Err(format!("no save directory for {serial}"));
    }
    backup_card(&card_dir, note)
}

/// The game's own folder on a card (`BESCES-50916RATCHET`): the first folder that is not a backup
/// or the parties' (`coop_saves`).
pub fn find_game_folder(card_dir: &Path) -> Option<PathBuf> {
    let mut found: Vec<PathBuf> = fs::read_dir(card_dir)
        .ok()?
        .flatten()
        .filter(|e| {
            let name = e.file_name().to_string_lossy().to_string();
            !name.starts_with('.') && !name.ends_with(COOP_FOLDER_SUFFIX)
        })
        .map(|e| e.path())
        .filter(|p| p.is_dir())
        .collect();
    found.sort();
    found.into_iter().next()
}

/// Whether `name` is the name of a backup on a card: one folder of its own, named
/// `.backup_...`. A name with a path in it (an absolute path, `..`, a separator) is not:
/// it would name something outside the card.
fn is_backup_name(name: &str) -> bool {
    let mut parts = Path::new(name).components();
    let one_folder = matches!(parts.next(), Some(std::path::Component::Normal(_))) && parts.next().is_none();
    one_folder && name.starts_with(".backup_")
}

/// Backs up everything on the card in `card_dir` into `.backup_<seconds>[_<note>]` beside it. A
/// second backup in the same second gets `-2`, `-3` ... so it never overwrites the first.
pub fn backup_card(card_dir: &Path, note: Option<&str>) -> Result<SaveBackupInfo, String> {
    let timestamp =
        std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_err(|e| e.to_string())?.as_secs();

    let base_name = match note {
        Some(n) if !n.trim().is_empty() => {
            // Spaces become underscores, so the note can be read back from the name (backup_note).
            let clean: String = n
                .trim()
                .chars()
                .map(|c| if c.is_whitespace() { '_' } else { c })
                .filter(|c| c.is_alphanumeric() || *c == '_' || *c == '-')
                .collect();
            format!(".backup_{timestamp}_{clean}")
        }
        _ => format!(".backup_{timestamp}"),
    };
    let mut backup_name = base_name.clone();
    let mut n = 2;
    while card_dir.join(&backup_name).exists() {
        backup_name = format!("{base_name}-{n}");
        n += 1;
    }

    let backup_path = card_dir.join(&backup_name);
    fs::create_dir_all(&backup_path).map_err(|e| e.to_string())?;

    for entry in fs::read_dir(card_dir).map_err(|e| e.to_string())?.flatten() {
        let p = entry.path();
        let fname = entry.file_name().to_string_lossy().to_string();
        if p.is_dir() && !fname.starts_with(".backup_") {
            copy_dir_recursive(&p, &backup_path.join(&fname))?;
        }
    }

    let total_size = dir_size(&backup_path);
    let mtime = backup_path
        .metadata()
        .ok()
        .and_then(|m| m.modified().ok())
        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0);

    Ok(SaveBackupInfo {
        note: backup_note(&backup_name),
        name: backup_name,
        path: backup_path.to_string_lossy().to_string(),
        created_millis: mtime,
        total_size,
    })
}

/// The note a backup folder was named with (`.backup_<seconds>_<note>`), in words: underscores are
/// spaces, and the save editor's `before_edit_slotN` reads "Before editing slot N". None without one.
pub fn backup_note(name: &str) -> Option<String> {
    let rest = name.strip_prefix(".backup_")?;
    let note = rest.trim_start_matches(|c: char| c.is_ascii_digit()).strip_prefix('_')?;
    if let Some(slot) =
        note.strip_prefix("before_edit_slot").filter(|n| !n.is_empty() && n.chars().all(|c| c.is_ascii_digit()))
    {
        return Some(format!("Before editing slot {slot}"));
    }
    let words = note.replace('_', " ").trim().to_string();
    (!words.is_empty()).then_some(words)
}

/// Restores a snapshot backup, replacing current saves.
pub fn restore_backup(serial: &str, backup_name: &str) -> Result<(), String> {
    let card_dir = get_memcard_dir(serial);
    // The name of a backup on this card: one folder of its own. A name with a path in it
    // (an absolute path, `..`) would restore from somewhere else entirely, and the card's
    // own folders are removed first.
    if !is_backup_name(backup_name) {
        return Err(format!("{backup_name} is not a backup of this card"));
    }
    let backup_path = card_dir.join(backup_name);
    if !backup_path.is_dir() {
        return Err(format!("backup {backup_name} not found"));
    }

    // First, automatically backup current state as safety fallback
    let _ = backup_saves(serial, Some("auto_safety_before_restore"));

    // Remove current non-backup directories. The parties' folder (<game>-coop) is no part of a
    // backup's and stays: a restore of the player's own saves never takes a party's.
    for entry in fs::read_dir(&card_dir).map_err(|e| e.to_string())?.flatten() {
        let p = entry.path();
        let fname = entry.file_name().to_string_lossy().to_string();
        if p.is_dir() && !fname.starts_with(".backup_") && !fname.ends_with(COOP_FOLDER_SUFFIX) {
            fs::remove_dir_all(&p).map_err(|e| e.to_string())?;
        }
    }

    // Copy backup contents into card_dir; the parties' folder kept above is not written over.
    for entry in fs::read_dir(&backup_path).map_err(|e| e.to_string())?.flatten() {
        let p = entry.path();
        let fname = entry.file_name().to_string_lossy().to_string();
        if fname.ends_with(COOP_FOLDER_SUFFIX) && card_dir.join(&fname).is_dir() {
            continue;
        }
        if p.is_dir() {
            copy_dir_recursive(&p, &card_dir.join(&fname))?;
        }
    }

    Ok(())
}

fn copy_dir_recursive(src: &Path, dst: &Path) -> Result<(), String> {
    fs::create_dir_all(dst).map_err(|e| e.to_string())?;
    for entry in fs::read_dir(src).map_err(|e| e.to_string())?.flatten() {
        let sp = entry.path();
        let dp = dst.join(entry.file_name());
        if sp.is_dir() {
            copy_dir_recursive(&sp, &dp)?;
        } else {
            fs::copy(&sp, &dp).map_err(|e| e.to_string())?;
        }
    }
    Ok(())
}

fn dir_size(dir: &Path) -> u64 {
    let mut total = 0;
    if let Ok(entries) = fs::read_dir(dir) {
        for entry in entries.flatten() {
            let p = entry.path();
            if p.is_dir() {
                total += dir_size(&p);
            } else if let Ok(meta) = p.metadata() {
                total += meta.len();
            }
        }
    }
    total
}

/// Fallback Shift-JIS decoder for wide ASCII characters used in PS2 save icons
/// (e.g. 0x82 0x71 -> 'R', 0x81 0x40 -> ' ').
fn decode_shift_jis_or_ascii(bytes: &[u8]) -> Option<String> {
    let mut s = String::new();
    let mut i = 0;
    while i < bytes.len() {
        let b = bytes[i];
        if b == 0 {
            break;
        }
        if b == 0x81 && i + 1 < bytes.len() {
            let b2 = bytes[i + 1];
            if b2 == 0x40 {
                s.push(' ');
            } else if b2 == 0x95 {
                s.push('&');
            }
            i += 2;
        } else if b == 0x82 && i + 1 < bytes.len() {
            let b2 = bytes[i + 1];
            if (0x60..=0x79).contains(&b2) {
                // 'A'..='Z'
                s.push((b'A' + (b2 - 0x60)) as char);
            } else if (0x81..=0x9a).contains(&b2) {
                // 'a'..='z'
                s.push((b'a' + (b2 - 0x81)) as char);
            } else {
                s.push('?');
            }
            i += 2;
        } else if b < 0x80 {
            s.push(b as char);
            i += 1;
        } else {
            i += 1;
        }
    }
    if s.trim().is_empty() {
        None
    } else {
        Some(s.trim().to_string())
    }
}

/// What one save file holds, for a list of slots away from the card (an exported file's).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct SaveSummary {
    /// A slot never saved to, or one whose clock cannot be read.
    pub empty: bool,
    pub bolts: Option<u32>,
    pub planet_id: Option<u32>,
    pub planet_name: Option<String>,
    pub timestamp: Option<String>,
}

/// Reads a save file's planet, bolts and clock as the Saves page's slots do (`inspect_card`).
pub fn describe_save(serial: &str, bytes: &[u8]) -> SaveSummary {
    let g = parse_save_gameplay_info(bytes, bolts_record(serial));
    if g.empty || g.timestamp.is_none() {
        return SaveSummary { empty: true, ..SaveSummary::default() };
    }
    SaveSummary {
        empty: false,
        bolts: g.bolts,
        planet_name: g.planet_id.and_then(|p| get_planet_name(serial, p)),
        planet_id: g.planet_id,
        timestamp: g.timestamp,
    }
}

/// The game's name from a save folder's `icon.sys` (its Shift-JIS title), as `inspect_card` reads it.
pub fn icon_title(icon_sys: &[u8]) -> Option<String> {
    let raw = icon_sys.get(0xc0..icon_sys.len().min(0x100))?;
    let end = raw.iter().position(|&b| b == 0).unwrap_or(raw.len());
    decode_shift_jis_or_ascii(&raw[..end])
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A save as the game writes it: the four size words, then records {id, size, data}.
    fn save(records: &[(i32, &[u8])]) -> Vec<u8> {
        let mut out = vec![0u8; 16];
        for (id, data) in records {
            out.extend_from_slice(&id.to_le_bytes());
            out.extend_from_slice(&(data.len() as i32).to_le_bytes());
            out.extend_from_slice(data);
            out.resize(out.len().div_ceil(4) * 4, 0);
        }
        out.extend_from_slice(&(-1i32).to_le_bytes());
        out
    }

    /// A party's saves show as co-op saves, never as the player's own slots, and a card with only
    /// them has no game folder for the editor and the slots to read.
    #[test]
    fn coop_saves_are_listed_apart() {
        let card = tempfile::tempdir().unwrap();
        let clock: &[u8] = &[0, 0x30, 0x20, 0x10, 0, 0x09, 0x10, 0x26];
        let played = save(&[(0, &11u32.to_le_bytes()), (1, &500u32.to_le_bytes()), (4, clock)]);
        let blank = save(&[(0, &(-1i32).to_le_bytes())]);
        let coop = card.path().join("BESCES-50916RATCHET-coop");
        fs::create_dir_all(&coop).unwrap();
        fs::write(coop.join("save1.bin"), &played).unwrap();
        fs::write(coop.join("save1.bin.party"), "format=1\nkey=5\nsaved=9\nhost=Kero\n").unwrap();
        fs::write(coop.join("save2.bin"), &blank).unwrap();
        // A write stopped between its renames: only the save before it is there.
        fs::write(coop.join("save3.bin.bak"), &played).unwrap();

        assert_eq!(find_game_folder(card.path()), None);
        let status = inspect_card(card.path(), "SCES_509.16");
        assert!(status.slots.is_empty());
        let listed: Vec<usize> = status.coop_saves.iter().map(|s| s.slot_index).collect();
        assert_eq!(listed, vec![1, 3]);
        assert_eq!(status.coop_saves[0].host.as_deref(), Some("Kero"));
        assert_eq!(status.coop_saves[0].bolts, Some(500));
        assert_eq!(status.coop_saves[0].planet_name.as_deref(), Some("Pokitaru"));
        assert_eq!(status.coop_saves[1].host, None);

        // Beside the game's folder, whichever sorts first, the game's is the one read.
        fs::create_dir_all(card.path().join("BESCES-50916RATCHET")).unwrap();
        fs::create_dir_all(card.path().join("A-coop")).unwrap();
        assert_eq!(find_game_folder(card.path()), Some(card.path().join("BESCES-50916RATCHET")));
    }

    /// The install folder's cards and settings go to migrated/, the ones in use and a file already
    /// migrated are left alone, and the install folder keeps only its games.
    #[test]
    fn install_saves_move_to_migrated() {
        let (install, home) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        let (install, home) = (install.path(), home.path());
        for (path, text) in [
            ("memcard/SCES_509.16/card/save0.bin", "old card"),
            ("settings/rac1-pal.ini", "old ini"),
            ("settings/rac1-ntsc.ini", "new ini?"),
            ("active/rac1/keep", "a game"),
        ] {
            fs::create_dir_all(install.join(path).parent().unwrap()).unwrap();
            fs::write(install.join(path), text).unwrap();
        }
        fs::create_dir_all(home.join("memcard/SCES_509.16/card")).unwrap();
        fs::write(home.join("memcard/SCES_509.16/card/save0.bin"), "current").unwrap();
        fs::create_dir_all(home.join("migrated/settings")).unwrap();
        fs::write(home.join("migrated/settings/rac1-ntsc.ini"), "migrated before").unwrap();

        assert_eq!(migrate_install_saves(install, home), Ok(2));
        let read = |path: &str| fs::read_to_string(home.join(path)).unwrap();
        assert_eq!(read("migrated/memcard/SCES_509.16/card/save0.bin"), "old card");
        assert_eq!(read("migrated/settings/rac1-pal.ini"), "old ini");
        assert_eq!(read("migrated/settings/rac1-ntsc.ini"), "migrated before");
        assert_eq!(read("memcard/SCES_509.16/card/save0.bin"), "current");
        assert!(!install.join("memcard").exists() && !install.join("settings").exists());
        assert!(install.join("active/rac1/keep").is_file());
        assert_eq!(migrate_install_saves(install, home), Ok(0));
    }

    /// The player's own save folder: the save manager reads the cards there, a folder per serial,
    /// and its first use copies the saves over without replacing one it has.
    #[test]
    fn a_save_folder_of_the_players_holds_the_cards() {
        let (home, sync) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        let (home, sync) = (home.path(), sync.path().join("OpenRAC saves"));
        with_data_home(home, || {
            assert_eq!(get_memcard_dir("SCES_509.16"), home.join("memcard/SCES_509.16"));
            with_card_root(&sync, || {
                assert_eq!(get_memcard_dir("SCES_509.16"), sync.join("SCES_509.16"));
                assert_eq!(card_root_in(home), sync);
            });
            assert_eq!(card_dir_in(Some(&sync), "SCUS_971.99"), sync.join("SCUS_971.99"));
            assert_eq!(card_dir_in(None, "SCUS_971.99"), home.join("memcard/SCUS_971.99"));
        });

        let from = home.join("memcard");
        for (path, text) in [("SCES_509.16/card/save0.bin", "mine"), ("SCES_509.16/card/save1.bin", "old")] {
            fs::create_dir_all(from.join(path).parent().unwrap()).unwrap();
            fs::write(from.join(path), text).unwrap();
        }
        fs::create_dir_all(sync.join("SCES_509.16/card")).unwrap();
        fs::write(sync.join("SCES_509.16/card/save1.bin"), "synced from the other computer").unwrap();
        assert_eq!(copy_cards(&from, &sync), Ok(1));
        assert_eq!(fs::read_to_string(sync.join("SCES_509.16/card/save0.bin")).unwrap(), "mine");
        assert_eq!(
            fs::read_to_string(sync.join("SCES_509.16/card/save1.bin")).unwrap(),
            "synced from the other computer"
        );
        assert!(from.join("SCES_509.16/card/save0.bin").is_file(), "the old folder stays");
        assert_eq!(copy_cards(&home.join("none"), &sync), Ok(0));
        assert_eq!(copy_cards(&from, &from.join("inside")), Ok(2));
    }

    #[test]
    fn save_root_can_leave_home_for_a_subfolder_and_return_to_default() {
        let temp = tempfile::tempdir().unwrap();
        let home = temp.path();
        let card = "SCES_509.16/card/save0.bin";
        fs::create_dir_all(home.join("SCES_509.16/card")).unwrap();
        fs::write(home.join(card), "my save").unwrap();
        fs::write(home.join("SCES_509.16/card/save0.mods"), "mod mark").unwrap();
        fs::create_dir_all(home.join("Documents")).unwrap();
        fs::write(home.join("Documents/private.txt"), "not a save").unwrap();
        fs::write(home.join("unrelated.txt"), "not a save").unwrap();
        let nested = home.join("My_Games/OpenRAC/Saves");
        assert_eq!(copy_cards(home, &nested), Ok(2));
        assert_eq!(fs::read_to_string(nested.join(card)).unwrap(), "my save");
        assert!(!nested.join("Documents").exists());
        assert!(!nested.join("unrelated.txt").exists());
        assert!(!nested.join("My_Games").exists());
        let default = home.join(".local/share/openrac/memcard");
        assert_eq!(copy_cards(home, &default), Ok(2));
        fs::write(default.join(card), "newer save").unwrap();
        assert_eq!(copy_cards(&nested, &default), Ok(0));
        assert_eq!(fs::read_to_string(default.join(card)).unwrap(), "newer save");
        assert_eq!(fs::read_to_string(home.join(card)).unwrap(), "my save");
        assert_eq!(copy_cards(home, &home.join(".")), Ok(0));
    }

    #[test]
    fn a_save_root_cannot_be_inside_one_of_its_cards() {
        let temp = tempfile::tempdir().unwrap();
        let home = temp.path();
        fs::create_dir_all(home.join("SCES_509.16/card")).unwrap();
        fs::write(home.join("SCES_509.16/card/save0.bin"), "mine").unwrap();
        let nested = home.join("SCES_509.16/card/new-root");
        assert!(copy_cards(home, &nested).is_err());
        assert!(!nested.exists());
        assert!(copy_cards(home, &home.join("other/../SCES_509.16/new-root")).is_err());
        assert!(!home.join("other").exists());
    }

    #[cfg(unix)]
    #[test]
    fn save_root_migration_checks_links_before_copying() {
        use std::os::unix::fs::symlink;
        let temp = tempfile::tempdir().unwrap();
        let home = temp.path().join("home");
        let outside = temp.path().join("outside");
        fs::create_dir_all(home.join("SCES_509.16/card")).unwrap();
        fs::create_dir_all(&outside).unwrap();
        fs::write(home.join("SCES_509.16/card/save0.bin"), "mine").unwrap();
        symlink(&home, temp.path().join("alias")).unwrap();
        assert_eq!(copy_cards(&home, &temp.path().join("alias")), Ok(0));
        symlink(home.join("SCES_509.16"), temp.path().join("card-link")).unwrap();
        assert!(copy_cards(&home, &temp.path().join("card-link/new-root")).is_err());
        assert!(!home.join("SCES_509.16/new-root").exists());
        let dest = temp.path().join("dest");
        fs::create_dir_all(&dest).unwrap();
        symlink(&outside, dest.join("SCES_509.16")).unwrap();
        assert!(copy_cards(&home, &dest).is_err());
        assert!(!outside.join("card").exists());
        symlink(&outside, home.join("SCES_509.16/card/linked")).unwrap();
        let fresh = temp.path().join("fresh");
        assert!(copy_cards(&home, &fresh).is_err());
        assert!(!fresh.exists());
        fs::remove_file(home.join("SCES_509.16/card/linked")).unwrap();
        symlink(&outside, home.join("SCUS_971.99")).unwrap();
        assert!(copy_cards(&home, &fresh).is_err());
        assert!(!fresh.exists());
    }

    /// Windows keeps the data in %LOCALAPPDATA%\openrac, as the port's data_home does.
    #[test]
    fn windows_data_home_is_in_local_app_data() {
        let local = PathBuf::from("C:/Users/player/AppData/Local");
        let profile = PathBuf::from("C:/Users/other");
        assert_eq!(windows_data_home(Some(local.clone().into_os_string()), Some(profile)), Some(local.join("openrac")));
    }

    /// With LOCALAPPDATA unset or empty, the same folder under the user's profile; none without one.
    #[test]
    fn windows_data_home_falls_back_to_the_profile() {
        let profile = PathBuf::from("C:/Users/player");
        let expected = Some(profile.join("AppData").join("Local").join("openrac"));
        assert_eq!(windows_data_home(None, Some(profile.clone())), expected);
        assert_eq!(windows_data_home(Some(OsString::new()), Some(profile)), expected);
        assert_eq!(windows_data_home(None, None), None);
    }

    #[test]
    fn reads_planet_bolts_and_clock() {
        let clock = [0x00, 0x14, 0x14, 0x23, 0x00, 0x10, 0x10, 0x26];
        let data = save(&[(0, &3u32.to_le_bytes()), (1, &1234u32.to_le_bytes()), (4, &clock)]);
        let g = parse_save_gameplay_info(&data, 1);
        assert!(!g.empty);
        assert_eq!(g.planet_id, Some(3));
        assert_eq!(g.bolts, Some(1234));
        assert_eq!(g.timestamp.as_deref(), Some("2026-10-10 23:14:14"));
        assert_eq!(get_planet_name("SCES_509.16", 3).as_deref(), Some("Kerwan"));
    }

    /// Going Commando's saves keep the level in record 0 as Ratchet & Clank's do, but the bolts
    /// in record 39 (its save table), with more after them; record 1 is not written.
    #[test]
    fn reads_going_commandos_planet_and_bolts() {
        let mut bolts = [0u8; 64];
        bolts[..4].copy_from_slice(&2165u32.to_le_bytes());
        let clock = [0x00, 0x16, 0x08, 0x00, 0x00, 0x02, 0x11, 0x26];
        let data = save(&[(0, &1u32.to_le_bytes()), (39, &bolts), (3, &27789u32.to_le_bytes()), (4, &clock)]);
        let g = parse_save_gameplay_info(&data, bolts_record("SCUS_972.68"));
        assert!(!g.empty);
        assert_eq!(g.planet_id, Some(1));
        assert_eq!(g.bolts, Some(2165));
        assert!(g.timestamp.is_some());
        assert_eq!(get_planet_name("SCUS_972.68", 1).as_deref(), Some("Oozla"));
        assert_eq!(get_planet_name("SCUS_972.68", 30).as_deref(), Some("Insomniac Museum"));
        assert_eq!(get_planet_name("SCUS_972.68", 21).as_deref(), Some("Planet #21"));
        assert_eq!(get_planet_name("SCES_516.07", 1).as_deref(), Some("Oozla"));
        assert_eq!(bolts_record("SCES_516.07"), 39);
        // Ratchet & Clank reads its own record 1, never Going Commando's 39.
        assert_eq!(parse_save_gameplay_info(&data, bolts_record("SCES_509.16")).bolts, None);
    }

    /// Up Your Arsenal's slot 0 as the PAL game writes it on a fresh card (empty), then a save of
    /// Veldin, as the slot list reads them.
    #[test]
    fn reads_up_your_arsenals_planet_and_bolts() {
        let empty = include_bytes!("../tests/fixtures/rac3/save-empty.bin");
        assert!(parse_save_gameplay_info(empty, bolts_record("SCES_524.56")).empty);
        let mut bolts = [0u8; 128];
        bolts[..4].copy_from_slice(&12345u32.to_le_bytes());
        let clock = [0x00, 0x30, 0x15, 0x14, 0x00, 0x19, 0x11, 0x26];
        let data = save(&[(0, &1u32.to_le_bytes()), (39, &bolts), (3, &223380u32.to_le_bytes()), (4, &clock)]);
        let g = parse_save_gameplay_info(&data, bolts_record("SCES_524.56"));
        assert!(!g.empty);
        assert_eq!((g.planet_id, g.bolts), (Some(1), Some(12345)));
        assert_eq!(g.timestamp.as_deref(), Some("2026-11-19 14:15:30"));
        assert_eq!(get_planet_name("SCES_524.56", 1).as_deref(), Some("Veldin"));
        assert_eq!(get_planet_name("SCES_524.56", 24).as_deref(), Some("Insomniac Museum"));
        assert_eq!(get_planet_name("SCES_524.56", 15).as_deref(), Some("Planet #15"));
    }

    #[test]
    fn an_unused_slot_is_empty() {
        let data = save(&[(0, &u32::MAX.to_le_bytes()), (4, &[0u8; 8])]);
        let g = parse_save_gameplay_info(&data, 1);
        assert!(g.empty);
        assert_eq!(g.timestamp, None);
    }

    /// The mark beside a save (port/game/common/lib/mc.c) names the mods it was played with.
    #[test]
    fn a_save_says_which_mods_it_was_played_with() {
        let card = tempfile::tempdir().unwrap();
        let save = card.path().join("save0.bin");
        fs::write(&save, b"not read here").unwrap();
        assert!(save_mods(&save).is_none(), "no mark: played without mods");

        fs::write(
            card.path().join("save0.bin.mods"),
            r#"{"format": 2, "saved": "2026-10-29T14:02:11", "mods": [{"id": "lock-strafe", "version": "1.0.0"}]}"#,
        )
        .unwrap();
        let mods = save_mods(&save).expect("the mark is read");
        assert_eq!(mods.len(), 1);
        assert_eq!(mods[0].id, "lock-strafe");
        assert_eq!(mods[0].version.as_deref(), Some("1.0.0"));
    }

    /// A mark with no mods in it, an older mark, or one that is not the file we write, is the
    /// same as no mark.
    #[test]
    fn an_empty_old_or_broken_mark_leaves_the_save_plain() {
        let card = tempfile::tempdir().unwrap();
        let save = card.path().join("save1.bin");
        fs::write(&save, b"not read here").unwrap();
        fs::write(card.path().join("save1.bin.mods"), r#"{"format": 2, "mods": []}"#).unwrap();
        assert!(save_mods(&save).is_none());
        fs::write(
            card.path().join("save1.bin.mods"),
            r#"{"format": 1, "mods": [{"id": "keyboard-mouse", "version": "1.0.0"}]}"#,
        )
        .unwrap();
        assert!(save_mods(&save).is_none(), "format 1 also named built-ins");
        fs::write(card.path().join("save1.bin.mods"), "{ not json").unwrap();
        assert!(save_mods(&save).is_none());
    }

    #[test]
    fn backups_in_the_same_second_get_their_own_folder() {
        let card = tempfile::tempdir().unwrap();
        fs::create_dir_all(card.path().join("BESCES-50916RATCHET")).unwrap();
        fs::write(card.path().join("BESCES-50916RATCHET/save0.bin"), b"one").unwrap();
        let a = backup_card(card.path(), Some("x")).unwrap();
        fs::write(card.path().join("BESCES-50916RATCHET/save0.bin"), b"two").unwrap();
        let b = backup_card(card.path(), Some("x")).unwrap();
        assert_ne!(a.name, b.name);
        assert_eq!(fs::read(Path::new(&a.path).join("BESCES-50916RATCHET/save0.bin")).unwrap(), b"one");
        assert_eq!(find_game_folder(card.path()), Some(card.path().join("BESCES-50916RATCHET")));
    }

    #[test]
    fn a_backup_is_called_by_its_note() {
        assert_eq!(backup_note(".backup_1791560000_checkpoint").as_deref(), Some("checkpoint"));
        assert_eq!(backup_note(".backup_1791560000_before_the_last_boss").as_deref(), Some("before the last boss"));
        assert_eq!(backup_note(".backup_1791560000_before_edit_slot2").as_deref(), Some("Before editing slot 2"));
        assert_eq!(backup_note(".backup_1791560000"), None);
        assert_eq!(backup_note(".backup_1791560000-2"), None);
        assert_eq!(backup_note("BESCES-50916RATCHET"), None);
    }

    #[test]
    fn a_note_keeps_its_words() {
        let card = tempfile::tempdir().unwrap();
        fs::create_dir_all(card.path().join("BESCES-50916RATCHET")).unwrap();
        let b = backup_card(card.path(), Some(" before the last boss! ")).unwrap();
        assert_eq!(b.note.as_deref(), Some("before the last boss"));
    }

    #[test]
    fn a_backup_name_cannot_reach_outside_the_card() {
        assert!(is_backup_name(".backup_1791560000"));
        assert!(is_backup_name(".backup_1791560000_before_edit_slot2"));
        assert!(is_backup_name(".backup_1791560000-2"));
        // Not a backup of the card: another folder, or a path somewhere else.
        assert!(!is_backup_name("BESCES-50916RATCHET"));
        assert!(!is_backup_name("/etc"));
        assert!(!is_backup_name("../../elsewhere"));
        assert!(!is_backup_name(".."));
        assert!(!is_backup_name(".backup_1/../.backup_2"));
        assert!(!is_backup_name(""));
    }

    #[test]
    fn a_restore_keeps_the_parties_saves() {
        let home = tempfile::tempdir().unwrap();
        with_data_home(home.path(), || {
            let card = get_memcard_dir("SCES_509.16");
            std::fs::create_dir_all(card.join("BESCES-50916RATCHET")).unwrap();
            std::fs::write(card.join("BESCES-50916RATCHET/save0.bin"), "old").unwrap();
            std::fs::create_dir_all(card.join("BESCES-50916RATCHET-coop")).unwrap();
            std::fs::write(card.join("BESCES-50916RATCHET-coop/save0.bin"), "party, old").unwrap();
            let backup = backup_card(&card, Some("test")).unwrap();
            std::fs::write(card.join("BESCES-50916RATCHET/save0.bin"), "new").unwrap();
            std::fs::write(card.join("BESCES-50916RATCHET-coop/save0.bin"), "party, new").unwrap();
            restore_backup("SCES_509.16", &backup.name).unwrap();
            let read = |p: &str| std::fs::read_to_string(card.join(p)).unwrap();
            assert_eq!(read("BESCES-50916RATCHET/save0.bin"), "old");
            assert_eq!(read("BESCES-50916RATCHET-coop/save0.bin"), "party, new");
        });
    }

    #[test]
    fn the_coop_saves_are_the_game_folders() {
        let card = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(card.path().join("BESCES-50916RATCHET")).unwrap();
        // Another folder ending the same way is not the game's parties' folder.
        std::fs::create_dir_all(card.path().join("AAA-coop")).unwrap();
        std::fs::write(card.path().join("AAA-coop/save0.bin"), "x").unwrap();
        assert!(coop_saves(card.path(), "SCES_509.16").is_empty());
    }

    #[test]
    fn a_restore_from_outside_the_card_is_refused() {
        // A name that is not a backup of the card: refused before anything is read or
        // removed, so a path somewhere else cannot replace the card's own folders. In an empty
        // data folder, never the card of whoever runs the test.
        let home = tempfile::tempdir().unwrap();
        with_data_home(home.path(), || {
            for name in ["../../elsewhere", "/etc", "BESCES-50916RATCHET", ""] {
                let err = restore_backup("SCES_509.16", name).unwrap_err();
                assert!(err.contains("not a backup"), "{name}: {err}");
            }
        });
        assert!(std::fs::read_dir(home.path()).unwrap().next().is_none(), "nothing written");
    }

    #[test]
    fn the_slots_and_the_save_editor_read_the_same_folder_of_the_card() {
        let card = tempfile::tempdir().unwrap();
        // Two folders of games on one card: the list of slots and the editor must read
        // the same one, or the player edits a different save than the one they clicked.
        for folder in ["BESCES-50916RATCHET", "BESCES-50916RATCHET-2"] {
            fs::create_dir_all(card.path().join(folder)).unwrap();
            fs::write(card.path().join(folder).join("save0.bin"), b"one").unwrap();
        }
        let status = inspect_card(card.path(), "SCES_509.16");
        let folder = status.game_folder_name.clone().expect("the game's folder");
        assert_eq!(
            Some(folder.clone()),
            find_game_folder(card.path()).and_then(|p| p.file_name().map(|n| n.to_string_lossy().to_string()))
        );
        assert_eq!(status.slots[0].path, card.path().join(&folder).join("save0.bin").to_string_lossy());
    }

    #[test]
    fn each_game_shows_its_own_number_of_slots() {
        // Going Commando and Up Your Arsenal have four slots, Ratchet & Clank five.
        for (serial, folder, slots) in [
            ("SCES_509.16", "BESCES-50916RATCHET", 5),
            ("SCUS_972.68", "BASCUS-97268RATCHET", 4),
            ("SCES_516.07", "BESCES-51607RATCHET", 4),
            ("SCES_524.56", "BESCES-52456RATCHET", 4),
            ("SCUS_973.53", "BASCUS-97353RATCHET", 4),
        ] {
            let card = tempfile::tempdir().unwrap();
            fs::create_dir_all(card.path().join(folder)).unwrap();
            assert_eq!(inspect_card(card.path(), serial).slots.len(), slots, "{serial}");
        }
    }

    #[test]
    fn decodes_shift_jis_title() {
        // "Ratchet & Clank" in PS2 SJIS:
        let bytes = [
            0x82, 0x71, 0x82, 0x81, 0x82, 0x94, 0x82, 0x83, 0x82, 0x88, 0x82, 0x85, 0x82, 0x94, 0x81, 0x40, 0x81, 0x95,
            0x81, 0x40, 0x82, 0x62, 0x82, 0x8c, 0x82, 0x81, 0x82, 0x8e, 0x82, 0x8b, 0x00,
        ];
        let decoded = decode_shift_jis_or_ascii(&bytes);
        assert_eq!(decoded, Some("Ratchet & Clank".to_string()));
    }
}

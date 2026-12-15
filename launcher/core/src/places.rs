//! Where a game's set-up lives: the install folder, or another drive or an SD card.
//!
//! Every game is read from `<install>/active/<game>` (install.rs). A game put somewhere else lives
//! in `<place>/active/<game>`, and `<install>/active/<game>` is a link to it: a symbolic link, a
//! junction on Windows (no administrator needed). Everything that reads the game goes through the
//! link, so nothing else needs to know.
//!
//! A place is a folder: on a desktop `<drive>/OpenRAC` (the install folder itself for the drive it
//! is on), on Android `<the app's folder on the SD card>/games` (Context.getExternalFilesDirs, no
//! permission needed). Saves and mod data are not in a game's folder and do not move with it.

use std::path::{Path, PathBuf};

use serde::Serialize;

/// Space kept free beside a moved or new game: the logs, settings and crash reports it writes.
const SPARE_BYTES: u64 = 256 << 20;

/// A place the player can put games in, with its free space.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct InstallPlace {
    /// The folder games go in: `<place>/active/<game>`.
    pub path: PathBuf,
    /// What the player sees: `C:`, `Games (D:)`, `Internal storage`, `SD card`.
    pub label: String,
    /// Free bytes, when the system says.
    #[ts(type = "number | null")]
    pub free: Option<u64>,
    /// A drive that can be taken out (an SD card, a USB drive).
    pub removable: bool,
    /// The install folder: games there are not links.
    pub default: bool,
    /// A FAT32 drive: no file over 4 GB fits, so a disc image may not.
    pub fat32: bool,
    /// Why games cannot go there (a folder the player picked): read only, inside a game, too long
    /// a path for Windows. Shown at once, and Install stays off.
    pub problem: Option<String>,
}

/// Where one game is.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct GamePlace {
    /// The place the game was put in, when it is not the install folder.
    pub place: Option<PathBuf>,
    /// That place cannot be reached now: an SD card or a drive that was taken out.
    pub missing: bool,
}

/// `<place>/active/<game>`.
pub fn game_dir(place: &Path, game: &str) -> PathBuf {
    place.join("active").join(game)
}

/// Where `game` is: the place its link points into, and whether that place is there.
pub fn of(install: &Path, game: &str) -> GamePlace {
    let link = game_dir(install, game);
    let Some(target) = link_target(&link) else { return GamePlace::default() };
    // `<place>/active/<game>`: two folders up is the place.
    let place = target.parent().and_then(Path::parent).map(Path::to_path_buf);
    GamePlace { missing: !target.is_dir(), place }
}

/// Where the link at `link` points, when it is one.
fn link_target(link: &Path) -> Option<PathBuf> {
    let meta = std::fs::symlink_metadata(link).ok()?;
    if !meta.file_type().is_symlink() {
        return None;
    }
    let target = std::fs::read_link(link).ok()?;
    // Windows reads a junction back with the `\\?\` prefix; it names the same folder.
    let text = target.to_string_lossy();
    Some(text.strip_prefix(r"\\?\").map(PathBuf::from).unwrap_or(target))
}

/// Free bytes on the drive that holds `path`, or the nearest folder above it that exists.
pub fn free_bytes(path: &Path) -> Option<u64> {
    let existing = path.ancestors().find(|p| p.exists())?;
    free_bytes_at(existing)
}

#[cfg(unix)]
fn free_bytes_at(path: &Path) -> Option<u64> {
    use std::os::unix::ffi::OsStrExt;
    let c_path = std::ffi::CString::new(path.as_os_str().as_bytes()).ok()?;
    let mut stat = std::mem::MaybeUninit::<libc::statvfs>::uninit();
    // SAFETY: a valid C string and a buffer statvfs fills when it returns 0.
    let stat = unsafe {
        if libc::statvfs(c_path.as_ptr(), stat.as_mut_ptr()) != 0 {
            return None;
        }
        stat.assume_init()
    };
    #[allow(clippy::unnecessary_cast)] // the field types differ between systems
    Some(stat.f_bavail as u64 * stat.f_frsize as u64)
}

#[cfg(windows)]
fn free_bytes_at(path: &Path) -> Option<u64> {
    use std::os::windows::ffi::OsStrExt;
    let wide: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
    let mut free = 0u64;
    // SAFETY: a nul-ended path; the other two counts are not asked for.
    let ok = unsafe {
        windows_sys::Win32::Storage::FileSystem::GetDiskFreeSpaceExW(
            wide.as_ptr(),
            &mut free,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
        )
    };
    (ok != 0).then_some(free)
}

#[cfg(not(any(unix, windows)))]
fn free_bytes_at(_: &Path) -> Option<u64> {
    None
}

/// The places on this computer: the install folder first, then `<drive>/OpenRAC` on every other
/// drive a player can write to (Windows: fixed and removable drives; Linux: `/media`,
/// `/run/media`, `/mnt`; macOS: `/Volumes`), then `chosen`: folders the player picked before, or
/// that hold a game now, shown by their path.
pub fn desktop_places(install: &Path, chosen: &[PathBuf]) -> Vec<InstallPlace> {
    let mut places = drive_places(install);
    for dir in chosen {
        if places.iter().any(|p| &p.path == dir) {
            continue;
        }
        let label = dir.display().to_string();
        places.push(InstallPlace {
            free: free_bytes(dir),
            fat32: is_fat32(dir),
            path: dir.clone(),
            label,
            removable: false,
            default: false,
            problem: problem(install, dir),
        });
    }
    places
}

/// A folder the player picked, as a place: its free space and drive, labelled by its path.
pub fn describe(install: &Path, dir: &Path) -> InstallPlace {
    InstallPlace {
        free: free_bytes(dir),
        fat32: is_fat32(dir),
        path: dir.to_path_buf(),
        label: dir.display().to_string(),
        removable: false,
        default: false,
        problem: problem(install, dir),
    }
}

/// Why games of `install` cannot go in `dir`, checked before the player says Install.
fn problem(install: &Path, dir: &Path) -> Option<String> {
    if same_dir(dir, install) {
        return None;
    }
    if let Err(e) = check_place(install, dir) {
        return Some(e);
    }
    let near = dir.ancestors().find(|p| p.is_dir())?;
    check_writable(near).err()
}

/// The folders games of `install` are in now, other than the install folder (for the list of places).
pub fn in_use(install: &Path) -> Vec<PathBuf> {
    let Ok(entries) = std::fs::read_dir(install.join("active")) else { return Vec::new() };
    let mut out: Vec<PathBuf> =
        entries.flatten().filter_map(|e| of(install, &e.file_name().to_string_lossy()).place).collect();
    out.sort();
    out.dedup();
    out
}

fn drive_places(install: &Path) -> Vec<InstallPlace> {
    let mut places = vec![InstallPlace {
        path: install.to_path_buf(),
        label: default_label(install),
        free: free_bytes(install),
        removable: false,
        default: true,
        fat32: is_fat32(install),
        problem: None,
    }];
    for drive in drives() {
        if same_drive(&drive.root, install) {
            continue;
        }
        let path = drive.root.join("OpenRAC");
        places.push(InstallPlace {
            free: free_bytes(&drive.root),
            fat32: is_fat32(&drive.root),
            path,
            label: drive.label,
            removable: drive.removable,
            default: false,
            problem: None,
        });
    }
    places
}

/// Android's places: the app's own storage, then each SD card folder the system gives the app
/// (`external`: Context.getExternalFilesDirs past the first, mounted ones only).
pub fn android_places(install: &Path, external: &[PathBuf]) -> Vec<InstallPlace> {
    let mut places = vec![InstallPlace {
        path: install.to_path_buf(),
        label: "Internal storage".into(),
        free: free_bytes(install),
        removable: false,
        default: true,
        fat32: false,
        problem: None,
    }];
    for (i, dir) in external.iter().enumerate() {
        let label = if external.len() > 1 { format!("SD card {}", i + 1) } else { "SD card".into() };
        places.push(InstallPlace {
            path: dir.join("games"),
            label,
            free: free_bytes(dir),
            removable: true,
            default: false,
            fat32: is_fat32(dir),
            problem: None,
        });
    }
    places
}

/// The drive holding `path` (or the nearest folder above it that exists) is FAT32: files there stop
/// at 4 GB. False when it cannot be told.
pub fn is_fat32(path: &Path) -> bool {
    path.ancestors().find(|p| p.exists()).is_some_and(fat32_at)
}

#[cfg(any(target_os = "linux", target_os = "android"))]
fn fat32_at(path: &Path) -> bool {
    use std::os::unix::ffi::OsStrExt;
    // statfs's f_type for FAT (MSDOS_SUPER_MAGIC).
    const MSDOS_MAGIC: i64 = 0x4d44;
    let Ok(c_path) = std::ffi::CString::new(path.as_os_str().as_bytes()) else { return false };
    let mut stat = std::mem::MaybeUninit::<libc::statfs>::uninit();
    // SAFETY: a valid C string and a buffer statfs fills when it returns 0.
    if unsafe { libc::statfs(c_path.as_ptr(), stat.as_mut_ptr()) } != 0 {
        return false;
    }
    // SAFETY: statfs returned 0, so the buffer is filled.
    #[allow(clippy::unnecessary_cast)] // f_type's type differs between systems
    if unsafe { stat.assume_init() }.f_type as i64 == MSDOS_MAGIC {
        return true;
    }
    // FUSE drives (Android's SD cards, a Linux stick through fusefat) say what they are only in
    // the mount list.
    let mounts = std::fs::read_to_string("/proc/self/mounts").unwrap_or_default();
    card_is_vfat(path, &mounts) || mount_is_fat(&resolved(path), &mounts)
}

/// The mount holding `path` in `/proc/self/mounts` text (the longest mount point above it) is FAT.
#[cfg(any(target_os = "linux", target_os = "android", test))]
fn mount_is_fat(path: &Path, mounts: &str) -> bool {
    let mut best: Option<(usize, bool)> = None;
    for line in mounts.lines() {
        let fields: Vec<&str> = line.split_whitespace().collect();
        let [_, point, kind, ..] = fields.as_slice() else { continue };
        let point = unescape_mount(point);
        if !path.starts_with(&point) || best.is_some_and(|(len, _)| len > point.len()) {
            continue;
        }
        best = Some((point.len(), matches!(*kind, "vfat" | "msdos" | "fuse.fusefat" | "fuse.fatfs")));
    }
    best.is_some_and(|(_, fat)| fat)
}

/// `/storage/<volume id>/...` on Android is the card mounted at `/mnt/media_rw/<volume id>`: is that
/// mount `vfat` in `/proc/self/mounts` text?
#[cfg(any(target_os = "linux", target_os = "android", test))]
fn card_is_vfat(path: &Path, mounts: &str) -> bool {
    let Ok(rest) = path.strip_prefix("/storage") else { return false };
    let Some(volume) = rest.iter().next().map(|v| v.to_string_lossy().into_owned()) else { return false };
    mounts.lines().any(|line| {
        let fields: Vec<&str> = line.split_whitespace().collect();
        matches!(fields.as_slice(), [_, point, "vfat", ..] if point.rsplit('/').next() == Some(volume.as_str()))
    })
}

#[cfg(target_os = "macos")]
fn fat32_at(path: &Path) -> bool {
    use std::os::unix::ffi::OsStrExt;
    let Ok(c_path) = std::ffi::CString::new(path.as_os_str().as_bytes()) else { return false };
    let mut stat = std::mem::MaybeUninit::<libc::statfs>::uninit();
    // SAFETY: a valid C string and a buffer statfs fills when it returns 0.
    if unsafe { libc::statfs(c_path.as_ptr(), stat.as_mut_ptr()) } != 0 {
        return false;
    }
    // SAFETY: statfs returned 0, so the buffer is filled; f_fstypename is a nul-ended name.
    let name = unsafe { std::ffi::CStr::from_ptr(stat.assume_init().f_fstypename.as_ptr()) };
    name.to_bytes() == b"msdos"
}

#[cfg(windows)]
fn fat32_at(path: &Path) -> bool {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Storage::FileSystem::{GetVolumeInformationW, GetVolumePathNameW};
    let wide: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
    let mut root = [0u16; 261];
    let mut name = [0u16; 32];
    // SAFETY: nul-ended input, buffers with their sizes; the other answers are not asked for.
    let ok = unsafe {
        GetVolumePathNameW(wide.as_ptr(), root.as_mut_ptr(), root.len() as u32) != 0
            && GetVolumeInformationW(
                root.as_ptr(),
                std::ptr::null_mut(),
                0,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                name.as_mut_ptr(),
                name.len() as u32,
            ) != 0
    };
    let len = name.iter().position(|&c| c == 0).unwrap_or(0);
    ok && matches!(String::from_utf16_lossy(&name[..len]).as_str(), "FAT32" | "FAT")
}

#[cfg(not(any(target_os = "linux", target_os = "android", target_os = "macos", windows)))]
fn fat32_at(_: &Path) -> bool {
    false
}

fn default_label(install: &Path) -> String {
    match drive_letter(install) {
        Some(letter) => format!("{letter}: (default)"),
        None => "This computer (default)".into(),
    }
}

/// `C` for `C:\...`.
fn drive_letter(path: &Path) -> Option<char> {
    let text = path.to_string_lossy();
    let text = text.strip_prefix(r"\\?\").unwrap_or(&text);
    let mut chars = text.chars();
    let letter = chars.next().filter(char::is_ascii_alphabetic)?;
    (chars.next() == Some(':')).then(|| letter.to_ascii_uppercase())
}

struct Drive {
    root: PathBuf,
    label: String,
    removable: bool,
}

#[cfg(windows)]
fn drives() -> Vec<Drive> {
    use windows_sys::Win32::Storage::FileSystem::{GetDriveTypeW, GetLogicalDrives};
    // GetDriveTypeW's answers for a hard disk and a USB stick or card reader.
    const DRIVE_REMOVABLE: u32 = 2;
    const DRIVE_FIXED: u32 = 3;
    // SAFETY: no arguments; a bit per drive letter, A in bit 0.
    let mask = unsafe { GetLogicalDrives() };
    let mut out = Vec::new();
    for (bit, letter) in ('A'..='Z').enumerate() {
        if mask & (1 << bit) == 0 {
            continue;
        }
        let root = format!("{letter}:\\");
        let wide: Vec<u16> = root.encode_utf16().chain(Some(0)).collect();
        // SAFETY: a nul-ended root path.
        let kind = unsafe { GetDriveTypeW(wide.as_ptr()) };
        // Network, CD and RAM drives are left out: a game there would be slow or read-only.
        if kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE {
            out.push(Drive { root: root.into(), label: format!("{letter}:"), removable: kind == DRIVE_REMOVABLE });
        }
    }
    out
}

#[cfg(target_os = "linux")]
fn drives() -> Vec<Drive> {
    let mounts = std::fs::read_to_string("/proc/self/mounts").unwrap_or_default();
    linux_drives(&mounts)
}

/// The drives in `/proc/self/mounts` text a player puts games on: a real file system, written to,
/// under `/media`, `/run/media` or `/mnt` (where desktops and the Steam Deck mount drives and cards).
#[cfg(any(target_os = "linux", test))]
fn linux_drives(mounts: &str) -> Vec<Drive> {
    const FILE_SYSTEMS: [&str; 10] =
        ["ext4", "ext3", "btrfs", "xfs", "f2fs", "ntfs", "ntfs3", "exfat", "vfat", "fuseblk"];
    let mut out = Vec::new();
    for line in mounts.lines() {
        let fields: Vec<&str> = line.split_whitespace().collect();
        let [device, point, kind, options, ..] = fields.as_slice() else { continue };
        let point = unescape_mount(point);
        let under = ["/media/", "/run/media/", "/mnt/"].iter().any(|p| point.starts_with(p));
        let read_only = options.split(',').any(|o| o == "ro");
        if !under || read_only || !FILE_SYSTEMS.contains(kind) {
            continue;
        }
        let name = point.rsplit('/').next().unwrap_or(&point).to_string();
        // An SD card reader shows as mmcblk; USB drives are sd* but removable all the same.
        let removable = device.contains("mmcblk") || point.starts_with("/media/") || point.starts_with("/run/media/");
        out.push(Drive { root: point.into(), label: name, removable });
    }
    out
}

/// `/proc/self/mounts` writes a space in a name as `\040` (and a tab, a newline, a backslash).
#[cfg(any(target_os = "linux", target_os = "android", test))]
fn unescape_mount(text: &str) -> String {
    text.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\")
}

#[cfg(target_os = "macos")]
fn drives() -> Vec<Drive> {
    let Ok(entries) = std::fs::read_dir("/Volumes") else { return Vec::new() };
    entries
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.is_dir() && !same_drive(p, Path::new("/")))
        .map(|root| {
            let label = root.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            Drive { root, label, removable: true }
        })
        .collect()
}

#[cfg(not(any(windows, target_os = "linux", target_os = "macos")))]
fn drives() -> Vec<Drive> {
    Vec::new()
}

/// `a` and `b` are on one drive (the nearest folders that exist, compared).
fn same_drive(a: &Path, b: &Path) -> bool {
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        let dev = |p: &Path| p.ancestors().find_map(|p| std::fs::metadata(p).ok()).map(|m| m.dev());
        dev(a).is_some() && dev(a) == dev(b)
    }
    #[cfg(not(unix))]
    {
        drive_letter(a).is_some() && drive_letter(a) == drive_letter(b)
    }
}

/// Puts a game that is not set up yet in `place`: `<install>/active/<game>` becomes a link to
/// `<place>/active/<game>`. The install folder itself is no link; a link left from before goes.
/// A game already set up is moved with [`move_game`] instead.
pub fn put(install: &Path, game: &str, place: &Path) -> Result<(), String> {
    check_place(install, place)?;
    let link = game_dir(install, game);
    if same_dir(place, install) {
        if link_target(&link).is_some() {
            remove_link(&link)?;
        }
        return Ok(());
    }
    let target = game_dir(place, game);
    if link_target(&link).is_some_and(|t| same_dir(&t, &target)) {
        return std::fs::create_dir_all(&target).map_err(|e| write_error(&target, &e));
    }
    if link.exists() || link_target(&link).is_some() {
        if !is_empty_set_up(&link) {
            return Err(format!("{game} is already set up in {}: move it instead", link.display()));
        }
        remove_any(&link)?;
    }
    std::fs::create_dir_all(&target).map_err(|e| write_error(&target, &e))?;
    check_writable(&target)?;
    make_link(&link, &target)
}

/// Why `dir` could not be made or written, in plain words.
fn write_error(dir: &Path, e: &std::io::Error) -> String {
    match e.kind() {
        std::io::ErrorKind::ReadOnlyFilesystem => format!("{} is read only: choose another folder", dir.display()),
        std::io::ErrorKind::PermissionDenied => {
            format!("OpenRAC may not write to {}: choose another folder", dir.display())
        }
        std::io::ErrorKind::StorageFull => format!("the drive of {} is full", dir.display()),
        _ => format!("OpenRAC cannot write to {}: {e}", dir.display()),
    }
}

/// A folder that exists can still refuse new files (a read-only drive, missing rights).
fn check_writable(dir: &Path) -> Result<(), String> {
    let probe = dir.join(".openrac-write-test");
    std::fs::write(&probe, b"").map_err(|e| write_error(dir, &e))?;
    let _ = std::fs::remove_file(&probe);
    Ok(())
}

/// Puts back what a move cut short (the launcher closed, the power went): a game whose folder or
/// link is gone while `.<game>.old` (its old copy) waits beside it gets that copy back. A copy left
/// half made (`.<game>.moving`) is removed. Run at each start, before anything reads the games.
pub fn recover(install: &Path) {
    let active = install.join("active");
    let Ok(entries) = std::fs::read_dir(&active) else { return };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        if let Some(game) = name.strip_prefix('.').and_then(|n| n.strip_suffix(".moving-to")) {
            // A copy to another place that never ended: only the half copy goes.
            let half = std::fs::read_to_string(entry.path()).map(PathBuf::from).ok();
            let ours = format!(".{game}.moving");
            if let Some(half) = half.filter(|h| h.file_name().is_some_and(|n| n == ours.as_str())) {
                let _ = std::fs::remove_dir_all(half);
            }
            let _ = std::fs::remove_file(entry.path());
            continue;
        }
        let Some(game) = name.strip_prefix('.').and_then(|n| n.strip_suffix(".old")) else {
            if name.starts_with('.') && name.ends_with(".moving") {
                let _ = std::fs::remove_dir_all(entry.path());
            }
            continue;
        };
        let dir = active.join(game);
        let there = dir.exists() || link_target(&dir).is_some_and(|t| t.is_dir());
        if there {
            let _ = std::fs::remove_dir_all(entry.path());
        } else {
            if link_target(&dir).is_some() {
                let _ = remove_link(&dir);
            }
            let _ = std::fs::rename(entry.path(), &dir);
        }
    }
}

/// `a` and `b` are one folder: the same path once links, `..` and letter case (where the drive
/// ignores it) are resolved. Missing folders are compared from their nearest existing parent.
fn same_dir(a: &Path, b: &Path) -> bool {
    resolved(a) == resolved(b)
}

/// `path` with links and `..` resolved through its nearest existing folder; the rest kept as written.
fn resolved(path: &Path) -> PathBuf {
    let mut rest = Vec::new();
    let mut base = path;
    loop {
        if let Ok(real) = std::fs::canonicalize(base) {
            let mut out = real;
            for part in rest.iter().rev() {
                out.push(part);
            }
            return strip_verbatim(out);
        }
        match (base.parent(), base.file_name()) {
            (Some(parent), Some(name)) => {
                rest.push(name.to_os_string());
                base = parent;
            }
            _ => return path.to_path_buf(),
        }
    }
}

/// Windows writes resolved paths as `\\?\C:\...`; the same folder as `C:\...`.
fn strip_verbatim(path: PathBuf) -> PathBuf {
    let text = path.to_string_lossy();
    match text.strip_prefix(r"\\?\") {
        Some(rest) if !rest.starts_with("UNC") => PathBuf::from(rest),
        _ => path,
    }
}

/// Longest place path on Windows: the deepest file of a game adds about 120 letters, and the
/// game's own tools stop at 260 (MAX_PATH).
#[cfg(any(windows, test))]
const MAX_WINDOWS_PLACE: usize = 100;

/// A place the player picked must be a full path, and not inside the install folder's games
/// (a game there would sit inside another game's link).
fn check_place(install: &Path, place: &Path) -> Result<(), String> {
    if !place.is_absolute() {
        return Err(format!("{} is not a full path", place.display()));
    }
    if !same_dir(place, install) && resolved(place).starts_with(resolved(&install.join("active"))) {
        return Err(format!("{} is inside OpenRAC's own games folder: choose another folder", place.display()));
    }
    check_system(place)
}

/// What only Windows refuses: a network folder (a junction cannot point there) and a path too long
/// for the game's tools.
#[cfg(windows)]
fn check_system(place: &Path) -> Result<(), String> {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Storage::FileSystem::{GetDriveTypeW, GetVolumePathNameW};
    // GetDriveTypeW's answer for a network drive.
    const DRIVE_REMOTE: u32 = 4;
    if let Some(problem) = windows_path_problem(&place.to_string_lossy()) {
        return Err(problem);
    }
    let near = place.ancestors().find(|p| p.exists()).unwrap_or(place);
    let wide: Vec<u16> = near.as_os_str().encode_wide().chain(Some(0)).collect();
    let mut root = [0u16; 261];
    // SAFETY: nul-ended input and a buffer of the size given.
    let kind = unsafe {
        if GetVolumePathNameW(wide.as_ptr(), root.as_mut_ptr(), root.len() as u32) == 0 {
            return Ok(());
        }
        GetDriveTypeW(root.as_ptr())
    };
    if kind == DRIVE_REMOTE {
        return Err("a network drive cannot hold games: choose a drive in this computer".into());
    }
    Ok(())
}

/// What Windows cannot use in a place's path as written: a network path, or one too long.
#[cfg(any(windows, test))]
fn windows_path_problem(text: &str) -> Option<String> {
    let text = text.strip_prefix(r"\\?\").unwrap_or(text);
    if text.starts_with(r"\\") || text.starts_with("UNC\\") {
        return Some("a network folder cannot hold games: choose a folder on this computer".into());
    }
    let letters = text.chars().count();
    (letters > MAX_WINDOWS_PLACE).then(|| {
        format!("that folder's path is too long for Windows ({letters} letters, at most {MAX_WINDOWS_PLACE}): choose a shorter one")
    })
}

#[cfg(not(windows))]
fn check_system(_: &Path) -> Result<(), String> {
    Ok(())
}

/// A game folder that holds no set-up: nothing in `data/iso_data/<game>` (a link to a place that
/// is gone counts as empty too).
fn is_empty_set_up(dir: &Path) -> bool {
    let iso_data = dir.join("data").join("iso_data");
    std::fs::read_dir(&iso_data).map(|mut d| d.next().is_none()).unwrap_or(true)
}

fn remove_any(path: &Path) -> Result<(), String> {
    if link_target(path).is_some() {
        return remove_link(path);
    }
    std::fs::remove_dir_all(path).map_err(|e| format!("cannot remove {}: {e}", path.display()))
}

#[cfg(unix)]
fn make_link(link: &Path, target: &Path) -> Result<(), String> {
    if let Some(parent) = link.parent() {
        std::fs::create_dir_all(parent).map_err(|e| write_error(parent, &e))?;
    }
    std::os::unix::fs::symlink(target, link).map_err(|e| link_error(link, &e))
}

#[cfg(windows)]
fn make_link(link: &Path, target: &Path) -> Result<(), String> {
    if let Some(parent) = link.parent() {
        std::fs::create_dir_all(parent).map_err(|e| write_error(parent, &e))?;
    }
    // A symbolic link needs Developer Mode or an administrator; a junction does not.
    crate::junction::create(link, &strip_verbatim(target.to_path_buf())).map_err(|e| link_error(link, &e))
}

#[cfg(not(any(unix, windows)))]
fn make_link(_: &Path, _: &Path) -> Result<(), String> {
    Err("links are not supported here".into())
}

/// Why a game's link could not be made: most often the install folder's drive takes no links.
fn link_error(link: &Path, e: &std::io::Error) -> String {
    let folder = link.parent().and_then(Path::parent).unwrap_or(link);
    format!(
        "the drive of OpenRAC's install folder ({}) cannot hold links ({e}). It needs NTFS, ext4, APFS or similar, not FAT or exFAT",
        folder.display()
    )
}

/// Removes the link itself, never what it points to.
fn remove_link(link: &Path) -> Result<(), String> {
    // A directory link on Windows (a junction) is removed as a folder; elsewhere as a file.
    let removed = if cfg!(windows) { std::fs::remove_dir(link) } else { std::fs::remove_file(link) };
    removed.map_err(|e| format!("cannot remove the link {}: {e}", link.display()))
}

/// Takes a game whose place is gone off the list: only its link goes, so putting the SD card back
/// later and choosing that place again finds the set-up as it was.
pub fn forget(install: &Path, game: &str) -> Result<(), String> {
    let link = game_dir(install, game);
    if link_target(&link).is_some() {
        remove_link(&link)?;
    }
    Ok(())
}

/// Bytes in the files under `dir`; a link to a file counts as the file it points to (a move copies
/// that file where no link can be made).
pub fn size_of(dir: &Path) -> u64 {
    let Ok(entries) = std::fs::read_dir(dir) else { return 0 };
    entries
        .flatten()
        .map(|e| {
            let path = e.path();
            match e.file_type() {
                Ok(t) if t.is_dir() => size_of(&path),
                Ok(t) if t.is_symlink() => {
                    std::fs::metadata(&path).map(|m| if m.is_file() { m.len() } else { 0 }).unwrap_or(0)
                }
                Ok(_) => e.metadata().map(|m| m.len()).unwrap_or(0),
                Err(_) => 0,
            }
        })
        .sum()
}

/// Checks `place` has room for `bytes` more, with some spare.
pub fn check_room(place: &Path, bytes: u64) -> Result<(), String> {
    let Some(free) = free_bytes(place) else { return Ok(()) };
    if free < bytes + SPARE_BYTES {
        return Err(format!("not enough space: it needs {} and {} is free", gb(bytes + SPARE_BYTES), gb(free)));
    }
    Ok(())
}

fn gb(bytes: u64) -> String {
    format!("{:.1} GB", bytes as f64 / (1u64 << 30) as f64)
}

/// Moves a set-up `game` to `place` (the install folder or another), with `progress(done, total)`
/// in bytes as it copies. A move on one drive is a rename; across drives the files are copied,
/// then the old ones removed. `discs`: Android's Disc images folder; an image there that the game
/// linked to is copied with the game (an SD card takes no links) and then removed, to free the space.
///
/// The old set-up is only removed once the new one is whole and in place: a failed copy leaves it
/// as it was.
pub fn move_game(
    install: &Path,
    game: &str,
    place: &Path,
    discs: Option<&Path>,
    mut progress: impl FnMut(u64, u64),
) -> Result<(), String> {
    check_place(install, place)?;
    let link = game_dir(install, game);
    let from = link_target(&link).unwrap_or_else(|| link.clone());
    if !from.is_dir() {
        return Err(format!("{game} cannot be found at {}", from.display()));
    }
    let to = if same_dir(place, install) { link.clone() } else { game_dir(place, game) };
    // `to` may be the game's own link: compare it by its folder, without following the link.
    if (to == link && link_target(&link).is_none()) || (to != link && same_dir(&to, &from)) {
        return Ok(());
    }
    if resolved(place).starts_with(resolved(&from)) {
        return Err(format!("{} is inside {game}'s own folder: choose another folder", place.display()));
    }
    if to.exists() && to != link {
        return Err(format!("{} already holds a copy of {game}: remove it first", to.display()));
    }
    let parent = to.parent().ok_or("no folder to move into")?;
    std::fs::create_dir_all(parent).map_err(|e| write_error(parent, &e))?;
    let temp = parent.join(format!(".{game}.moving"));
    if temp.exists() {
        std::fs::remove_dir_all(&temp).map_err(|e| format!("cannot remove {}: {e}", temp.display()))?;
    }
    let note = moving_note(install, game);
    let result = move_into(&from, &to, &link, &temp, &note, discs, &mut progress);
    let _ = std::fs::remove_file(&note);
    result
}

/// `<install>/active/.<game>.moving-to`: names the folder a move is copying into.
fn moving_note(install: &Path, game: &str) -> PathBuf {
    install.join("active").join(format!(".{game}.moving-to"))
}

/// move_game's copy and swap, once the places are checked.
fn move_into(
    from: &Path,
    to: &Path,
    link: &Path,
    temp: &Path,
    note: &Path,
    discs: Option<&Path>,
    progress: &mut impl FnMut(u64, u64),
) -> Result<(), String> {
    let parent = temp.parent().ok_or("no folder to move into")?;
    let game = link.file_name().unwrap_or_default().to_string_lossy();

    // One drive: a rename, nothing copied.
    let mut copied_links = Vec::new();
    let mut copied = None;
    let renamed = std::fs::rename(from, temp).is_ok();
    if !renamed {
        // Some FAT drives (FUSE ones) answer a too big file with a vague error: tell it first.
        if is_fat32(parent) {
            if let Some(file) = first_over_fat32(from) {
                return Err(too_big_for_fat32(&file));
            }
        }
        let total = size_of(from);
        check_room(parent, total)?;
        // Where the copy goes, for recover to clear it away if OpenRAC stops while copying.
        if let Some(text) = temp.to_str() {
            let _ = std::fs::write(note, text);
        }
        let mut done = 0;
        let copy = copy_tree(
            &Moving { from, to },
            from,
            temp,
            &mut |n| {
                done += n;
                progress(done, total);
            },
            &mut copied_links,
        );
        if let Err(e) = copy {
            let _ = std::fs::remove_dir_all(temp);
            return Err(e);
        }
        let _ = std::fs::remove_file(note);
        copied = Some(total);
    }

    // Swap, in the order that leaves the least undone if it stops half way (recover puts the old
    // folder back): the new folder takes its name first, then the link changes.
    let old_aside = link.with_file_name(format!(".{game}.old"));
    let put_in = |from: &Path, to: &Path| {
        std::fs::rename(from, to).map_err(|e| format!("cannot put {} in place: {e}", to.display()))
    };
    // If the new folder cannot take its name, the game goes back as it was.
    let undo = |e: String| {
        if renamed {
            let _ = std::fs::rename(temp, from);
        }
        if link_target(link).is_none() && !link.exists() && from != link {
            let _ = make_link(link, from);
        }
        e
    };
    // A drive that loses files as a folder is renamed (seen with a FUSE FAT driver) must not cost
    // the game: the new copy is weighed before the old one goes.
    let check = || match copied {
        Some(total) if size_of(to) < total => {
            let _ = std::fs::remove_dir_all(to);
            Err(format!("the drive at {} lost files while they were copied: the game stays where it was", to.display()))
        }
        _ => Ok(()),
    };
    if to == link {
        remove_link(link)?;
        put_in(temp, to).and_then(|()| check()).map_err(undo)?;
    } else {
        put_in(temp, to).and_then(|()| check()).map_err(undo)?;
        if link_target(link).is_some() {
            remove_link(link)?;
        } else if link.exists() {
            std::fs::rename(link, &old_aside).map_err(|e| format!("cannot set {} aside: {e}", link.display()))?;
        }
        make_link(link, to)?;
    }

    // The old copy, now that the new one is in place.
    if !renamed {
        let old = if old_aside.exists() { old_aside.clone() } else { from.to_path_buf() };
        let _ = std::fs::remove_dir_all(&old);
        if let Some(discs) = discs {
            for target in copied_links.iter().filter(|t| t.starts_with(discs)) {
                let _ = std::fs::remove_file(target);
            }
        }
    } else if old_aside.exists() {
        let _ = std::fs::remove_dir_all(&old_aside);
    }
    Ok(())
}

/// A game's folder as it moves: links inside it that name its old place are made to name the new one.
struct Moving<'a> {
    from: &'a Path,
    to: &'a Path,
}

/// Copies `from` into a new folder `to`. A link is made again where the drive takes links (one into
/// the game itself names its new place), else what it points to is copied, and its target recorded
/// in `copied_links`. A link to nothing is left out: there is nothing to copy.
fn copy_tree(
    moving: &Moving,
    from: &Path,
    to: &Path,
    progress: &mut dyn FnMut(u64),
    copied_links: &mut Vec<PathBuf>,
) -> Result<(), String> {
    std::fs::create_dir_all(to).map_err(|e| copy_error(from, to, &e))?;
    let entries = std::fs::read_dir(from).map_err(|e| format!("cannot read {}: {e}", from.display()))?;
    for entry in entries {
        let entry = entry.map_err(|e| e.to_string())?;
        let (src, dest) = (entry.path(), to.join(entry.file_name()));
        let kind = entry.file_type().map_err(|e| e.to_string())?;
        if kind.is_dir() {
            copy_tree(moving, &src, &dest, progress, copied_links)?;
            continue;
        }
        if kind.is_symlink() {
            let target = std::fs::read_link(&src).map_err(|e| e.to_string())?;
            let Ok(meta) = std::fs::metadata(&src) else { continue };
            let new_target = match target.strip_prefix(moving.from) {
                Ok(inside) => moving.to.join(inside),
                Err(_) => target.clone(),
            };
            if relink(&new_target, &dest) {
                // size_of counted what it points to.
                progress(if meta.is_file() { meta.len() } else { 0 });
                continue;
            }
            if meta.is_dir() {
                copy_tree(moving, &src, &dest, progress, copied_links)?;
                continue;
            }
            if target.is_absolute() && !target.starts_with(moving.from) {
                copied_links.push(target);
            }
        }
        copy_file(&src, &dest, progress)?;
    }
    Ok(())
}

#[cfg(unix)]
fn relink(target: &Path, dest: &Path) -> bool {
    std::os::unix::fs::symlink(target, dest).is_ok()
}

#[cfg(not(unix))]
fn relink(_: &Path, _: &Path) -> bool {
    false
}

/// What a failed copy tells the player: the common causes said plainly.
fn too_big_for_fat32(file: &Path) -> String {
    format!(
        "{} is over 4 GB and that drive (FAT32) cannot hold it. Choose another place, or format the drive as exFAT",
        file.display()
    )
}

/// FAT32 holds files up to 4 GB less one byte.
const FAT32_MAX_FILE: u64 = (4 << 30) - 1;

/// The first file in `dir` (or one a link there points to) too big for FAT32.
fn first_over_fat32(dir: &Path) -> Option<PathBuf> {
    for entry in std::fs::read_dir(dir).ok()?.flatten() {
        let path = entry.path();
        match std::fs::metadata(&path) {
            Ok(meta) if meta.is_dir() && !entry.file_type().is_ok_and(|t| t.is_symlink()) => {
                if let Some(found) = first_over_fat32(&path) {
                    return Some(found);
                }
            }
            Ok(meta) if meta.is_file() && meta.len() > FAT32_MAX_FILE => return Some(path),
            _ => {}
        }
    }
    None
}

fn copy_error(src: &Path, dest: &Path, e: &std::io::Error) -> String {
    match e.kind() {
        std::io::ErrorKind::FileTooLarge => too_big_for_fat32(src),
        std::io::ErrorKind::StorageFull => format!("the drive is full: {} did not fit", src.display()),
        std::io::ErrorKind::PermissionDenied | std::io::ErrorKind::ReadOnlyFilesystem => {
            format!("OpenRAC may not write to {}", dest.display())
        }
        _ => format!("cannot copy {} to {}: {e}", src.display(), dest.display()),
    }
}

/// Copies one file in blocks, telling `progress` each block's size.
fn copy_file(src: &Path, dest: &Path, progress: &mut dyn FnMut(u64)) -> Result<(), String> {
    use std::io::{Read, Write};
    const BLOCK: usize = 8 << 20;
    let fail = |e: std::io::Error| copy_error(src, dest, &e);
    let mut input = std::fs::File::open(src).map_err(fail)?;
    let mut output = std::fs::File::create(dest).map_err(fail)?;
    let mut buf = vec![0u8; BLOCK];
    loop {
        let n = input.read(&mut buf).map_err(fail)?;
        if n == 0 {
            break;
        }
        output.write_all(&buf[..n]).map_err(fail)?;
        progress(n as u64);
    }
    output.sync_all().map_err(fail)?;
    // The build steps compare file times, and a built program must stay runnable. A drive that keeps
    // neither (FAT) refuses them; the copy is whole all the same.
    if let Ok(meta) = std::fs::metadata(src) {
        let _ = std::fs::set_permissions(dest, meta.permissions());
        if let Ok(modified) = meta.modified() {
            let _ = output.set_modified(modified);
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn set_up(dir: &Path, game: &str) {
        let iso = dir.join("data/iso_data").join(game);
        std::fs::create_dir_all(&iso).unwrap();
        std::fs::write(iso.join("buildinfo.json"), b"[]").unwrap();
        std::fs::write(iso.join("disc.iso"), vec![7u8; 4096]).unwrap();
    }

    #[test]
    fn a_game_put_elsewhere_is_reached_through_its_link() {
        let (install, place) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        put(install.path(), "rac2", place.path()).unwrap();
        set_up(&game_dir(install.path(), "rac2"), "rac2");
        assert!(game_dir(place.path(), "rac2").join("data/iso_data/rac2/disc.iso").is_file());
        assert_eq!(of(install.path(), "rac2"), GamePlace { place: Some(place.path().into()), missing: false });
    }

    #[test]
    fn a_place_that_is_gone_is_missing_not_empty() {
        let (install, place) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        let card = place.path().join("card");
        put(install.path(), "rac1", &card).unwrap();
        std::fs::remove_dir_all(&card).unwrap();
        assert!(of(install.path(), "rac1").missing);
        forget(install.path(), "rac1").unwrap();
        assert_eq!(of(install.path(), "rac1"), GamePlace::default());
    }

    #[test]
    fn a_place_inside_the_games_folder_is_refused() {
        let install = tempfile::tempdir().unwrap();
        let inside = install.path().join("active/rac1/data");
        assert!(put(install.path(), "rac2", &inside).is_err());
        assert!(put(install.path(), "rac2", Path::new("relative")).is_err());
    }

    #[test]
    fn a_folder_picked_before_or_in_use_is_listed_once() {
        let (install, place) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        put(install.path(), "rac1", place.path()).unwrap();
        let used = in_use(install.path());
        assert_eq!(used, [place.path().to_path_buf()]);
        let both = [used.clone(), used].concat();
        let listed = desktop_places(install.path(), &both);
        assert_eq!(listed.iter().filter(|p| p.path == place.path()).count(), 1);
    }

    #[test]
    fn a_move_into_the_games_own_folder_is_refused() {
        let install = tempfile::tempdir().unwrap();
        let dir = game_dir(install.path(), "rac1");
        set_up(&dir, "rac1");
        assert!(move_game(install.path(), "rac1", &dir.join("x"), None, |_, _| {}).is_err());
        assert!(dir.join("data/iso_data/rac1/disc.iso").is_file());
    }

    #[test]
    fn a_move_cut_short_is_put_back() {
        let install = tempfile::tempdir().unwrap();
        let active = install.path().join("active");
        set_up(&active.join(".rac1.old"), "rac1");
        std::fs::create_dir_all(active.join(".rac2.moving/data")).unwrap();
        let elsewhere = tempfile::tempdir().unwrap();
        let half = elsewhere.path().join("active/.rac3.moving");
        std::fs::create_dir_all(half.join("data")).unwrap();
        std::fs::write(active.join(".rac3.moving-to"), half.to_str().unwrap()).unwrap();
        let kept = elsewhere.path().join("active/rac3");
        std::fs::create_dir_all(&kept).unwrap();
        std::fs::write(active.join(".rac4.moving-to"), kept.to_str().unwrap()).unwrap();
        recover(install.path());
        assert!(!half.exists() && kept.exists());
        assert!(!active.join(".rac3.moving-to").exists());
        assert!(game_dir(install.path(), "rac1").join("data/iso_data/rac1/disc.iso").is_file());
        assert!(!active.join(".rac1.old").exists());
        assert!(!active.join(".rac2.moving").exists());
    }

    #[test]
    fn an_android_card_is_fat32_by_its_own_mount() {
        let mounts = "/dev/block/vold/public:179,1 /mnt/media_rw/1A2B-3C4D vfat rw 0 0\n\
                      /dev/fuse /storage/1A2B-3C4D fuse rw 0 0\n";
        let card = Path::new("/storage/1A2B-3C4D/Android/data/dev.openrac.launcher/files");
        assert!(card_is_vfat(card, mounts));
        assert!(!card_is_vfat(card, &mounts.replace("vfat", "exfat")));
        assert!(!card_is_vfat(Path::new("/data/user/0/x"), mounts));
    }

    #[test]
    fn windows_refuses_network_and_too_long_places() {
        assert!(windows_path_problem(r"D:\Games\OpenRAC").is_none());
        assert!(windows_path_problem(r"\\?\D:\Games").is_none());
        assert!(windows_path_problem(r"\\nas\share\games").is_some());
        assert!(windows_path_problem(r"\\?\UNC\nas\share").is_some());
        let deep = format!(r"D:\{}", "ż".repeat(MAX_WINDOWS_PLACE));
        assert!(windows_path_problem(&deep).unwrap().contains("too long"));
    }

    #[test]
    fn a_fuse_fat_stick_is_fat32_by_its_mount() {
        let mounts = "/dev/sda1 / ext4 rw 0 0\n\
                      fusefat /media/me/My\\040Stick fuse.fusefat rw 0 0\n\
                      /dev/sdc1 /media/me/My\\040Stick/inner ext4 rw 0 0\n";
        assert!(mount_is_fat(Path::new("/media/me/My Stick/games"), mounts));
        assert!(!mount_is_fat(Path::new("/media/me/My Stick/inner/games"), mounts));
        assert!(!mount_is_fat(Path::new("/home/me"), mounts));
    }

    #[test]
    fn put_refuses_a_game_already_set_up() {
        let (install, place) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        set_up(&game_dir(install.path(), "rac1"), "rac1");
        assert!(put(install.path(), "rac1", place.path()).is_err());
        put(install.path(), "rac1", install.path()).unwrap();
    }

    #[test]
    fn a_game_moves_there_and_back() {
        let (install, place) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        set_up(&game_dir(install.path(), "rac1"), "rac1");
        move_game(install.path(), "rac1", place.path(), None, |_, _| {}).unwrap();
        assert_eq!(of(install.path(), "rac1").place.as_deref(), Some(place.path()));
        assert!(game_dir(install.path(), "rac1").join("data/iso_data/rac1/disc.iso").is_file());
        move_game(install.path(), "rac1", install.path(), None, |_, _| {}).unwrap();
        assert_eq!(of(install.path(), "rac1"), GamePlace::default());
        assert!(game_dir(install.path(), "rac1").join("data/iso_data/rac1/disc.iso").is_file());
        assert!(!game_dir(place.path(), "rac1").exists());
    }

    #[test]
    fn a_copy_moves_every_byte_and_reports_it() {
        let (install, other) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        let from = game_dir(install.path(), "rac1");
        set_up(&from, "rac1");
        let to = other.path().join("copy");
        let mut seen = 0;
        let moving = Moving { from: &from, to: &to };
        copy_tree(&moving, &from, &to, &mut |n| seen += n, &mut Vec::new()).unwrap();
        assert_eq!(seen, size_of(&from));
        assert_eq!(std::fs::read(to.join("data/iso_data/rac1/disc.iso")).unwrap(), vec![7u8; 4096]);
    }

    #[cfg(unix)]
    #[test]
    fn links_inside_the_game_follow_it_and_broken_ones_are_left_out() {
        let (install, other) = (tempfile::tempdir().unwrap(), tempfile::tempdir().unwrap());
        let from = game_dir(install.path(), "rac1");
        set_up(&from, "rac1");
        let disc = from.join("data/iso_data/rac1/disc.iso");
        std::os::unix::fs::symlink(&disc, from.join("data/disc-link.iso")).unwrap();
        std::os::unix::fs::symlink(from.join("gone"), from.join("data/broken")).unwrap();
        let to = other.path().join("copy");
        let moving = Moving { from: &from, to: &to };
        copy_tree(&moving, &from, &to, &mut |_| {}, &mut Vec::new()).unwrap();
        let link = std::fs::read_link(to.join("data/disc-link.iso")).unwrap();
        assert_eq!(link, to.join("data/iso_data/rac1/disc.iso"));
        assert!(!to.join("data/broken").exists() && to.join("data/broken").symlink_metadata().is_err());
    }

    #[test]
    fn linux_drives_are_the_writable_ones_under_media() {
        let mounts = "/dev/nvme0n1p2 / ext4 rw 0 0\n\
                      /dev/mmcblk0p1 /run/media/deck/My\\040Card exfat rw,nosuid 0 0\n\
                      /dev/sdb1 /media/me/Games ntfs3 rw 0 0\n\
                      /dev/sr0 /media/me/DISC iso9660 ro 0 0\n\
                      tmpfs /mnt/tmp tmpfs rw 0 0\n";
        let found: Vec<_> = linux_drives(mounts).into_iter().map(|d| (d.label, d.removable)).collect();
        assert_eq!(found, [("My Card".to_string(), true), ("Games".to_string(), true)]);
    }

    #[test]
    fn drive_letters_are_read_with_or_without_the_long_prefix() {
        assert_eq!(drive_letter(Path::new(r"d:\Games")), Some('D'));
        assert_eq!(drive_letter(Path::new(r"\\?\C:\Users")), Some('C'));
        assert_eq!(drive_letter(Path::new("/home/me")), None);
    }
}

//! HDR and the renderer. The game's HDR output needs Vulkan, so `hdr = on` in a game's settings
//! starts it with Vulkan whatever renderer is picked (port/game/common/frontend.cpp). Picking
//! OpenGL as the default turns HDR off in every game, and picking it for one game turns it off in
//! that game, so OpenGL is what then plays.

use std::path::Path;

use crate::differences::{read_value, with_value, write_settings};

/// The settings key and the value that ask for HDR (port/common/hdr.h, kModeKeys).
const KEY: &str = "hdr";
const ON: &str = "on";
const OFF: &str = "off";

/// Sets `hdr = off` in every game's settings file under `data_home` that has HDR on. Returns the
/// names of the files it changed, such as `rac1-ntsc`, sorted.
pub fn turn_off_everywhere(data_home: &Path) -> Result<Vec<String>, String> {
    turn_off(data_home, None)
}

/// As turn_off_everywhere, for the versions of `game` (`rac1`) only.
pub fn turn_off_for_game(data_home: &Path, game: &str) -> Result<Vec<String>, String> {
    turn_off(data_home, Some(game))
}

fn turn_off(data_home: &Path, game: Option<&str>) -> Result<Vec<String>, String> {
    let dir = data_home.join("settings");
    // No settings folder: no game has run yet, so none has HDR on.
    let Ok(entries) = std::fs::read_dir(&dir) else {
        return Ok(Vec::new());
    };
    let mut changed = Vec::new();
    for entry in entries.flatten() {
        let path = entry.path();
        // Only the games' own files (<game>-<version>.ini).
        if path.extension().is_none_or(|e| e != "ini") {
            continue;
        }
        let stem = path.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
        if game.is_some_and(|game| stem.split_once('-').map(|(g, _)| g) != Some(game)) {
            continue;
        }
        let Ok(text) = std::fs::read_to_string(&path) else { continue };
        // The last line counts, as in the port.
        if read_value(&text, KEY).as_deref() != Some(ON) {
            continue;
        }
        write_settings(&path, &with_value(&text, KEY, OFF))?;
        changed.push(stem);
    }
    changed.sort();
    Ok(changed)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn turns_off_only_the_games_with_hdr_on() {
        let home = tempfile::tempdir().unwrap();
        let dir = home.path().join("settings");
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("rac1-ntsc.ini"), "hdr = on\nvsync = adaptive\n").unwrap();
        std::fs::write(dir.join("rac2-ntsc2.ini"), "hdr = off\n").unwrap();
        std::fs::write(dir.join("rac3-ntsc.ini"), "vsync = on\n").unwrap();
        std::fs::write(dir.join("notes.txt"), "hdr = on\n").unwrap();

        assert_eq!(turn_off_everywhere(home.path()).unwrap(), ["rac1-ntsc"]);
        let rac1 = std::fs::read_to_string(dir.join("rac1-ntsc.ini")).unwrap();
        assert_eq!(read_value(&rac1, KEY).as_deref(), Some(OFF));
        assert!(rac1.contains("vsync = adaptive"));
        assert_eq!(std::fs::read_to_string(dir.join("rac3-ntsc.ini")).unwrap(), "vsync = on\n");
        assert_eq!(std::fs::read_to_string(dir.join("notes.txt")).unwrap(), "hdr = on\n");
        // Run again: nothing left to change.
        assert!(turn_off_everywhere(home.path()).unwrap().is_empty());
    }

    #[test]
    fn one_game_leaves_the_others() {
        let home = tempfile::tempdir().unwrap();
        let dir = home.path().join("settings");
        std::fs::create_dir_all(&dir).unwrap();
        for name in ["rac1-ntsc", "rac1-pal", "rac2-ntsc2"] {
            std::fs::write(dir.join(format!("{name}.ini")), "hdr = on\n").unwrap();
        }
        assert_eq!(turn_off_for_game(home.path(), "rac1").unwrap(), ["rac1-ntsc", "rac1-pal"]);
        let rac2 = std::fs::read_to_string(dir.join("rac2-ntsc2.ini")).unwrap();
        assert_eq!(read_value(&rac2, KEY).as_deref(), Some(ON));
    }

    #[test]
    fn no_settings_folder_changes_nothing() {
        let home = tempfile::tempdir().unwrap();
        assert!(turn_off_everywhere(home.path()).unwrap().is_empty());
    }
}

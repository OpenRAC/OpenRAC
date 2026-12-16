//! The places a game's levels are, as the presence names them: the planet and the place on it.
//!
//! The names are the games' own. Each game keeps a table by level number of two text ids, the place
//! and the planet, which its planet screen prints, and the tables here are those with the English
//! texts filled in: Going Commando's at 0x00258D70 (NTSC-U v1.01; PAL has the same texts), Up Your
//! Arsenal's at 0x0037FA58 (PAL; NTSC-U has the same). Ratchet & Clank's are in [`crate::saves`].

use crate::saves::{RAC1_LOCATIONS, RAC1_PLANETS};

/// Where the player is in a game's story.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Place {
    /// A planet, and the place on it when that has a name of its own.
    Planet { planet: &'static str, location: Option<&'static str> },
    /// One of Up Your Arsenal's side-scrolling Qwark levels, and its episode's title when it has one.
    VidComic { title: Option<&'static str> },
}

impl Place {
    /// What the player does there: "Exploring Kerwan · Metropolis".
    pub fn doing(&self) -> String {
        match self {
            Place::Planet { planet, location: Some(location) } => format!("Exploring {planet} · {location}"),
            Place::Planet { planet, location: None } => format!("Exploring {planet}"),
            Place::VidComic { title: Some(title) } => format!("Qwark Vid-Comic · {title}"),
            Place::VidComic { title: None } => "Playing a Qwark Vid-Comic".into(),
        }
    }
}

/// Going Commando's planets and places by level number. The port gives the Insomniac Museum its
/// program's number, 30; to the game it is level 21 (port/game/rac2/host/level.c).
const RAC2: &[(u32, &str, &str)] = &[
    (0, "Aranos", "Flying Lab"),
    (1, "Oozla", "Megacorp Outlet"),
    (2, "Maktar Nebula", "Maktar Resort"),
    (3, "Endako", "Megapolis"),
    (4, "Barlow", "Vukovar Canyon"),
    (5, "Feltzin System", "Thug Rendezvous"),
    (6, "Notak", "Canal City"),
    (7, "Siberius", "Frozen Base"),
    (8, "Tabora", "Mining Area"),
    (9, "Dobbo", "Testing Facility"),
    (10, "Hrugis Cloud", "Deep Space Disposal"),
    (11, "Joba", "Megacorp Games"),
    (12, "Todano", "Megacorp Armory"),
    (13, "Boldan", "Silver City"),
    (14, "Aranos", "Flying Lab"),
    (15, "Gorn", "Thugs-4-Less Fleet"),
    (16, "Snivelak", "Thug HQ"),
    (17, "Smolg", "Distribution Facility"),
    (18, "Damosel", "Allgon City"),
    (19, "Grelbin", "Tundor Wastes"),
    (20, "Yeedil", "Protopet Factory"),
    (21, "Dantopia", "Insomniac Museum"),
    (22, "Dobbo Orbit", "Testing Facility Moon"),
    (23, "Damosel Orbit", "Testing Facility Moon"),
    (24, "Ship Shack", "Slim Cognito's"),
    (25, "Wupash Nebula", ""),
    (26, "Maktar Nebula", "Jamming Array"),
    (30, "Dantopia", "Insomniac Museum"),
];

/// Up Your Arsenal's planets and places by level number. The Starship Phoenix (3, 6) is in "Outer
/// Space" to the game, which names no planet, so the ship stands alone.
const RAC3: &[(u32, &str, &str)] = &[
    (1, "Veldin", "Kyzil Plateau"),
    (2, "Florana", "Nabla Forest"),
    (3, "Starship Phoenix", ""),
    (4, "Marcadia", "Capital City"),
    (5, "Daxx", "Research Facility"),
    (6, "Starship Phoenix", ""),
    (7, "Station Q9", "Annihilation Nation"),
    (8, "Aquatos", "Deep Sea Hideout"),
    (9, "Tyhrranosis", "Korgon Base"),
    (10, "Zeldrin Starport", "Joraal Nebula"),
    (11, "The Zygan System", "Obani Gemini"),
    (12, "Rilgar", "Blackwater City"),
    (13, "Holostar Studios", "Lot 42"),
    (14, "Koros", "Nefarious BFG"),
    (16, "Kerwan", "Metropolis"),
    (17, "Zeldrin", "Crash Site"),
    (18, "Aridia", "Outpost X12"),
    (19, "Thran Asteroid Belt", "Qwark's Hideout"),
    (20, "Mylon", "Launch Site"),
    (21, "The Zygan System", "Obani Draco"),
    (22, "Mylon", "Command Center"),
    (23, "Holostar Studios", "Lot 43"),
    (24, "Burbank", "Insomniac Museum"),
    (26, "Kerwan", "Metropolis Battle"),
    (27, "Aquatos", "Deep Sea Hideout"),
    (28, "Aquatos", "Sewers"),
    (29, "Tyhrranosis", "Island Battle"),
];

/// Up Your Arsenal's Qwark levels: 30 and 36 (the unnamed one and the special edition) have no
/// title in the game's table.
const RAC3_VID_COMICS: &[(u32, Option<&str>)] = &[
    (30, None),
    (31, Some("Booty is in the Eye of the Beholder")),
    (32, Some("Deja Q All Over Again")),
    (33, Some("Arriba Amoeba!")),
    (34, Some("Shadow of the Robot")),
    (35, Some("The Shaming of the Q")),
    (36, None),
];

/// The maps of Up Your Arsenal's multiplayer from level 40 on, as its staging screen names them; the
/// split-screen copies follow from level 50 in the same order.
const RAC3_MAPS: [&str; 10] = [
    "Bakisi Isles",
    "Hoven Gorge",
    "Outpost X12",
    "Korgon Outpost",
    "Metropolis",
    "Blackwater City",
    "Command Center",
    "Blackwater Docks",
    "Aquatos Sewers",
    "Marcadia Palace",
];

/// The place of level `level` of `game` (`rac1`); none for a level or a game whose names are not
/// known.
pub fn place(game: &str, level: u32) -> Option<Place> {
    let planets = match game {
        "rac1" => {
            let level = usize::try_from(level).ok()?;
            return Some(Place::Planet {
                planet: RAC1_PLANETS.get(level)?,
                location: RAC1_LOCATIONS.get(level).copied(),
            });
        }
        "rac2" => RAC2,
        "rac3" => RAC3,
        _ => return None,
    };

    if let Some(&(_, planet, location)) = planets.iter().find(|(id, ..)| *id == level) {
        return Some(Place::Planet { planet, location: (!location.is_empty()).then_some(location) });
    }
    if game != "rac3" {
        return None;
    }
    RAC3_VID_COMICS.iter().find(|(id, _)| *id == level).map(|&(_, title)| Place::VidComic { title })
}

/// The name of the multiplayer map that is level `level` of Up Your Arsenal (40 to 55).
pub fn rac3_map(level: u32) -> Option<&'static str> {
    let map = usize::try_from(level.checked_sub(40)?).ok()?;
    // Split screen has the first six maps only.
    (map < 16).then(|| RAC3_MAPS[map % RAC3_MAPS.len()])
}

#[cfg(test)]
mod tests {
    use super::*;

    fn doing(game: &str, level: u32) -> Option<String> {
        place(game, level).map(|place| place.doing())
    }

    #[test]
    fn names_the_planet_and_the_place_on_it() {
        assert_eq!(doing("rac1", 3).as_deref(), Some("Exploring Kerwan · Metropolis"));
        assert_eq!(doing("rac2", 2).as_deref(), Some("Exploring Maktar Nebula · Maktar Resort"));
        assert_eq!(doing("rac3", 9).as_deref(), Some("Exploring Tyhrranosis · Korgon Base"));
        // A place the game gives no second name.
        assert_eq!(doing("rac2", 25).as_deref(), Some("Exploring Wupash Nebula"));
        assert_eq!(doing("rac3", 3).as_deref(), Some("Exploring Starship Phoenix"));
    }

    #[test]
    fn names_the_vid_comics() {
        assert_eq!(doing("rac3", 33).as_deref(), Some("Qwark Vid-Comic · Arriba Amoeba!"));
        assert_eq!(doing("rac3", 36).as_deref(), Some("Playing a Qwark Vid-Comic"));
    }

    /// Every level the launcher's other lists know (the saves') has a place here too.
    #[test]
    fn every_story_level_has_a_place() {
        for level in 0..RAC1_PLANETS.len() as u32 {
            assert!(place("rac1", level).is_some(), "rac1 level {level}");
        }
        for (level, name) in crate::saves::RAC2_PLANETS {
            assert!(place("rac2", *level).is_some(), "rac2 level {level}, {name}");
        }
        for (level, name) in crate::saves::RAC3_PLANETS {
            assert!(place("rac3", *level).is_some(), "rac3 level {level}, {name}");
        }
    }

    #[test]
    fn an_unknown_level_has_no_place() {
        assert_eq!(place("rac1", 19), None);
        assert_eq!(place("rac2", 27), None);
        // The numbers the game's table has no texts for.
        assert_eq!(place("rac3", 15), None);
        assert_eq!(place("rac3", 25), None);
        assert_eq!(place("rac4", 1), None);
    }

    #[test]
    fn names_the_multiplayer_maps() {
        assert_eq!(rac3_map(40), Some("Bakisi Isles"));
        assert_eq!(rac3_map(49), Some("Marcadia Palace"));
        // Split screen's copies, from level 50.
        assert_eq!(rac3_map(51), Some("Hoven Gorge"));
        assert_eq!(rac3_map(39), None);
        assert_eq!(rac3_map(56), None);
    }
}

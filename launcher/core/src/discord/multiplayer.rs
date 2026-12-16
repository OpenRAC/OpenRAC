//! What the player does in a game's multiplayer, as the game logs it and the presence shows it.
//!
//! The game says it on one line, once per change (port/game/common/program/vsync.cpp; the words are
//! port/game/rac3-pal/host/mp_presence.c's):
//!
//! ```text
//! [info] presence multiplayer stage=match map=41 mode=ctf players=3 max=8
//! [info] presence none
//! ```
//!
//! Only `stage` is always there. A word, a stage or a value this launcher does not know is passed
//! over, so a newer game's line still shows what can be read of it. The line holds no name, room
//! code or address, and none is shown.

use super::places::rac3_map;

/// How far the player is in the multiplayer.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Stage {
    /// The multiplayer menus, or a stage this launcher does not know.
    Menus,
    /// Online, outside a room.
    Lobby,
    /// On the page that makes an online game.
    Creating,
    /// On the page that makes a game on this PC.
    CreatingLocal,
    /// In a room, before its START.
    Staging,
    /// START pressed: the countdown to the map.
    Starting,
    /// In a match, online.
    Match,
    /// In a match on this PC, its players side by side.
    LocalMatch,
    /// The scoreboard after a match.
    Results,
}

/// The player's multiplayer, as the game's last line said it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Multiplayer {
    pub stage: Stage,
    /// The mode's name.
    pub mode: Option<&'static str>,
    /// The map's name.
    pub map: Option<&'static str>,
    /// The players in the room or the match, and the most it takes.
    pub players: Option<u32>,
    pub max: Option<u32>,
}

/// The number Up Your Arsenal's multiplayer menus have as a level; its maps follow.
const RAC3_MENUS: u32 = 39;
/// The first of the maps' split-screen copies.
const RAC3_SPLIT_SCREEN: u32 = 50;

impl Multiplayer {
    /// The multiplayer at `stage`, with nothing else known.
    fn at(stage: Stage) -> Self {
        Self { stage, mode: None, map: None, players: None, max: None }
    }

    /// The multiplayer that level `level` of `game` is, for a game that logs its levels and no more;
    /// none for a story level.
    pub fn from_level(game: &str, level: u32) -> Option<Self> {
        if game != "rac3" || level < RAC3_MENUS {
            return None;
        }
        let stage = match level {
            RAC3_MENUS => Stage::Menus,
            RAC3_SPLIT_SCREEN.. => Stage::LocalMatch,
            _ => Stage::Match,
        };
        Some(Self { map: rac3_map(level), ..Self::at(stage) })
    }

    /// The multiplayer the words after "presence multiplayer" give.
    fn from_words(words: &str) -> Self {
        let mut read = Self::at(Stage::Menus);

        for (key, value) in words.split_whitespace().filter_map(|word| word.split_once('=')) {
            match key {
                "stage" => read.stage = stage(value),
                "mode" => read.mode = mode(value),
                "map" => read.map = value.parse().ok().and_then(rac3_map),
                "players" => read.players = value.parse().ok().filter(|n| *n > 0),
                "max" => read.max = value.parse().ok(),
                _ => {}
            }
        }
        read
    }

    /// Whether `self` goes on with what `before` showed: the same stage of the same game, so the
    /// elapsed time goes on too. The players may come and go.
    pub fn goes_on(&self, before: &Self) -> bool {
        self.stage == before.stage && self.mode == before.mode && self.map == before.map
    }

    /// The first line: the game played ("Siege · Bakisi Isles"), or "Multiplayer" before there is one.
    pub fn details(&self) -> String {
        match (self.mode, self.map) {
            (Some(mode), Some(map)) => format!("{mode} · {map}"),
            (Some(name), None) | (None, Some(name)) => name.into(),
            (None, None) => "Multiplayer".into(),
        }
    }

    /// The second line, after which Discord writes the party's size ("In staging (3 of 8)"). The
    /// players are in the words when the room's size is not known.
    pub fn state(&self) -> String {
        let doing = match self.stage {
            Stage::Menus => "In the menus",
            Stage::Lobby => "In the online lobby",
            Stage::Creating => "Creating a game",
            Stage::CreatingLocal => "Setting up a local game",
            Stage::Staging => "In staging",
            Stage::Starting => "Match starting",
            Stage::Match => "In a match",
            Stage::LocalMatch => "In a local match",
            Stage::Results => "Viewing the results",
        };
        match self.players {
            Some(1) if self.party().is_none() => format!("{doing} · 1 player"),
            Some(players) if self.party().is_none() => format!("{doing} · {players} players"),
            _ => doing.into(),
        }
    }

    /// The players and the most there can be, when both are known and fit.
    pub fn party(&self) -> Option<[u32; 2]> {
        let (players, max) = (self.players?, self.max?);
        (players <= max).then_some([players, max])
    }
}

/// The stage the game calls `word`.
fn stage(word: &str) -> Stage {
    match word {
        "lobby" => Stage::Lobby,
        "creating" => Stage::Creating,
        "creating-local" => Stage::CreatingLocal,
        "staging" => Stage::Staging,
        "starting" => Stage::Starting,
        "match" => Stage::Match,
        "local-match" => Stage::LocalMatch,
        "results" => Stage::Results,
        _ => Stage::Menus,
    }
}

/// The name of the mode the game calls `word`, as its staging screen writes it.
fn mode(word: &str) -> Option<&'static str> {
    match word {
        "siege" => Some("Siege"),
        "ctf" => Some("Capture the Flag"),
        "deathmatch" => Some("Deathmatch"),
        "team-deathmatch" => Some("Team Deathmatch"),
        _ => None,
    }
}

/// What a log line says of the multiplayer: none for a line that says nothing of it, `Some(None)`
/// for the one that says the player left it.
pub fn from_log(line: &str) -> Option<Option<Multiplayer>> {
    let (_, said) = line.split_once("] presence ")?;

    match said.trim().split_once(' ') {
        Some(("multiplayer", words)) => Some(Some(Multiplayer::from_words(words))),
        None if said.trim() == "none" => Some(None),
        // Another kind of presence, from a newer game.
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The two lines shown for the words the game says.
    fn lines(words: &str) -> (String, String) {
        let read = from_log(&format!("[info] presence multiplayer {words}")).unwrap().unwrap();
        (read.details(), read.state())
    }

    #[test]
    fn each_stage_has_its_lines() {
        let before = |state: &str| ("Multiplayer".to_string(), state.to_string());
        assert_eq!(lines("stage=menus"), before("In the menus"));
        assert_eq!(lines("stage=lobby"), before("In the online lobby"));
        assert_eq!(lines("stage=creating"), before("Creating a game"));
        assert_eq!(lines("stage=creating-local"), before("Setting up a local game"));

        let game = |state: &str| ("Siege · Bakisi Isles".to_string(), state.to_string());
        let words = "map=40 mode=siege players=3 max=8";
        assert_eq!(lines(&format!("stage=staging {words}")), game("In staging"));
        assert_eq!(lines(&format!("stage=starting {words}")), game("Match starting"));
        assert_eq!(lines(&format!("stage=match {words}")), game("In a match"));
        assert_eq!(lines(&format!("stage=results {words}")), game("Viewing the results"));
    }

    #[test]
    fn what_is_missing_is_left_out() {
        assert_eq!(lines("stage=match mode=ctf").0, "Capture the Flag");
        assert_eq!(lines("stage=match map=44").0, "Metropolis");
        assert_eq!(lines("stage=match").0, "Multiplayer");
        // Values no name is known for, and a size the players do not fit in.
        assert_eq!(lines("stage=match map=99 mode=race players=x max=8"), ("Multiplayer".into(), "In a match".into()));
        assert_eq!(lines("stage=match players=5 max=4").1, "In a match · 5 players");
        assert_eq!(lines("stage=local-match players=1").1, "In a local match · 1 player");
        // A newer game's stage and words.
        assert_eq!(lines("stage=spectating score=3"), ("Multiplayer".into(), "In the menus".into()));
    }

    #[test]
    fn the_party_needs_both_numbers() {
        let party = |words: &str| from_log(&format!("[info] presence multiplayer {words}")).unwrap().unwrap().party();
        assert_eq!(party("stage=staging players=3 max=8"), Some([3, 8]));
        assert_eq!(party("stage=staging players=3"), None);
        assert_eq!(party("stage=staging max=8"), None);
        assert_eq!(party("stage=staging players=0 max=8"), None);
        assert_eq!(party("stage=staging players=9 max=8"), None);
    }

    #[test]
    fn reads_only_the_presence_lines() {
        assert_eq!(from_log("[info] presence none"), Some(None));
        assert_eq!(from_log("[info] presence racing lap=2"), None);
        assert_eq!(from_log("[info] rac3: online: a player joined the party"), None);
    }

    #[test]
    fn an_older_games_levels_give_the_map() {
        let read = |level| Multiplayer::from_level("rac3", level).map(|m| (m.details(), m.state()));
        assert_eq!(read(39), Some(("Multiplayer".into(), "In the menus".into())));
        assert_eq!(read(43), Some(("Korgon Outpost".into(), "In a match".into())));
        assert_eq!(read(52), Some(("Outpost X12".into(), "In a local match".into())));
        assert_eq!(read(29), None);
        assert_eq!(Multiplayer::from_level("rac2", 40), None);
    }
}

//! One session for the launcher's page and the game it started.
//!
//! The game reads the launcher's copy of the friends list on its own thread, so a reading must
//! never wait for the hub. What changes the copy takes turns; a renewal works on a copy of its
//! own and puts the finished result in the session.
use super::{Device, Hub, Request, Result, Session, View};
use std::sync::{Arc, Mutex, Weak};
use std::time::{Duration, Instant};

/// How old the copy may get before a game's reading renews it from the hub. The game reads every
/// ten seconds in its online screens, and twice a minute in play.
const RENEW: Duration = Duration::from_secs(8);

#[derive(Default)]
pub(crate) struct Shared {
    /// Held by whoever changes the copy. It says when a game last had it renewed.
    turn: Mutex<Option<Instant>>,
    session: Mutex<Session>,
}

/// What only reads the copy, or asks the hub about something else.
fn reads(command: &str) -> bool {
    matches!(
        command.split(' ').next().unwrap_or_default(),
        "social2"
            | "met2"
            | "activity2"
            | "index2"
            | "rank2"
            | "buddies"
            | "blockKeys"
            | "ignored"
            | "clanSent"
            | "bulletin"
            | "clanName"
            | "clanId"
            | "clanInbox"
            | "clanInfo"
            | "challenges"
            | "members"
            | "invited"
            | "invitation"
            | "lookup"
    )
}

impl Shared {
    /// The launcher's own page: it waits for the hub.
    pub(crate) fn run(&self, hub: &Hub<'_>, d: &Device, file: &std::path::Path, request: &Request) -> Result<View> {
        const POISONED: &str = "Restart the launcher.";
        let _turn = self.turn.lock().map_err(|_| POISONED)?;
        self.session.lock().map_err(|_| POISONED)?.run(hub, d, file, request)
    }

    /// Answers the game. None refuses the request without a reason.
    pub(crate) fn game(self: &Arc<Self>, device: &Weak<Device>, command: &str) -> Option<String> {
        let d = device.upgrade()?;
        let turn = if reads(command) { None } else { Some(self.turn.lock().ok()?) };
        let response = self.session.lock().ok()?.game(&d, command).unwrap_or_else(|_| "refused".into());
        drop(turn);
        if command == "social2 0 0" && self.stale() {
            let (shared, device) = (self.clone(), device.clone());
            std::thread::spawn(move || {
                if let Some(d) = device.upgrade() {
                    shared.renew(&d);
                }
            });
        }
        Some(response)
    }

    pub(crate) fn visible(&self) -> bool {
        self.session.lock().is_ok_and(|session| session.visible())
    }

    /// Whether it is time for a renewal and nobody is changing the copy already.
    fn stale(&self) -> bool {
        self.turn.try_lock().is_ok_and(|turn| turn.is_none_or(|at| at.elapsed() >= RENEW))
            && self.session.lock().is_ok_and(|session| {
                // Without a file the launcher has not asked for this player yet.
                !session.file.as_os_str().is_empty() && session.age().is_none_or(|age| age >= RENEW)
            })
    }

    /// Renews the copy from the hub. A failure leaves it as it is, for the next reading to try.
    fn renew(&self, d: &Device) {
        let Ok(mut turn) = self.turn.try_lock() else { return };
        if turn.is_some_and(|at| at.elapsed() < RENEW) {
            return;
        }
        let Ok(mut copy) = self.session.lock().map(|session| session.fork()) else { return };
        let Ok((host, port)) = crate::multiplayer::endpoint(&copy.address) else { return };
        *turn = Some(Instant::now());
        let (file, named) = (copy.file.clone(), !copy.names.is_empty());
        if copy.run(&Hub { host: &host, port }, d, &file, &Request::poll()).is_err() {
            return;
        }
        if let Ok(mut session) = self.session.lock() {
            if named && copy.names.is_empty() {
                session.names.clear();
            }
            session.adopt(copy);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::player::hub::with_peer;
    use crate::social::{profile, Roster, FOLLOW};

    /// A session whose copy was read from the hub `age` seconds ago.
    fn shared(age: u64) -> Arc<Shared> {
        let session = Session {
            address: "hub:7177".into(),
            file: "player.key".into(),
            view: Some(View { name: "Nick".into(), ..Default::default() }),
            roster: Some(Roster::default()),
            last: Instant::now().checked_sub(Duration::from_secs(age)).map(|at| (at, 100)),
            ..Default::default()
        };
        Arc::new(Shared { session: Mutex::new(session), ..Default::default() })
    }

    /// The hub's answers to a new player, with a clan invitation and four game invitations in the inbox.
    fn hub(d: &Device) -> impl FnMut(&str) -> Result<String> {
        let root = d.root.clone();
        move |request: &str| {
            if request == format!("home:lookup:{root}") {
                return Ok(serde_json::json!({"root":root,"name":"Nick","id":3,"version":1,"revision":0,"policy":0,
                    "candidate":"","ready":0,"blocked":0,"recovered":0,"backup":"","hub":"04".repeat(32),"now":100,
                    "profile":"","features":0})
                .to_string());
            }
            let (op, version, _) = profile::verify(request.strip_prefix("home:").unwrap(), &root)?;
            let mut roster = serde_json::to_value(Roster::default()).unwrap();
            roster["revision"] = if op == "poll" || op == "read" { 0.into() } else { version.into() };
            roster["inbox"] = serde_json::json!([{"from":{"root":"02".repeat(32),"name":"Sam","id":9,"since":0,
                "online":true},"id":"ab".repeat(32),"kind":"clanInvite","text":"Rangers","expires":700},
                join("cd", "Game.example.org abc234", 700), join("ef", "[0::1]:7780", 700),
                join("12", "game.example.org ABC234", 100), join("34", "game.example.org ABC10", 700)]);
            Ok(roster.to_string())
        }
    }

    /// A friend's game invitation in the inbox.
    fn join(id: &str, place: &str, expires: u64) -> serde_json::Value {
        serde_json::json!({"from":{"root":"02".repeat(32),"name":"Sam","id":9,"since":0,"online":true},
            "id":id.repeat(32),"kind":"join","text":hex::encode(place),"expires":expires})
    }

    #[test]
    fn the_game_gets_each_opening_once_and_where_it_leads() {
        let dir = tempfile::tempdir().unwrap();
        let d = Arc::new(Device::new("01".repeat(32)).unwrap());
        let shared = Arc::new(Shared::default());
        // The hub above answers as to a new player, so each request starts from an empty folder.
        let folders = std::cell::Cell::new(0);
        let file = || {
            folders.set(folders.get() + 1);
            let folder = dir.path().join(folders.get().to_string());
            std::fs::create_dir(&folder).unwrap();
            folder.join("player.key")
        };
        with_peer(Box::new(hub(&d)), || {
            let run = |host: &str, action: &str, value: &str| {
                let mut request = Request::poll();
                request.action = action.into();
                request.value = value.into();
                shared.run(&Hub { host, port: 7177 }, &d, &file(), &request).map(drop)
            };
            let asks = |command: &str| shared.game(&Arc::downgrade(&d), command).unwrap();
            let target = || {
                let answer = asks("invitation");
                let (serial, place) = answer.strip_prefix("ok ").unwrap().split_once(' ').unwrap();
                (serial.parse::<u64>().unwrap(), place.to_owned())
            };
            run("hub", "poll", "").unwrap();
            assert_eq!(asks("invitation"), "ok ");

            run("hub", "open", &"cd".repeat(32)).unwrap();
            let (first, place) = target();
            assert_eq!(place, "game.example.org:7770 ABC234");
            run("hub", "open", &"cd".repeat(32)).unwrap();
            assert_eq!(target(), (first + 1, place), "the same invitation again is another opening");
            run("hub", "open", &"ef".repeat(32)).unwrap();
            assert_eq!(target(), (first + 2, "[::1]:7780".into()));
            run("hub", "choose", "My-Server.example.org").unwrap();
            let chosen = (first + 3, "my-server.example.org:7770".to_owned());
            assert_eq!(target(), chosen);

            // An expired, unknown, misspelt or other kind of note leads nowhere.
            for (action, value) in [
                ("open", "12".repeat(32)),
                ("open", "56".repeat(32)),
                ("open", "34".repeat(32)),
                ("open", "ab".repeat(32)),
                ("choose", "two words".into()),
            ] {
                assert!(run("hub", action, &value).is_err(), "{action} {value}");
            }
            assert_eq!(target(), chosen);
            shared.session.lock().unwrap().file = file();
            let before = shared.session.lock().unwrap().last;
            shared.renew(&d);
            assert_ne!(shared.session.lock().unwrap().last, before);
            assert_eq!(target(), chosen, "a renewal keeps it");
            run("other-hub", "poll", "").unwrap();
            assert_eq!(target(), chosen, "so does another hub");
            for bad in ["invitation 1", "invitation ", "invitation 686f7374"] {
                assert_eq!(asks(bad), "refused", "{bad}");
            }
            let old = Instant::now().checked_sub(FOLLOW + Duration::from_secs(1)).unwrap();
            shared.session.lock().unwrap().pending.as_mut().unwrap().at = old;
            assert_eq!(asks("invitation"), "ok ");
            run("other-hub", "choose", "::1").unwrap();
            assert_eq!(target(), (first + 4, "[::1]:7770".into()));
        });
    }

    #[test]
    fn an_old_copy_is_renewed_and_a_young_one_kept() {
        let dir = tempfile::tempdir().unwrap();
        let d = Device::new("01".repeat(32)).unwrap();
        let old = shared(9);
        old.session.lock().unwrap().file = dir.path().join("player.key");
        assert!(old.stale());
        assert!(!shared(1).stale());
        assert_eq!(old.session.lock().unwrap().game(&d, "clanInbox").unwrap(), "ok ");
        with_peer(Box::new(hub(&d)), || old.renew(&d));
        assert!(old.session.lock().unwrap().game(&d, "clanInbox").unwrap().ends_with(&hex::encode("Rangers")));
        assert!(!old.stale());
    }

    #[test]
    fn a_renewal_that_fails_leaves_the_copy_and_waits() {
        let d = Device::new("01".repeat(32)).unwrap();
        let old = shared(9);
        with_peer(Box::new(|_| Err("The hub is offline.".into())), || old.renew(&d));
        assert!(old.session.lock().unwrap().roster.is_some());
        assert!(!old.stale(), "the next attempt waits its time");
    }

    #[test]
    fn a_hub_that_was_down_at_the_start_is_asked_again() {
        let dir = tempfile::tempdir().unwrap();
        let (d, file) = (Device::new("01".repeat(32)).unwrap(), dir.path().join("player.key"));
        let shared = Shared::default();
        assert!(!shared.stale(), "the launcher has not asked yet");
        let first = Hub { host: "hub", port: 7177 };
        with_peer(Box::new(|_| Err("The hub is offline.".into())), || {
            assert!(shared.run(&first, &d, &file, &Request::poll()).is_err());
        });
        assert!(shared.stale());
        with_peer(Box::new(hub(&d)), || shared.renew(&d));
        assert!(shared.session.lock().unwrap().roster.is_some());
    }

    #[test]
    fn a_game_reads_while_the_copy_is_being_changed() {
        let d = Arc::new(Device::new("ab".repeat(32)).unwrap());
        let shared = shared(9);
        let _changing = shared.turn.lock().unwrap();
        let answer = shared.game(&Arc::downgrade(&d), "buddies").unwrap();
        assert_eq!(answer, "ok ");
        assert!(!reads("change2 invite 426f62 0") && !reads("disband 3") && reads("social2 0 0"));
    }
}

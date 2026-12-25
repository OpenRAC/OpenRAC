//! A frozen snapshot travels in numbered hex pages. A failed page never
//! replaces a complete snapshot in the game.
use super::{friends::Person, invitation, Device, Hub, Request, Result, Session, View, INVALID};
use crate::player::key_bytes;
use std::time::Instant;

const PAGE: usize = 3800;

#[derive(Default)]
struct Writer(Vec<u8>);

impl Writer {
    fn byte(&mut self, n: u8) {
        self.0.push(n);
    }
    fn count(&mut self, n: usize, max: usize) -> Result<()> {
        if n > max {
            return Err(INVALID.into());
        }
        self.byte(n as u8);
        Ok(())
    }
    fn number(&mut self, n: u32) {
        self.0.extend(n.to_le_bytes());
    }
    fn time(&mut self, n: u64) {
        self.0.extend(n.to_le_bytes());
    }
    fn key(&mut self, key: &str) -> Result<()> {
        self.0.extend(key_bytes(key)?);
        Ok(())
    }
    fn text(&mut self, text: &str, max: usize) -> Result<()> {
        if text.len() > max || !text.bytes().all(|b| (32..=126).contains(&b)) {
            return Err(INVALID.into());
        }
        self.0.extend((text.len() as u16).to_le_bytes());
        self.0.extend(text.as_bytes());
        Ok(())
    }
    fn person(&mut self, p: &Person) -> Result<()> {
        self.key(&p.root)?;
        self.text(&p.name, 16)?;
        self.number(p.id);
        Ok(())
    }
    fn people(&mut self, people: &[Person], limit: usize) -> Result<()> {
        self.count(people.len(), limit)?;
        for p in people {
            self.person(p)?;
        }
        Ok(())
    }
    fn servers(&mut self, entries: &[String]) -> Result<()> {
        self.count(entries.len(), 32)?;
        for item in entries {
            self.text(item, 260)?;
        }
        Ok(())
    }
}

fn snapshot(view: &View, d: &Device, elapsed: u64) -> Result<Vec<String>> {
    let mut w = Writer::default();
    let r = &view.roster;
    let now = view.now.saturating_add(elapsed);
    w.byte(2);
    w.key(&view.root)?;
    w.text(&view.name, 16)?;
    w.byte(u8::from(!r.visible));
    w.byte(u8::from(view.backup));
    w.byte(u8::from(view.locked));
    w.count(r.trusted.len(), 5)?;
    for n in [view.ready, view.blocked, view.recovered, now] {
        w.time(n);
    }
    w.count(view.devices.len(), 16)?;
    for key in &view.devices {
        key_bytes(key)?;
        w.text(&key[..12], 12)?;
        w.byte(u8::from(key == &d.id()));
    }
    w.count(r.friends.len(), 32)?;
    for f in &r.friends {
        w.person(f)?;
        let activity = f.activity.as_ref();
        let seen = activity.map_or(0, |a| a.seen);
        let online = f.online && elapsed < 120 && (activity.is_none() || now.saturating_sub(seen) < 120);
        let live = activity.filter(|_| online);
        w.time(seen);
        w.byte(u8::from(f.verified));
        w.byte(u8::from(online));
        w.text(live.map_or(if online { "Online" } else { "Offline" }, |a| &a.text), 40)?;
        w.text(live.map_or("", |a| &a.server), 260)?;
        w.byte(u8::from(live.is_some_and(|a| a.joinable)));
        w.byte(live.map_or(0, |a| (a.platform + 1) as u8));
        w.byte(live.map_or(0, |a| (a.input + 1) as u8));
        w.text(live.map_or("", |a| &a.label), 16)?;
    }
    w.people(&r.outgoing, 16)?;
    w.people(&r.blocks, 64)?;
    let notes = r.inbox.iter().filter(|m| m.expires > now).collect::<Vec<_>>();
    w.count(notes.len(), 16)?;
    for note in notes {
        w.person(&note.from)?;
        w.key(&note.id)?;
        w.time(note.expires);
        let kind = match note.kind.as_str() {
            "invite" => 1,
            "join" => 2,
            "clanInvite" => 3,
            _ => return Err(INVALID.into()),
        };
        w.byte(kind);
        if kind == 2 {
            let (address, room) = invitation(&note.text).ok_or(INVALID)?;
            w.text(&crate::multiplayer::normalize(&address)?, 260)?;
            w.text(&room.unwrap_or_default(), 6)?;
        } else {
            w.text(&note.text, 16)?;
            w.text("", 6)?;
        }
    }
    w.byte(u8::from(r.clan.is_some()));
    if let Some(c) = &r.clan {
        w.text(&c.name, 16)?;
        w.text(&c.tag, 5)?;
        w.text(&c.message, 199)?;
        w.number(c.message_id);
        w.key(&c.leader)?;
        w.people(&c.members, 16)?;
        w.people(&c.invited, 16)?;
    }
    w.count(view.players.len(), 32)?;
    for p in &view.players {
        w.key(&p.root)?;
        w.text(&p.name, 32)?;
        w.text(&p.map, 32)?;
        w.time(p.played);
        w.number(p.games);
        w.number(p.wins);
    }
    w.servers(&view.favourites)?;
    w.servers(&view.recent)?;
    w.count(view.voices.len(), 64)?;
    for v in &view.voices {
        w.key(&v.root)?;
        w.byte(v.volume);
        w.byte(u8::from(v.muted));
    }
    if w.0.len() > 65536 {
        return Err(INVALID.into());
    }
    Ok(w.0.chunks(PAGE).map(hex::encode).collect())
}

fn field(text: &str) -> Result<String> {
    if text == "0" {
        return Ok(String::new());
    }
    let bytes = hex::decode(text).map_err(|_| INVALID)?;
    if bytes.len() > 590 || !bytes.iter().all(|b| (32..=126).contains(b)) {
        return Err(INVALID.into());
    }
    String::from_utf8(bytes).map_err(|_| INVALID.into())
}

// Validate the card before it can replace a queued status or reach a signed poll.
fn pulse(value: &str) -> Result<String> {
    let fields = value.split(' ').collect::<Vec<_>>();
    let [text, server, joinable, platform, input, label] = fields.as_slice() else {
        return Err(INVALID.into());
    };
    let code = |s: &str| match s.as_bytes() {
        [n @ b'0'..=b'6'] => Ok((*n - b'0') as i8 - 1),
        _ => Err(INVALID),
    };
    let server = field(server)?;
    let card = super::details::Activity {
        text: field(text)?,
        server: if server.is_empty() { server } else { crate::multiplayer::normalize(&server)? },
        joinable: match *joinable {
            "1" => true,
            "0" => false,
            _ => return Err(INVALID.into()),
        },
        platform: code(platform)?,
        input: code(input)?,
        label: field(label)?,
        seen: 0,
    };
    card.validate()?;
    Ok(format!(
        "{},{},{},{},{},{}",
        hex::encode(card.text),
        hex::encode(card.server),
        joinable,
        card.platform,
        card.input,
        hex::encode(card.label)
    ))
}

fn change(value: &str, device: &Device) -> Result<Request> {
    let args = value.split(' ').collect::<Vec<_>>();
    let [op, left, right] = args.as_slice() else {
        return Err(INVALID.into());
    };
    let mut request = Request {
        action: op.to_string(),
        value: field(left)?,
        extra: field(right)?,
        password: String::new(),
        passphrase: String::new(),
    };
    match *op {
        "invite" | "accept" | "dismiss" | "revoke" | "block" | "unblock" | "visible" | "clan" | "clanInvite"
        | "withdraw" | "kick" | "leader" | "disband" | "notice" | "join" | "open" | "favourite" | "recent"
        | "forget" | "forgetRecent" | "voice" | "forgetPlayer" | "refresh" => {}
        "leave" => {
            request.action = "kick".into();
            request.value = device.root.clone();
        }
        _ => return Err(INVALID.into()),
    }
    Ok(request)
}

impl Session {
    pub(super) fn bridge(&mut self, d: &Device, hub: &Hub<'_>, op: &str, value: &str) -> Result<String> {
        match op {
            "met2" => {
                let mut pairs = Vec::new();
                for row in value.split(' ') {
                    let (key, label) = row.split_at_checked(64).ok_or(INVALID)?;
                    key_bytes(key)?;
                    let name = field(label)?;
                    if name.is_empty() || name.len() > 32 || pairs.len() >= 16 {
                        return Err(INVALID.into());
                    }
                    pairs.push((key.to_owned(), name));
                }
                for (key, name) in pairs {
                    // A server that lost the name directory must not hide a name already known.
                    if self.names.contains_key(&key) && super::history::real_name(&name, &key).is_none() {
                        continue;
                    }
                    if self.names.len() >= 128 && !self.names.contains_key(&key) {
                        self.names.pop_first();
                    }
                    self.names.insert(key, name);
                }
                Ok(String::new())
            }
            "activity2" => {
                self.activity = Some((Instant::now(), pulse(value)?));
                Ok(String::new())
            }
            "change2" => {
                let request = change(value, d)?;
                self.run(hub, d, &self.file.clone(), &request)?;
                Ok(String::new())
            }
            "social2" => {
                let (generation, index) = value.split_once(' ').ok_or(INVALID)?;
                let generation = generation.parse::<u32>().map_err(|_| INVALID)?;
                let index = index.parse::<usize>().map_err(|_| INVALID)?;
                if generation == 0 && index == 0 {
                    let mut view = self.view.clone().ok_or(INVALID)?;
                    view.roster = self.roster.clone().ok_or(INVALID)?;
                    self.pages = snapshot(&view, d, self.last.ok_or(INVALID)?.0.elapsed().as_secs())?;
                    self.generation = self.generation.wrapping_add(1).max(1);
                } else if generation != self.generation {
                    return Err(INVALID.into());
                }
                let page = self.pages.get(index).ok_or(INVALID)?;
                Ok(format!("{} {} {page}", self.generation, self.pages.len()))
            }
            _ => Err(INVALID.into()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn game_card_fields_match_the_hub_and_hide_both_enums() {
        assert_eq!(pulse("4c6f626279 683a31 1 3 6 0").unwrap(), "4c6f626279,683a31,1,2,5,");
        assert_eq!(pulse("4c6f626279 0 0 0 0 0").unwrap(), "4c6f626279,,0,-1,-1,");
        let host = ["a".repeat(63), "b".repeat(63), "c".repeat(63), "d".repeat(61)].join(".");
        let full = format!("{} {} 1 5 6 {}", "41".repeat(40), hex::encode(format!("{host}:80")), "42".repeat(16));
        assert!(pulse(&full).is_ok());
        for bad in [
            "00 0 0 0 0 0",
            "41 0 1 0 0 0",
            "41 0 0 0 1 0",
            "41 0 0 6 1 0",
            "41 0 0 5 1 0",
            "41 0 0 0 0 42",
            "41 0 0 1 7 0",
            "41 0 0 1 1 0 0",
        ] {
            assert!(pulse(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn snapshot_pages_are_frozen_and_game_cannot_ask_for_secrets() {
        let d = Device::new("ab".repeat(32)).unwrap();
        let view = View {
            root: d.root.clone(),
            name: "Nick".into(),
            output: "private".into(),
            devices: vec![d.id()],
            favourites: vec!["x".repeat(255); 32],
            ..Default::default()
        };
        let mut s = Session {
            address: "hub:7177".into(),
            view: Some(view),
            roster: Some(Default::default()),
            last: Some((Instant::now(), 10)),
            ..Default::default()
        };
        let key = "12".repeat(32);
        assert!(s.game(&d, &format!("met2 {key}4e69636b")).is_ok());
        assert_eq!(s.names.get(&key).unwrap(), "Nick");
        assert!(s.game(&d, &format!("met2 {key}00")).is_err());
        let first = s.game(&d, "social2 0 0").unwrap();
        assert!(first.starts_with("ok 1 3 02abab"));
        assert!(!first.contains(&hex::encode("private")));
        assert!(s.game(&d, "social2 1 2").is_ok());
        assert!(s.game(&d, "social2 1 3").is_err());
        s.game(&d, "social2 0 0").unwrap();
        assert!(s.game(&d, "social2 1 1").is_err());
        for bad in ["export 0 0", "backup 0 0", "delete 0 0", "invite 0a 0", "block zz 0", "profile 0 0"] {
            assert!(change(bad, &d).is_err());
        }
        assert_eq!(change("invite 426f62 0", &d).unwrap().value, "Bob");
    }
}

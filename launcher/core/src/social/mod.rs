//! The launcher is the only social writer. WebView actions and the inherited game
//! pipe share a versioned roster. Neither interface offers raw signing or raw TLS.
mod backup;
mod bridge;
mod details;
mod friends;
mod history;
mod homes;
mod indexer;
mod presence;
mod profile;
mod relocation;
mod shared;

use std::path::Path;
use std::time::{Duration, Instant};

use serde::{de::DeserializeOwned, Deserialize, Serialize};
use zeroize::Zeroize;

use crate::player::{hub::Hub, key_bytes, random, Device, Result};
use friends::{Person, PublicClan, Roster};
use homes::Local;
use profile::INVALID;

pub(crate) use backup::recover;
pub(crate) use relocation::features;
pub(crate) use shared::Shared;

pub(crate) fn account_id(hub: &Hub<'_>, root: &str) -> Result<u32> {
    Ok(lookup(hub, root)?.id)
}

impl Request {
    pub fn poll() -> Self {
        let mut request = Self::default();
        request.action = "poll".into();
        request
    }
}

pub(crate) fn authority(hub: &Hub<'_>, root: &str) -> Result<String> {
    Ok(lookup(hub, root)?.hub)
}

pub(crate) fn forget_local(file: &Path, device: &str) {
    let prefix = format!("player.social-{device}-");
    if let Some(dir) = file.parent().and_then(|p| p.read_dir().ok()) {
        for entry in dir.flatten() {
            if entry.file_name().to_string_lossy().strip_prefix(prefix.as_str()).is_some_and(|id| key_bytes(id).is_ok())
            {
                let _ = std::fs::remove_file(entry.path());
            }
        }
    }
}

#[derive(Default, Deserialize)]
pub struct Request {
    pub(crate) action: String,
    #[serde(default)]
    value: String,
    #[serde(default)]
    extra: String,
    #[serde(default)]
    password: String,
    #[serde(default)]
    pub(crate) passphrase: String,
}

impl Drop for Request {
    fn drop(&mut self) {
        self.value.zeroize();
        self.extra.zeroize();
        self.password.zeroize();
        self.passphrase.zeroize();
    }
}

#[derive(Clone, Default, Serialize)]
pub struct View {
    root: String,
    name: String,
    now: u64,
    pub ready: u64,
    pub blocked: u64,
    pub recovered: u64,
    backup: bool,
    locked: bool,
    homes: Vec<String>,
    favourites: Vec<String>,
    recent: Vec<String>,
    players: Vec<history::Played>,
    voices: Vec<history::Voice>,
    devices: Vec<String>,
    indexer: String,
    moved: bool,
    locations: std::collections::BTreeMap<String, String>,
    carried: Vec<String>,
    output: String,
    roster: Roster,
}

impl View {
    pub fn visible(&self) -> bool {
        self.roster.visible
    }
}

#[derive(Default, Deserialize)]
struct Info {
    root: String,
    name: String,
    id: u32,
    version: u64,
    revision: u64,
    policy: u64,
    candidate: String,
    ready: u64,
    blocked: u64,
    recovered: u64,
    backup: String,
    hub: String,
    now: u64,
    profile: String,
    #[serde(default)]
    features: u32,
}

fn decode<T: DeserializeOwned>(text: &str) -> Result<T> {
    serde_json::from_str(text).map_err(|_| INVALID.into())
}

fn lookup(hub: &Hub<'_>, query: &str) -> Result<Info> {
    if query.is_empty() || query.len() > 64 || !query.bytes().all(|b| (32..=126).contains(&b)) {
        return Err("Enter a player name or account key.".into());
    }
    let info: Info = decode(&hub.ask(&format!("home:lookup:{query}"), "")?)?;
    key_bytes(&info.root)?;
    key_bytes(&info.hub)?;
    if info.name.is_empty()
        || info.name.len() > 16
        || info.now > 999_999_999_999
        || (query.len() == 64 && info.root != query)
    {
        return Err(INVALID.into());
    }
    Ok(info)
}

fn write(hub: &Hub<'_>, d: &Device, op: &str, version: u64, value: &str) -> Result<Roster> {
    let record = profile::command(d, op, version, value)?;
    let roster: Roster = decode(&hub.ask(&format!("home:{record}"), "")?)?;
    if !matches!(op, "poll" | "read" | "pulse") && roster.revision != version {
        return Err(INVALID.into());
    }
    Ok(roster)
}

fn read(hub: &Hub<'_>, d: &Device, op: &str, time: u64) -> Result<Roster> {
    write(hub, d, op, time, &hex::encode(random::<16>()?))
}

#[derive(Default)]
struct Session {
    batch: presence::Batch,
    view: Option<View>,
    activity: Option<(Instant, String)>,
    names: std::collections::BTreeMap<String, String>,
    /// Players without a name the hub was already asked about ([`history::find_names`]).
    asked: std::collections::BTreeSet<String>,
    file: std::path::PathBuf,
    pages: Vec<String>,
    generation: u32,
    roster: Option<Roster>,
    address: String,
    last: Option<(Instant, u64)>,
    pending: Option<Target>,
}

/// The game server the player asked for last. The game reads it, shows the server's rules and goes
/// there.
struct Target {
    /// One more at each opening, so the game follows each once, the same invitation twice too.
    serial: u64,
    address: String,
    code: Option<String>,
    at: Instant,
}

/// How long the game may still follow a [`Target`]: as long as an invitation lasts.
const FOLLOW: Duration = Duration::from_secs(600);

impl Session {
    fn visible(&self) -> bool {
        self.roster.as_ref().is_some_and(|r| r.visible)
    }

    /// How long ago the hub's answer was read. None before the first one.
    fn age(&self) -> Option<Duration> {
        self.last.map(|(at, _)| at.elapsed())
    }

    /// A copy to renew from the hub while the game keeps reading this one.
    fn fork(&self) -> Self {
        Self {
            batch: self.batch.clone(),
            view: self.view.clone(),
            activity: self.activity.clone(),
            names: self.names.clone(),
            asked: self.asked.clone(),
            file: self.file.clone(),
            roster: self.roster.clone(),
            address: self.address.clone(),
            last: self.last,
            ..Self::default()
        }
    }

    /// Takes what a renewed copy got from the hub. What the game has said meanwhile stays.
    fn adopt(&mut self, renewed: Self) {
        self.batch = renewed.batch;
        self.asked = renewed.asked;
        self.view = renewed.view;
        self.roster = renewed.roster;
        self.last = renewed.last;
    }

    /// The first serial is the time, so one a launcher gave before it was started again is not
    /// given twice.
    fn follow(&mut self, address: String, code: Option<String>) {
        let serial = self.pending.as_ref().map_or_else(crate::index::now, |last| last.serial + 1);
        self.pending = Some(Target { serial, address, code, at: Instant::now() });
    }

    fn run(&mut self, hub: &Hub<'_>, d: &Device, file: &Path, req: &Request) -> Result<View> {
        let address = crate::multiplayer::address(hub.host, hub.port);
        if self.address != address {
            *self = Self { address: address.clone(), pending: self.pending.take(), ..Self::default() };
        }
        self.file = file.to_owned();
        let moved =
            if req.action == "move" { relocation::transfer(hub, d, file, &address, req)? } else { String::new() };
        let info = lookup(hub, &d.root)?;
        let path = homes::path(file, d, &info.hub);
        let mut local = Local::load(&path, d)?;
        let at = Instant::now();
        let action = req.action.as_str();
        let due = self.batch.due(at);
        let mut roster = if let Some((_, activity)) =
            self.activity.as_ref().filter(|(at, _)| due && info.features & 1 != 0 && at.elapsed().as_secs() < 90)
        {
            write(hub, d, "pulse", info.now, &format!("{},{}", hex::encode(random::<16>()?), activity))?
        } else {
            read(hub, d, if due { "poll" } else { "read" }, info.now)?
        };
        if info.revision != roster.revision
            || roster.revision < local.revision
            || roster.blob < local.blob
            || roster.revision >= 1_000_000_000_000_000_000
        {
            return Err(INVALID.into());
        }
        if due {
            self.batch.sent(at);
        }
        self.last = Some((at, info.now));
        let mut homes = vec![address.clone()];
        let mut publish = info.profile.is_empty();
        if !publish {
            let (revision, name, endpoints) = profile::read(&info.profile, &d.root, local.profile)?;
            local.profile = revision;
            homes = endpoints;
            publish = name != info.name;
        } else if local.profile > 0 {
            return Err(INVALID.into());
        }
        if action == "profile" {
            homes = profile::endpoints(&req.value)?;
            if homes.first() != Some(&address) {
                return Err("Keep your account hub as the first home.".into());
            }
            publish = true;
        }
        if publish {
            let value = format!("{};{}", hex::encode(&info.name), homes.join(","));
            roster = write(hub, d, "profile", roster.revision + 1, &value)?;
            local.profile = roster.revision;
        }

        let mut locked = false;
        let mut output = moved;
        if action == "import" {
            local.import(req.value.trim())?;
        }
        if action == "clear" {
            roster = write(hub, d, "clear", roster.revision + 1, "")?;
            local.reset(roster.blob)?;
            self.names.clear();
            history::clear(file, d, &mut local.lists, info.now)?;
        } else if roster.blob > local.blob || action == "import" && roster.blob != 0 {
            let blob = homes::fetch(hub, d, &info, &homes, &roster)?;
            let cleared = blob.is_clear();
            if let Err(error) = local.restore(&d.root, blob, roster.blob) {
                if matches!(
                    action,
                    "import" | "export" | "favourite" | "recent" | "forget" | "forgetRecent" | "voice" | "forgetPlayer"
                ) {
                    return Err(error);
                }
                locked = true;
            } else if cleared {
                self.names.clear();
                history::clear(file, d, &mut local.lists, info.now)?;
            }
        }
        let previous = local.lists.clone();
        let mut has_backup = !info.backup.is_empty();
        match action {
            "refresh" | "poll" | "profile" | "clear" | "import" | "move" | "discover" | "announce" => {}
            "choose" => self.follow(crate::multiplayer::normalize(&req.value)?, None),
            // A friend's game invitation. One without a room code leads to the server's lobby.
            "open" => {
                let note = roster
                    .inbox
                    .iter()
                    .find(|m| m.kind == "join" && m.id == req.value.trim() && m.expires > info.now)
                    .ok_or("This invitation has expired.")?;
                let (address, code) = invitation(&note.text).ok_or(INVALID)?;
                let code = code.map(|c| c.to_ascii_uppercase());
                if code.as_ref().is_some_and(|c| !friends::is_room_code(c)) {
                    return Err(INVALID.into());
                }
                self.follow(crate::multiplayer::normalize(&address)?, code);
            }
            "export" => output = local.export(),
            "approve" => output = backup::approve(hub, d, req.value.trim())?,
            "indexer" => {
                if req.value.trim().is_empty() {
                    local.indexer.clear();
                } else {
                    let address = crate::multiplayer::normalize(&req.value)?;
                    indexer::check(&address, d)?;
                    local.indexer = address;
                }
            }
            "replay" => {
                let target = if local.indexer.is_empty() { &address } else { &local.indexer };
                output = indexer::replay(target, d)?;
            }
            "voice" => local.lists.set_voice(&req.value, &req.extra)?,
            "forgetPlayer" => local.lists.players.retain(|p| p.root != req.value),
            "favourite" | "recent" | "forget" | "forgetRecent" => local.lists.update(action, &req.value)?,
            "backup" | "removeBackup" => {
                let value = if action == "backup" {
                    backup::create(&d.root, &info.name, &req.password)?
                } else {
                    String::new()
                };
                roster = write(hub, d, "backup", roster.revision + 1, &value)?;
                has_backup = !value.is_empty();
            }
            _ => {
                let value = friends::payload(hub, action, &req.value, &req.extra, info.now)?;
                roster = write(hub, d, action, roster.revision + 1, &value)?;
            }
        }
        let devices = details::enrich(hub, d, &info, &mut roster, &mut local)?;
        local.origin = info.hub.clone();
        local.homes = homes.clone();
        let locations = relocation::discover(d, &info, &mut local, &mut roster, due, req)?;
        let mut pending = Vec::new();
        if !locked {
            if action != "clear" {
                pending = history::merge(file, d, &mut local.lists, &roster, info.now, &self.names)?;
                history::find_names(hub, &mut local.lists, &mut self.asked);
            }
            local.lists.sync(&roster);
            // Save the random key first. A lost acknowledgement can then be
            // reconciled from the authenticated record on the next read.
            if action != "clear" && local.lists != previous {
                let ciphertext = local.encrypted(&d.root, roster.revision + 1)?;
                let updated = std::mem::replace(&mut local.lists, previous);
                local.save(&path, d)?;
                local.lists = updated;
                let reply = write(hub, d, "blob", roster.revision + 1, &ciphertext)?;
                roster.revision = reply.revision;
                roster.blob = reply.blob;
                roster.hash = reply.hash;
                local.blob = roster.blob;
            }
        }
        local.revision = roster.revision;
        local.save(&path, d)?;
        if !locked {
            local.save(&homes::path(file, d, &address), d)?;
        }
        self.roster = Some(roster.clone());
        for item in pending {
            let _ = std::fs::remove_file(item);
        }
        let view = View {
            moved: !local.route.is_empty(),
            carried: local.sources.keys().cloned().collect(),
            locations,
            indexer: local.indexer.clone(),
            devices,
            players: if locked { Vec::new() } else { local.lists.players.clone() },
            voices: if locked { Vec::new() } else { local.lists.voices.clone() },
            root: d.root.clone(),
            name: info.name,
            now: info.now,
            ready: info.ready,
            blocked: info.blocked,
            recovered: info.recovered,
            homes,
            backup: has_backup,
            locked,
            favourites: if locked { Vec::new() } else { local.lists.favourites.clone() },
            recent: if locked { Vec::new() } else { local.lists.recent.clone() },
            output,
            roster,
        };
        let mut safe = view.clone();
        safe.output.clear();
        self.view = Some(safe);
        Ok(view)
    }

    /// Read only the game's public columns. On a mutation the game supplies
    /// a numeric account, never a signed payload or a recovery operation.
    fn game(&mut self, d: &Device, request: &str) -> Result<String> {
        if request.len() > 1200 || !request.bytes().all(|b| b == b' ' || b.is_ascii_alphanumeric()) {
            return Err(INVALID.into());
        }
        let (host, port) = crate::multiplayer::endpoint(&self.address)?;
        let hub = Hub { host: &host, port };
        let (op, value) = request.split_once(' ').unwrap_or((request, ""));
        if op == "index2" || op == "rank2" {
            let address = &self.view.as_ref().ok_or(INVALID)?.indexer;
            if op == "index2" {
                return Ok(format!("ok {}", u8::from(!address.is_empty())));
            }
            return indexer::rank(address, d, value).map(|row| format!("ok {row}"));
        }
        if matches!(op, "social2" | "change2" | "activity2" | "met2") {
            return self.bridge(d, &hub, op, value).map(|s| format!("ok {s}"));
        }
        let roster = self.roster.as_ref().ok_or(INVALID)?;
        let live = self.last.is_some_and(|(at, _)| at.elapsed().as_secs() < 120);
        let reply = match op {
            "buddies" => rows(&roster.friends, live, 32),
            "blockKeys" => roster.blocks.iter().take(64).map(|p| p.root.as_str()).collect::<Vec<_>>().join(","),
            "ignored" => rows(&roster.blocks, false, 64),
            "clanSent" => roster.clan.as_ref().map(|c| rows(&c.invited, false, 32)).unwrap_or_default(),
            "bulletin" => roster
                .clan
                .as_ref()
                .filter(|c| !c.message.is_empty())
                .map(|c| format!("{} {}", c.message_id, hex::encode(&c.message)))
                .unwrap_or_default(),
            "post" | "edit" | "erase" => {
                let clan = roster.clan.as_ref().ok_or(INVALID)?;
                let (id, text) = if op == "erase" {
                    (value, "")
                } else if op == "post" {
                    ("", value)
                } else {
                    value.split_once(' ').ok_or(INVALID)?
                };
                if clan.leader != d.root
                    || (op == "post" && !clan.message.is_empty())
                    || (op != "post" && id.parse::<u32>().ok() != Some(clan.message_id))
                    || (op != "erase" && text.is_empty())
                    || text.len() > 398
                    || hex::decode(text).is_err()
                {
                    return Err(INVALID.into());
                }
                self.roster =
                    Some(write(&hub, d, "notice", roster.revision + 1, &format!("{},{text}", clan.message_id))?);
                String::new()
            }
            "clanName" | "clanId" => {
                let query = if op == "clanId" {
                    format!("#{}", value.parse::<u32>().map_err(|_| INVALID)?)
                } else {
                    String::from_utf8(hex::decode(value).map_err(|_| INVALID)?).map_err(|_| INVALID)?
                };
                if query.len() > 16 || !query.bytes().all(|b| (32..=126).contains(&b)) {
                    return Err(INVALID.into());
                }
                let clan: PublicClan = decode(&hub.ask(&format!("home:clan:{query}"), "")?)?;
                clan.row()
            }
            "challenges" if matches!(value, "0" | "1") => {
                let (at, now) = self.last.ok_or(INVALID)?;
                let time = now + at.elapsed().as_secs();
                roster
                    .clan
                    .iter()
                    .flat_map(|clan| &clan.matches)
                    .filter(|item| item.request.expires > time && item.request.accepted == (value == "1"))
                    .map(|item| {
                        format!("{} {} {} {}", item.request.id, item.request.from, item.request.to, item.opponent.row())
                    })
                    .collect::<Vec<_>>()
                    .join(",")
            }
            "challenge" | "agree" | "decline" | "cancelMatch" => {
                let id = value.parse::<u32>().map_err(|_| INVALID)?;
                let clan = roster.clan.as_ref().ok_or(INVALID)?;
                if d.root != clan.leader
                    || id == 0
                    || (op != "challenge" && !clan.matches.iter().any(|m| m.request.id == id))
                {
                    return Err(INVALID.into());
                }
                self.roster = Some(write(&hub, d, op, roster.revision + 1, value)?);
                String::new()
            }
            "members" => {
                let local = value.parse::<u32>().map_err(|_| INVALID)?;
                let mut members = roster.clan.as_ref().map(|c| c.members.clone()).unwrap_or_default();
                for member in &mut members {
                    if member.root == d.root {
                        member.id = local;
                    }
                }
                rows(&members, false, 32)
            }
            // A friend's current game invitation ("address code") names this room on the game
            // server the game is on (hex "host:port", checked before the code): the game joins it
            // by route 2 (invitation). The answer is one bit, never the address.
            "invited" => {
                let (code, server) = value.split_once(' ').unwrap_or((value, ""));
                if code.is_empty() || code.len() > 32 {
                    return Err(INVALID.into());
                }
                let server = if server.is_empty() { None } else { Some(game_endpoint(server)?) };
                let found = roster.inbox.iter().any(|m| {
                    m.kind == "join"
                        && self.last.is_some_and(|(at, now)| m.expires > now + at.elapsed().as_secs())
                        && invitation(&m.text).is_some_and(|(address, room)| {
                            server.as_ref().is_none_or(|s| same_endpoint(&address, s))
                                && room.is_some_and(|room| room.eq_ignore_ascii_case(code))
                        })
                });
                u8::from(found).to_string()
            }
            // Where the player asked to go: "SERIAL ADDRESS" or "SERIAL ADDRESS CODE".
            "invitation" if request == op => self
                .pending
                .as_ref()
                .filter(|target| target.at.elapsed() <= FOLLOW)
                .map(|t| [&t.serial.to_string(), &t.address, t.code.as_deref().unwrap_or_default()].join(" "))
                .unwrap_or_default()
                .trim_end()
                .to_owned(),
            "clanInbox" => roster
                .inbox
                .iter()
                .filter(|m| {
                    m.kind == "clanInvite"
                        && self.last.is_some_and(|(at, now)| m.expires > now + at.elapsed().as_secs())
                })
                .map(|m| format!("{} 0 {}", note_id(&m.id), hex::encode(&m.text)))
                .collect::<Vec<_>>()
                .join(","),
            "acceptClan" | "dismissClan" => {
                let id = value.parse::<u32>().map_err(|_| INVALID)?;
                let mut notes = roster.inbox.iter().filter(|m| m.kind == "clanInvite" && note_id(&m.id) == id);
                let note = notes.next().ok_or(INVALID)?;
                if notes.next().is_some() {
                    return Err(INVALID.into());
                }
                let action = if op == "acceptClan" { "accept" } else { "dismiss" };
                self.roster = Some(write(&hub, d, action, roster.revision + 1, &note.id)?);
                String::new()
            }
            "clanInfo" => roster
                .clan
                .as_ref()
                .and_then(|c| {
                    let leader = c.members.iter().find(|p| p.root == c.leader)?;
                    Some(format!(
                        "{} {} {} {} {}",
                        c.id,
                        leader.id,
                        hex::encode(&c.name),
                        hex::encode(&leader.name),
                        u8::from(c.leader == d.root)
                    ))
                })
                .unwrap_or_default(),
            "lookup" => {
                let name = String::from_utf8(hex::decode(value).map_err(|_| INVALID)?).map_err(|_| INVALID)?;
                let info = lookup(&hub, &name)?;
                format!("{} {}", info.id, hex::encode(info.name))
            }
            "invite" | "revoke" | "block" | "unblock" | "clanInvite" | "withdraw" | "kick" | "leader" | "disband"
            | "clan" => {
                let arg = match op {
                    "clan" => String::from_utf8(hex::decode(value).map_err(|_| INVALID)?).map_err(|_| INVALID)?,
                    "disband" if roster.clan.as_ref().is_some_and(|c| c.id.to_string() == value) => String::new(),
                    "disband" => return Err(INVALID.into()),
                    _ => {
                        let id = value.parse::<u32>().map_err(|_| INVALID)?;
                        if id == 0 {
                            return Err(INVALID.into());
                        }
                        if let Some(found) = roster
                            .friends
                            .iter()
                            .chain(&roster.blocks)
                            .chain(roster.clan.iter().flat_map(|c| c.members.iter().chain(&c.invited)))
                            .find(|p| p.id == id)
                        {
                            found.root.clone()
                        } else {
                            lookup(&hub, &format!("#{id}"))?.root
                        }
                    }
                };
                let (at, now) = self.last.ok_or(INVALID)?;
                let payload = friends::payload(&hub, op, &arg, "", now + at.elapsed().as_secs())?;
                let updated = write(&hub, d, op, roster.revision + 1, &payload)?;
                let id = updated.clan.as_ref().map_or(0, |c| c.id);
                self.roster = Some(updated);
                id.to_string()
            }
            _ => return Err(INVALID.into()),
        };
        if reply.len() > 8000 || reply.contains(['\n', '\r']) {
            return Err(INVALID.into());
        }
        Ok(format!("ok {reply}"))
    }
}

// A native invitation id is signed 32-bit. Resolve it against the current
// inbox and refuse ambiguous matches before signing the full 256-bit hash.
fn note_id(hash: &str) -> u32 {
    hash.get(..7).and_then(|s| u32::from_str_radix(s, 16).ok()).unwrap_or(0) + 1
}

// A game invitation carries "address code", hex-encoded on the wire. The code is optional.
fn invitation(text: &str) -> Option<(String, Option<String>)> {
    let plain = hex::decode(text).ok().and_then(|b| String::from_utf8(b).ok()).unwrap_or_else(|| text.to_owned());
    let mut parts = plain.split_whitespace();
    let address = parts.next()?.to_owned();
    let code = parts.next().map(str::to_owned);
    parts.next().is_none().then_some((address, code))
}

// The game names its server in lowercase hex ("host:port" or "[v6]:port").
fn game_endpoint(hex_text: &str) -> Result<(String, u16)> {
    let text = String::from_utf8(hex::decode(hex_text).map_err(|_| INVALID)?).map_err(|_| INVALID)?;
    crate::multiplayer::endpoint(&text)
}

// The exact endpoint: the same host (case and IPv6 spelling normalized) and port.
fn same_endpoint(address: &str, server: &(String, u16)) -> bool {
    crate::multiplayer::endpoint(address).is_ok_and(|e| &e == server)
}

// The game holds 32 friends or invitations and 64 blocks.
fn rows(list: &[Person], live: bool, most: usize) -> String {
    list.iter()
        .filter(|p| p.id > 0)
        .take(most)
        .map(|p| format!("{} {} {}", p.id, u8::from(live && p.online), hex::encode(&p.name)))
        .collect::<Vec<_>>()
        .join(",")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn game_pipe_exposes_only_native_rows_and_expires_cached_presence() {
        let d = Device::new("01".repeat(32)).unwrap();
        let mut session = Session {
            address: "localhost:7177".into(),
            last: Some((Instant::now(), 100)),
            roster: Some(Roster {
                blocks: vec![
                    Person {
                        root: "ab".repeat(32),
                        name: "Hidden".into(),
                        id: 8,
                        since: 0,
                        online: true,
                        activity: None,
                        verified: false,
                    };
                    65
                ],
                friends: vec![Person {
                    root: "02".repeat(32),
                    name: "Nick".into(),
                    id: 9,
                    since: 10,
                    online: true,
                    activity: None,
                    verified: false,
                }],
                ..Default::default()
            }),
            ..Default::default()
        };
        assert_eq!(session.game(&d, "blockKeys").unwrap(), format!("ok {}", vec!["ab".repeat(32); 64].join(",")));
        assert_eq!(session.game(&d, "buddies").unwrap(), "ok 9 1 4e69636b");
        session.last = Some((Instant::now() - Duration::from_secs(120), 100));
        assert_eq!(session.game(&d, "buddies").unwrap(), "ok 9 0 4e69636b");
        for denied in
            ["export", "approve", "visible 1", "backup", "cancel", "join 1", "invite 0", "clanInfo arbitrary\nexport"]
        {
            assert!(session.game(&d, denied).is_err(), "{denied}");
        }
    }

    #[test]
    fn game_pipe_answers_only_whether_a_current_invitation_names_the_room() {
        let d = Device::new("01".repeat(32)).unwrap();
        let from = Person {
            root: "02".repeat(32),
            name: "Nick".into(),
            id: 9,
            since: 10,
            online: true,
            activity: None,
            verified: false,
        };
        let note = |text: &str, expires| friends::Note {
            from: from.clone(),
            id: "ab".repeat(32),
            kind: "join".into(),
            text: text.into(),
            expires,
        };
        let mut session = Session {
            address: "localhost:7177".into(),
            last: Some((Instant::now(), 100)),
            roster: Some(Roster {
                inbox: vec![note(&hex::encode("game.example.org:7770 ABCD"), 700), note("other.test:7770", 700)],
                ..Default::default()
            }),
            ..Default::default()
        };
        assert_eq!(session.game(&d, "invited ABCD").unwrap(), "ok 1");
        assert_eq!(session.game(&d, "invited abcd").unwrap(), "ok 1");
        assert_eq!(session.game(&d, "invited WXYZ").unwrap(), "ok 0");
        assert!(session.game(&d, "invited").is_err());

        // The game names its server: the invitation must name that exact endpoint.
        let here = hex::encode("GAME.example.org:7770");
        assert_eq!(session.game(&d, &format!("invited ABCD {here}")).unwrap(), "ok 1");
        let elsewhere = hex::encode("game.example.org:7771");
        assert_eq!(session.game(&d, &format!("invited ABCD {elsewhere}")).unwrap(), "ok 0");
        assert!(session.game(&d, "invited ABCD zz").is_err());

        session.last = Some((Instant::now() - Duration::from_secs(600), 100));
        assert_eq!(session.game(&d, "invited ABCD").unwrap(), "ok 0");
    }

    #[test]
    fn an_invitation_without_a_code_names_only_its_server() {
        assert_eq!(invitation(&hex::encode("[::1]:7770")), Some(("[::1]:7770".into(), None)));
        assert_eq!(
            invitation(&hex::encode("game.test:7770 ABC234")),
            Some(("game.test:7770".into(), Some("ABC234".into())))
        );
        assert_eq!(invitation(&hex::encode("game.test:7770 ABC234 extra")), None);
        assert!(same_endpoint("[0:0::1]:7770", &("::1".into(), 7770)));
        assert!(!same_endpoint("game.test", &("game.test".into(), 7771)));
    }
}

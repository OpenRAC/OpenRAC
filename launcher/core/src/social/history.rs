//! Keep personal counters separate from ranked totals. Consume only a signed
//! result containing this account. A repeated delivery cannot add another game.
use super::{homes::Lists, Device, Hub, Result, Roster, INVALID};
use crate::player::key_bytes;
use ed25519_dalek::{Signature, VerifyingKey};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

#[derive(Clone, Serialize, Deserialize, PartialEq, Default)]
pub(super) struct Played {
    pub root: String,
    pub name: String,
    pub map: String,
    pub played: u64,
    pub games: u32,
    pub wins: u32,
}

#[derive(Clone, Serialize, Deserialize, PartialEq)]
pub(super) struct Voice {
    pub root: String,
    pub volume: u8,
    pub muted: bool,
}

impl Lists {
    pub fn validate(&self) -> Result<()> {
        if self.voices.len() > 64
            || self.players.len() > 32
            || self.matches.len() > 64
            || self.recent.len() > 32
            || self.favourites.len() > 32
            || (!self.career.is_empty() && hex::decode_to_slice(&self.career, &mut [0u8; 256]).is_err())
        {
            return Err(INVALID.into());
        }
        for address in self.recent.iter().chain(&self.favourites) {
            crate::multiplayer::endpoint(address)?;
        }
        for v in &self.voices {
            key_bytes(&v.root)?;
            if v.volume > 200 {
                return Err(INVALID.into());
            }
        }
        for p in &self.players {
            key_bytes(&p.root)?;
            if p.name.len() > 32
                || p.map.len() > 32
                || p.wins > p.games
                || p.played > 999_999_999_999
                || !p.name.bytes().chain(p.map.bytes()).all(|c| (32..=126).contains(&c))
            {
                return Err(INVALID.into());
            }
        }
        Ok(())
    }

    pub fn set_voice(&mut self, root: &str, setting: &str) -> Result<()> {
        key_bytes(root)?;
        let root = &root.to_ascii_lowercase();
        let (gain, flag) = setting.split_once(',').ok_or(INVALID)?;
        let volume = gain.parse::<u8>().map_err(|_| INVALID)?;
        if volume > 200 || !matches!(flag, "0" | "1") {
            return Err(INVALID.into());
        }
        self.voices.retain(|v| &v.root != root);
        if volume != 100 || flag == "1" {
            if self.voices.len() >= 64 {
                return Err("Reset a player's voice settings first.".into());
            }
            self.voices.push(Voice { root: root.to_owned(), volume, muted: flag == "1" });
        }
        Ok(())
    }
}

/// The name in a server's label: "Nick #7F3A" is "Nick". `None` for an account without a name,
/// which a server calls "Player #7F3A" and an older one "Key #7F3A".
pub(super) fn real_name<'a>(label: &'a str, root: &str) -> Option<&'a str> {
    let tag = format!(" #{}", root.get(..4)?.to_ascii_uppercase());
    match label.strip_suffix(&tag) {
        Some("Player" | "Key") => None,
        Some(name) => Some(name),
        // The game sends "?" for a name its word filter hides.
        None => Some(label).filter(|name| !name.is_empty() && *name != "?"),
    }
}

/// Every name the hub gave this launcher for a player.
fn hub_name<'a>(roster: &'a Roster, root: &str) -> Option<&'a str> {
    let clan = roster.clan.iter().flat_map(|c| c.members.iter().chain(&c.invited));
    let people = roster.friends.iter().chain(&roster.blocks).chain(clan);
    people.filter(|p| p.root == root).find_map(|p| real_name(&p.name, root))
}

/// Asks the hub for the names of a few players who had none when the match ended. Each is asked for
/// once while the launcher runs, because most of them still have no name.
pub(super) fn find_names(hub: &Hub<'_>, lists: &mut Lists, asked: &mut std::collections::BTreeSet<String>) {
    let unnamed = lists.players.iter_mut().filter(|p| real_name(&p.name, &p.root).is_none());
    for player in unnamed.filter(|p| !asked.contains(&p.root)).take(4).collect::<Vec<_>>() {
        asked.insert(player.root.clone());
        // Another hub's player is unknown here, which is no error.
        let Ok(info) = super::lookup(hub, &player.root) else {
            continue;
        };
        if let Some(name) = real_name(&info.name, &player.root) {
            player.name = name.to_owned();
        }
    }
}

const DOMAIN: &[u8] = b"OpenRAC/SIGNED_RESULT\0\x01";
const FAMILY: &[u8] = b"rac3-60-1";
const SEAT: usize = 58;

pub(super) struct Match {
    pub id: String,
    pub time: u64,
    map: &'static str,
    peers: Vec<(String, bool)>,
}

fn take<'a>(data: &mut &'a [u8], len: usize) -> Option<&'a [u8]> {
    let (head, rest) = data.split_at_checked(len)?;
    *data = rest;
    Some(head)
}

pub(super) fn parse(bytes: &[u8], owner: &str) -> Option<Match> {
    if bytes.len() > 2048 {
        return None;
    }
    let (body, sig) = bytes.split_at_checked(bytes.len().checked_sub(64)?)?;
    let mut data = body.strip_prefix(DOMAIN)?;
    let id = hex::encode(take(&mut data, 16)?);
    let issuer = VerifyingKey::from_bytes(take(&mut data, 32)?.try_into().ok()?).ok()?;
    data = data.strip_prefix(FAMILY)?;
    let header = take(&mut data, 25)?;
    let map = crate::discord::places::rac3_map(header[0].into())?;
    let start = u64::from_be_bytes(header[8..16].try_into().ok()?);
    let end = u64::from_be_bytes(header[16..24].try_into().ok()?);
    let hosts = usize::from(header[24]);
    if !(1..=24).contains(&hosts)
        || header[1] > 2
        || header[6] > 1
        || end <= start
        || end - start > 21_600_000
        || end / 1000 > 999_999_999_999
    {
        return None;
    }
    take(&mut data, 5 * hosts)?;
    let outcome = take(&mut data, 7)?;
    let count = usize::from(outcome[6]);
    if !(2..=24).contains(&count) || data.len() != count * SEAT || outcome[0] > 5 {
        return None;
    }
    let mut rows = Vec::new();
    for row in data.as_chunks::<SEAT>().0 {
        let key = hex::encode(&row[12..44]);
        if row[0] >= 24 || row[1] >= 24 || row[2] > 1 || row[48] > 3 {
            return None;
        }
        if row[12..44] == [0; 32] {
            continue;
        }
        if rows.iter().any(|(k, _)| k == &key) {
            return None;
        }
        let won = outcome[0] != 0 && outcome[5] != 255 && row[3] == outcome[5] && row[48] == 0;
        rows.push((key, won));
    }
    let mine = rows.iter().find(|(k, _)| k == owner)?.1;
    issuer.verify_strict(body, &Signature::from_slice(sig).ok()?).ok()?;
    rows.retain(|(k, _)| k != owner);
    for (_, win) in &mut rows {
        *win &= mine;
    }
    Some(Match { id, time: end / 1000, map, peers: rows })
}

impl Match {
    fn record(self, lists: &mut Lists, roster: &Roster) {
        if lists.matches.contains(&self.id) {
            return;
        }
        lists.matches.insert(0, self.id);
        lists.matches.truncate(64);
        for (root, win) in self.peers {
            let name = hub_name(roster, &root)
                .map_or_else(|| format!("Player #{}", root[..4].to_ascii_uppercase()), str::to_owned);
            let mut entry = lists
                .players
                .iter()
                .position(|p| p.root == root)
                .map(|i| lists.players.remove(i))
                .unwrap_or_else(|| Played { root, name, ..Default::default() });
            entry.games = entry.games.saturating_add(1);
            entry.wins = entry.wins.saturating_add(u32::from(win));
            if self.time >= entry.played {
                entry.played = self.time;
                entry.map = self.map.into();
            }
            lists.players.push(entry);
        }
        lists.players.sort_by_key(|p| std::cmp::Reverse(p.played));
        lists.players.truncate(32);
    }
}

/// Only enumerate the player's own two card folders. Verify both the filename and issuer.
pub(super) fn files() -> impl Iterator<Item = PathBuf> {
    ["SCES_524.56", "SCUS_973.53"].into_iter().flat_map(|serial| {
        std::fs::read_dir(crate::saves::get_memcard_dir(serial).join("results"))
            .into_iter()
            .flatten()
            .flatten()
            .filter(|e| e.file_type().is_ok_and(|t| t.is_file()))
            .map(|e| e.path())
    })
}
pub(super) fn receipt(path: &Path) -> Option<Vec<u8>> {
    use std::io::Read;
    if path.extension()? != "signed" || path.symlink_metadata().ok()?.file_type().is_symlink() {
        return None;
    }
    let digest = path.file_stem()?.to_str()?;
    key_bytes(digest).ok()?;
    let mut bytes = Vec::new();
    std::fs::File::open(path).ok()?.take(2049).read_to_end(&mut bytes).ok()?;
    (bytes.len() <= 2048 && crate::sha256_hex(&bytes) == digest).then_some(bytes)
}

/// A tombstone also retires the local career and all earlier receipts.
pub(super) fn clear(file: &Path, d: &Device, lists: &mut Lists, now: u64) -> Result<()> {
    lists.through = now;
    let career = d.career_path(file);
    for path in [career.with_extension("pending"), career] {
        if let Err(e) = std::fs::remove_file(path) {
            if e.kind() != std::io::ErrorKind::NotFound {
                return Err("Could not clear the local career.".into());
            }
        }
    }
    Ok(())
}

pub(super) fn merge(
    file: &Path,
    d: &Device,
    lists: &mut Lists,
    roster: &Roster,
    now: u64,
    names: &std::collections::BTreeMap<String, String>,
) -> Result<Vec<PathBuf>> {
    let mut pending = Vec::new();
    let marker = d.career_path(file).with_extension("pending");
    if marker.is_file() || lists.career.is_empty() {
        let value = d.career(file, "read")?;
        if value != "empty" {
            lists.career = value;
        }
        if marker.is_file() {
            pending.push(marker);
        }
    } else if d.career(file, "read").ok().as_ref() != Some(&lists.career) {
        d.career(file, &lists.career)?;
    }
    let mut games = Vec::new();
    for path in files() {
        let Some(bytes) = receipt(&path) else {
            continue;
        };
        let Some(id) = bytes.get(DOMAIN.len()..DOMAIN.len() + 16) else {
            continue;
        };
        if lists.matches.contains(&hex::encode(id)) {
            continue;
        }
        let offset = DOMAIN.len() + 16 + 32 + FAMILY.len() + 16;
        let Some(end) = bytes.get(offset..offset + 8).and_then(|v| v.try_into().ok()).map(u64::from_be_bytes) else {
            continue;
        };
        if end / 1000 < lists.through || end / 1000 > now + 90 {
            continue;
        }
        if let Some(game) = parse(&bytes, &d.root) {
            if game.time >= lists.through {
                games.push(game);
            }
        }
    }
    games.sort_by_key(|m| m.time);
    for game in games {
        lists.through = lists.through.max(game.time);
        game.record(lists, roster);
    }
    for player in &mut lists.players {
        let met = names.get(&player.root).and_then(|label| real_name(label, &player.root));
        // The hub knows a name best, then the last match. A label without a name replaces nothing.
        let known = hub_name(roster, &player.root).or(met).or_else(|| real_name(&player.name, &player.root));
        if let Some(name) = known.map(str::to_owned) {
            player.name = name;
        }
    }
    Ok(pending)
}

#[cfg(test)]
mod tests {
    use super::*;
    use ed25519_dalek::{Signer, SigningKey};
    #[test]
    fn a_clear_retires_dirty_career_data_and_prior_results() {
        let dir = tempfile::tempdir().unwrap();
        let file = dir.path().join("player.key");
        let device = Device::new("01".repeat(32)).unwrap();
        let marker = device.career_path(&file).with_extension("pending");
        device.career(&file, &"ab".repeat(256)).unwrap();
        std::fs::write(&marker, []).unwrap();
        let mut lists = Lists::default();
        clear(&file, &device, &mut lists, 42).unwrap();
        assert!(!marker.exists());
        assert_eq!(device.career(&file, "read").unwrap(), "empty");
        assert_eq!(lists.through, 42);
    }
    fn check_local_replay(bytes: &[u8], owner: &str) {
        use crate::social::{indexer, profile};
        let root = owner.to_string();
        let record = hex::encode(bytes);
        let dir = tempfile::tempdir().unwrap();
        let device = Device::new(root.clone()).unwrap();
        let mut sent = 0;
        let peer = move |request: &str| {
            if request == format!("home:lookup:{root}") {
                return Ok(serde_json::json!({"root":root,"name":"Nick","id":3,"version":1,"revision":1,"policy":0,
                    "candidate":"","ready":0,"blocked":0,"recovered":0,"backup":"","hub":"04".repeat(32),"now":100,
                    "profile":"","features":2})
                .to_string());
            }
            let (op, _, payload) = profile::verify(request.strip_prefix("home:").unwrap(), &root)?;
            assert_eq!(op, "receipt");
            assert_eq!(payload, record);
            sent += 1;
            Ok(if sent == 1 { "STORED" } else { "DUPLICATE" }.into())
        };
        crate::saves::with_data_home(dir.path(), || {
            for serial in ["SCES_524.56", "SCUS_973.53"] {
                let folder = crate::saves::get_memcard_dir(serial).join("results");
                std::fs::create_dir_all(&folder).unwrap();
                std::fs::write(folder.join(format!("{}.signed", crate::sha256_hex(bytes))), bytes).unwrap();
                std::fs::write(folder.join(format!("{}.signed", "00".repeat(32))), bytes).unwrap();
            }
            crate::player::hub::with_peer(Box::new(peer), || {
                assert_eq!(indexer::replay("new:88", &device).unwrap(), "1 added, 1 already ranked, 0 refused.");
            });
            let mut history = Lists::default();
            let names = std::collections::BTreeMap::from([("02".repeat(32), "Sam".to_owned())]);
            merge(&dir.path().join("key"), &device, &mut history, &Roster::default(), 100, &names).unwrap();
            assert_eq!(history.players[0].name, "Sam");
            assert_eq!(history.players[0].games, 1);
        });
    }

    #[test]
    fn a_player_keeps_a_real_name_and_an_unnamed_one_gets_it_later() {
        let dir = tempfile::tempdir().unwrap();
        let device = Device::new("01".repeat(32)).unwrap();
        let root = |n: u8| format!("{n:02x}").repeat(32);
        let played = |n: u8, name: &str| Played { root: root(n), name: name.into(), ..Default::default() };
        let mut lists = Lists::default();
        lists.players = vec![
            played(2, "Sam"),
            played(3, "Player #0303"),
            played(4, "Key #0404"),
            played(5, "Nick #0505"),
            played(6, "Player #0606"),
        ];
        let friend = serde_json::json!({"root": root(4), "name": "Bob", "id": 4, "since": 1, "online": false});
        let roster = Roster { friends: vec![serde_json::from_value(friend).unwrap()], ..Default::default() };
        let names = [(2, "Player #0202"), (3, "Tom #0303"), (4, "Old #0404")];
        let names = names.into_iter().map(|(n, name)| (root(n), name.to_owned())).collect();
        crate::saves::with_data_home(dir.path(), || {
            merge(&dir.path().join("key"), &device, &mut lists, &roster, 100, &names).unwrap();
        });
        let listed = |lists: &Lists| lists.players.iter().map(|p| p.name.clone()).collect::<Vec<_>>().join(" ");
        assert_eq!(listed(&lists), "Sam Tom Bob Nick Player #0606");

        // The hub is asked once, and only about the one without a name.
        let peer = move |request: &str| {
            assert_eq!(request, format!("home:lookup:{}", root(6)));
            Ok(serde_json::json!({"root":root(6),"name":"Eve","id":6,"version":1,"revision":1,"policy":0,
                "candidate":"","ready":0,"blocked":0,"recovered":0,"backup":"","hub":"04".repeat(32),"now":100,
                "profile":"","features":2})
            .to_string())
        };
        let mut asked = Default::default();
        crate::player::hub::with_peer(Box::new(peer), || {
            find_names(&Hub { host: "hub", port: 1 }, &mut lists, &mut asked);
        });
        assert_eq!(listed(&lists), "Sam Tom Bob Nick Eve");
        assert_eq!(asked.len(), 1);
    }

    #[test]
    fn signed_team_win_counts_once_and_rejects_bad_frames() {
        let signer = SigningKey::from_bytes(&[9; 32]);
        let mut bytes = DOMAIN.to_vec();
        bytes.extend([4; 16]);
        bytes.extend(signer.verifying_key().as_bytes());
        bytes.extend(FAMILY);
        bytes.extend([40, 0, 0, 0, 0, 0, 0, 0]);
        bytes.extend(1000u64.to_be_bytes());
        bytes.extend(3000u64.to_be_bytes());
        bytes.extend([1, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 3]);
        for i in 1..=3u8 {
            let mut seat = [0; SEAT];
            seat[0] = i;
            seat[1] = i;
            seat[3] = u8::from(i < 3);
            seat[11] = i;
            seat[12..44].fill(i);
            bytes.extend(seat);
        }
        bytes.extend(signer.sign(&bytes).to_bytes());
        let owner = "01".repeat(32);
        check_local_replay(&bytes, &owner);
        let mut lists = Lists::default();
        for _ in 0..2 {
            parse(&bytes, &owner).unwrap().record(&mut lists, &Roster::default());
        }
        assert_eq!(lists.players.len(), 2);
        assert_eq!((lists.players[0].games, lists.players[0].wins, lists.players[1].wins), (1, 1, 0));
        assert_eq!(lists.players[0].played, 3);
        assert_eq!(lists.players[0].map, "Bakisi Isles");
        for end in 0..bytes.len() {
            assert!(parse(&bytes[..end], &owner).is_none());
        }
        bytes[50] ^= 1;
        assert!(parse(&bytes, &owner).is_none());
    }
}

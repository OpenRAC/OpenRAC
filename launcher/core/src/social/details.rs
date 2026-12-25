//! Private fields negotiated by the home lookup. Check each signature against its
//! account delegation and the acceptance against the exact invitation bytes.
use super::{
    decode,
    friends::{Person, Roster},
    profile, Device, Hub, Info, Local, Result, INVALID,
};
use crate::player::{key_bytes, random};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

#[derive(Clone, Serialize, Deserialize)]
pub(super) struct Activity {
    pub seen: u64,
    pub text: String,
    pub server: String,
    pub joinable: bool,
    pub platform: i8,
    pub input: i8,
    pub label: String,
}

#[derive(Deserialize)]
struct Details {
    revision: u64,
    devices: Vec<String>,
    outgoing: Vec<Person>,
    activity: BTreeMap<String, Activity>,
    proofs: BTreeMap<String, String>,
    tag: String,
    #[serde(default)]
    carried: BTreeMap<String, String>,
}

#[derive(Clone, Serialize, Deserialize)]
pub(super) struct Proof {
    pub since: u64,
    pub invite: String,
    pub accept: String,
    pub inviter: String,
    pub recipient: String,
}

fn signed(text: &str, path: &str, root: &str, hub: &str, kind: &str) -> Result<String> {
    let (op, _, value) = profile::verify(text, root)?;
    if op != kind || text.len() > 4096 {
        return Err(INVALID.into());
    }
    let author = text.split('|').nth(2).ok_or(INVALID)?;
    Device::verify_path(path, hub, root, author)?;
    Ok(value.to_owned())
}

impl Proof {
    pub fn verify(&self, me: &str, peer: &str, hub: &str, hash: &str) -> Result<()> {
        let (first, second) = if self.invite.split('|').nth(1) == Some(me) { (me, peer) } else { (peer, me) };
        let sent = signed(&self.invite, &self.inviter, first, hub, "invite")?;
        let (target, until) = sent.split_once(',').ok_or(INVALID)?;
        let accepted = signed(&self.accept, &self.recipient, second, hub, "accept")?;
        let expiry = until.parse::<u64>().map_err(|_| INVALID)?;
        if me == peer
            || target != second
            || self.since >= expiry
            || expiry - self.since > 604800
            || accepted != hash
            || hash != crate::sha256_hex(self.invite.as_bytes())
        {
            return Err(INVALID.into());
        }
        Ok(())
    }
}

fn printable(value: &str, limit: usize) -> bool {
    value.len() <= limit && value.bytes().all(|b| (32..=126).contains(&b))
}

pub(super) fn check(person: &Person) -> Result<()> {
    key_bytes(&person.root)?;
    if person.name.is_empty() || !printable(&person.name, 16) || person.since > 999_999_999_999 {
        return Err(INVALID.into());
    }
    Ok(())
}

pub(super) fn enrich(
    hub: &Hub<'_>,
    d: &Device,
    info: &Info,
    roster: &mut Roster,
    local: &mut Local,
) -> Result<Vec<String>> {
    if roster.friends.len() > 32 || roster.blocks.len() > 64 || roster.inbox.len() > 16 || roster.trusted.len() > 5 {
        return Err(INVALID.into());
    }
    for p in roster.friends.iter_mut().chain(&mut roster.blocks) {
        check(p)?;
        p.verified = false;
        p.activity = None;
    }
    for note in &roster.inbox {
        check(&note.from)?;
        key_bytes(&note.id)?;
        if !printable(&note.text, 512) || note.expires > info.now + 604800 {
            return Err(INVALID.into());
        }
    }
    if let Some(clan) = &roster.clan {
        if clan.members.len() > 16
            || clan.invited.len() > 16
            || !printable(&clan.name, 16)
            || !printable(&clan.message, 199)
        {
            return Err(INVALID.into());
        }
        key_bytes(&clan.leader)?;
        for p in clan.members.iter().chain(&clan.invited) {
            check(p)?;
        }
    }
    if info.features & 1 == 0 {
        return Ok(Vec::new());
    }
    let ask = |kind: &str, value: &str| hub.ask(&format!("home:{}", profile::command(d, kind, info.now, value)?), "");
    let mut details: Details = decode(&ask("details", &hex::encode(random::<16>()?))?)?;
    if details.revision != roster.revision
        || details.devices.len() > 16
        || !details.devices.contains(&d.id())
        || details.outgoing.len() > 16
        || !printable(&details.tag, 5)
    {
        return Err(INVALID.into());
    }
    for device in &details.devices {
        key_bytes(device)?;
    }
    for p in &details.outgoing {
        check(p)?;
    }
    roster.outgoing = details.outgoing;
    if let Some(clan) = &mut roster.clan {
        clan.tag = details.tag;
    }
    local.sources = details.carried;
    local.proofs.retain(|key, _| details.proofs.contains_key(key));
    for peer in &mut roster.friends {
        let hash = details.proofs.get(&peer.root).ok_or(INVALID)?;
        if hash != "legacy" {
            key_bytes(hash)?;
            if !local.proofs.get(&peer.root).is_some_and(|p| crate::sha256_hex(p.invite.as_bytes()) == *hash) {
                let proof: Proof = decode(&ask("proof", &peer.root)?)?;
                let source = local.sources.get(&peer.root).unwrap_or(&info.hub);
                key_bytes(source)?;
                proof.verify(&d.root, &peer.root, source, hash)?;
                local.proofs.insert(peer.root.clone(), proof);
            }
            let proof = local.proofs.get(&peer.root).ok_or(INVALID)?;
            if proof.since != peer.since {
                return Err(INVALID.into());
            }
            peer.verified = true;
        } else if local.proofs.contains_key(&peer.root) {
            return Err(INVALID.into());
        }
        let a = details.activity.remove(&peer.root).ok_or(INVALID)?;
        apply_activity(peer, a, info.now)?;
    }
    Ok(details.devices)
}

pub(super) fn apply_activity(peer: &mut Person, a: Activity, now: u64) -> Result<()> {
    a.validate()?;
    if a.seen > now + 90 {
        return Err(INVALID.into());
    }
    peer.online = a.seen > 0 && now.saturating_sub(a.seen) < 120;
    peer.activity = Some(a);
    Ok(())
}

impl Activity {
    pub(super) fn validate(&self) -> Result<()> {
        let label_ok = if self.platform == 4 { !self.label.trim().is_empty() } else { self.label.is_empty() };
        if !(-1..=4).contains(&self.platform)
            || !(-1..=5).contains(&self.input)
            || (self.platform == -1) != (self.input == -1)
            || !printable(&self.text, 40)
            || !printable(&self.label, 16)
            || self.text.trim().is_empty()
            || !label_ok
            || self.server.len() > 256
            || (self.joinable && self.server.is_empty())
            || (!self.server.is_empty() && crate::multiplayer::normalize(&self.server)? != self.server)
        {
            return Err(INVALID.into());
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn proofs_require_both_delegations_and_the_exact_acceptance() {
        let records = include_str!("../../tests/friend-certificates.txt").lines().collect::<Vec<_>>();
        let make = |i: usize, byte: u8| {
            let mut d = Device::new(records[i].split(':').nth(1).unwrap().to_owned()).unwrap();
            d.fixture_key(byte);
            d
        };
        let a = make(0, 11);
        let b = make(1, 13);
        let invite = profile::command(&a, "invite", 1, &format!("{},200", b.root)).unwrap();
        let hash = crate::sha256_hex(invite.as_bytes());
        let accept = profile::command(&b, "accept", 2, &hash).unwrap();
        let mut proof = Proof { since: 100, invite, accept, inviter: records[0].into(), recipient: records[1].into() };
        proof.verify(&a.root, &b.root, "", &hash).unwrap();
        proof.verify(&b.root, &a.root, "", &hash).unwrap();
        proof.accept = profile::command(&b, "accept", 3, &"ab".repeat(32)).unwrap();
        assert!(proof.verify(&a.root, &b.root, "", &hash).is_err());
        proof.accept = profile::command(&b, "accept", 2, &hash).unwrap();
        proof.inviter = proof.recipient.clone();
        assert!(proof.verify(&a.root, &b.root, "", &hash).is_err());
    }
}

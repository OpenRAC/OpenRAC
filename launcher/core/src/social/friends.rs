//! A friend is visible only after the recipient signs the hash of the exact
//! invitation. The home verifies both signatures and timestamps the pair.

use serde::{Deserialize, Serialize};

use super::{lookup, INVALID};
use crate::player::{hub::Hub, key_bytes, Result};

#[derive(Clone, Serialize, Deserialize)]
pub(super) struct Person {
    pub root: String,
    pub name: String,
    pub id: u32,
    pub since: u64,
    pub online: bool,
    #[serde(default)]
    pub activity: Option<super::details::Activity>,
    #[serde(default)]
    pub verified: bool,
}

#[derive(Clone, Serialize, Deserialize)]
pub(super) struct Note {
    pub from: Person,
    pub id: String,
    pub kind: String,
    pub text: String,
    pub expires: u64,
}

#[derive(Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct PublicClan {
    pub id: u32,
    pub name: String,
    pub leader_id: u32,
    pub leader: String,
}

impl PublicClan {
    pub fn row(&self) -> String {
        format!("{} {} {} {} 0", self.id, self.leader_id, hex::encode(&self.name), hex::encode(&self.leader))
    }
}

#[derive(Clone, Serialize, Deserialize)]
pub(super) struct Challenge {
    pub id: u32,
    pub from: u32,
    pub to: u32,
    pub accepted: bool,
    pub expires: u64,
}

#[derive(Clone, Serialize, Deserialize)]
pub(super) struct Match {
    pub request: Challenge,
    pub opponent: PublicClan,
}

#[derive(Clone, Serialize, Deserialize)]
pub(super) struct Clan {
    pub id: u32,
    pub name: String,
    pub leader: String,
    #[serde(default)]
    pub tag: String,
    pub members: Vec<Person>,
    pub invited: Vec<Person>,
    #[serde(rename = "messageId")]
    pub message_id: u32,
    pub message: String,
    #[serde(default)]
    pub matches: Vec<Match>,
}

#[derive(Clone, Default, Serialize, Deserialize)]
pub(super) struct Roster {
    pub revision: u64,
    pub blob: u64,
    pub hash: String,
    pub visible: bool,
    pub friends: Vec<Person>,
    #[serde(default)]
    pub outgoing: Vec<Person>,
    pub blocks: Vec<Person>,
    pub inbox: Vec<Note>,
    pub trusted: Vec<String>,
    pub clan: Option<Clan>,
    pub unsynced: u32,
}

/// The game's room codes: six of these (no I, O, 0 or 1).
const ROOM_CODE: &[u8] = b"ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

pub(super) fn is_room_code(code: &str) -> bool {
    code.len() == 6 && code.bytes().all(|b| ROOM_CODE.contains(&b))
}

pub(super) fn payload(hub: &Hub<'_>, action: &str, value: &str, extra: &str, now: u64) -> Result<String> {
    match action {
        "block" | "revoke" if key_bytes(value).is_err() => Ok(lookup(hub, value)?.root),
        "accept" | "dismiss" | "revoke" | "block" | "unblock" | "withdraw" | "kick" | "leader" => {
            key_bytes(value)?;
            Ok(value.to_ascii_lowercase())
        }
        "invite" | "clanInvite" => {
            let root = if key_bytes(value).is_ok() { value.to_owned() } else { lookup(hub, value)?.root };
            Ok(format!("{},{}", root.to_ascii_lowercase(), now + 7 * 86400))
        }
        "join" => {
            key_bytes(value)?;
            // The hub takes "host:port" ([v6]:port), optionally a space and a room code of six
            // from the game's alphabet, at most 256 bytes in all.
            let (server, code) = extra.trim().split_once(' ').unwrap_or((extra.trim(), ""));
            let address = crate::multiplayer::normalize(server)?;
            let code = code.trim().to_ascii_uppercase();
            if !code.is_empty() && !is_room_code(&code) {
                return Err("Check the room code: six letters and digits, as the game shows it.".into());
            }
            let location = format!("{address} {code}").trim().to_owned();
            if location.len() > 256 {
                return Err("Check the server address.".into());
            }
            Ok(format!("{value},{},{}", now + 600, hex::encode(location)))
        }
        "visible" if matches!(value, "0" | "1") => Ok(value.into()),
        "clan" if !value.trim().is_empty() && value.len() <= 16 && !value.contains(',') => {
            if extra.len() > 5 || !extra.bytes().all(|b| b.is_ascii_alphanumeric()) {
                return Err("Use up to five letters or digits for the tag.".into());
            }
            Ok(if extra.is_empty() { value.into() } else { format!("{value},{}", extra.to_ascii_uppercase()) })
        }
        "notice" if value.len() <= 199 && value.bytes().all(|b| (32..=126).contains(&b)) => {
            let id = extra.parse::<u32>().map_err(|_| INVALID)?;
            Ok(format!("{id},{}", hex::encode(value)))
        }
        "disband" => Ok(String::new()),
        "trust" => {
            if !value.is_empty() {
                let mut keys: Vec<_> = value.split(',').collect();
                keys.sort();
                keys.dedup();
                if keys.len() != 5 || keys.iter().any(|key| key_bytes(key).is_err()) {
                    return Err("Choose five different friends.".into());
                }
            }
            Ok(value.into())
        }
        _ => Err(INVALID.into()),
    }
}

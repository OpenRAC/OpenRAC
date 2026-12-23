//! The local file wraps the data key and version floors with a device secret.
//! All homes hold the same signed ciphertext. Only the primary may advance it.

use std::io::Write;
use std::path::{Path, PathBuf};

use base64::{engine::general_purpose::STANDARD, Engine};
use chacha20poly1305::{
    aead::{Aead, Payload},
    KeyInit, XChaCha20Poly1305,
};
use serde::{Deserialize, Serialize};
use zeroize::{Zeroize, Zeroizing};

use super::friends::Roster;
use super::profile::{verify, INVALID};
use crate::player::{checked, hub::Hub, key_bytes, random, Device, Result};

const IO: &str = "Could not save the encrypted social file.";
const LOCKED: &str = "Enter your list key from another device or clear the encrypted history.";

#[derive(Default, Clone, Serialize, Deserialize, PartialEq)]
pub(super) struct Lists {
    pub favourites: Vec<String>,
    pub recent: Vec<String>,
    friends: Vec<String>,
    pub blocks: Vec<String>,
    #[serde(default)]
    pub players: Vec<super::history::Played>,
    #[serde(default)]
    pub voices: Vec<super::history::Voice>,
    #[serde(default)]
    pub career: String,
    #[serde(default)]
    pub matches: Vec<String>,
    #[serde(default)]
    pub through: u64,
}

impl Lists {
    pub fn update(&mut self, action: &str, value: &str) -> Result<()> {
        let address = crate::server_list::normalize(value)?;
        let entries = match action {
            "recent" | "forgetRecent" => &mut self.recent,
            "favourite" | "forget" => &mut self.favourites,
            _ => return Err(INVALID.into()),
        };
        entries.retain(|a| *a != address);
        if matches!(action, "forget" | "forgetRecent") {
            return Ok(());
        }
        if action == "favourite" && entries.len() == 32 {
            return Err("Remove a favourite before adding another.".into());
        }
        entries.insert(0, address);
        entries.truncate(32);
        Ok(())
    }

    pub fn sync(&mut self, roster: &Roster) {
        self.friends = roster.friends.iter().map(|p| p.root.clone()).collect();
        self.blocks = roster.blocks.iter().map(|p| p.root.clone()).collect();
    }
}

#[derive(Deserialize)]
pub(super) struct Blob {
    version: u64,
    signed: String,
}

#[derive(Deserialize)]
struct Image {
    target: String,
    root: String,
    revision: u64,
    identity: u64,
    removed: bool,
    blob: String,
}

impl Blob {
    pub fn is_clear(&self) -> bool {
        self.signed.split('|').nth(3) == Some("clear")
    }

    fn current(self, roster: &Roster) -> Result<Self> {
        if self.version != roster.blob || crate::sha256_hex(self.signed.as_bytes()) != roster.hash {
            return Err(INVALID.into());
        }
        Ok(self)
    }
}

/// A secondary can supply missing bytes only. The primary must have
/// authenticated this exact signed record in the live roster already.
fn replica(answer: &str, endpoint: &str, info: &super::Info, roster: &Roster) -> Result<Blob> {
    let (body, signature) = answer.rsplit_once('|').ok_or(INVALID)?;
    let record = body.strip_prefix(&format!("openrac-mirror-v1|{}|", info.hub)).ok_or(INVALID)?;
    if !checked(&info.hub, body, signature) {
        return Err(INVALID.into());
    }
    let image: Image = super::decode(record)?;
    if image.removed
        || image.target != endpoint
        || image.root != info.root
        || image.identity != info.version
        || image.revision < roster.blob
        || image.revision > roster.revision
    {
        return Err(INVALID.into());
    }
    Blob { version: roster.blob, signed: image.blob }.current(roster)
}

pub(super) fn fetch(
    hub: &Hub<'_>,
    device: &Device,
    info: &super::Info,
    homes: &[String],
    roster: &Roster,
) -> Result<Blob> {
    let request = super::profile::command(device, "fetch", info.now, &hex::encode(random::<16>()?))?;
    let main = hub.ask(&format!("home:{request}"), "").and_then(|s| super::decode::<Blob>(&s)?.current(roster));
    if main.is_ok() {
        return main;
    }
    for address in homes.iter().skip(1) {
        let (host, port) = crate::server_list::endpoint(address)?;
        let mirror = Hub { host: &host, port };
        if let Ok(blob) = mirror
            .ask(&format!("home:copy:{}/{}", info.hub, info.root), "")
            .and_then(|s| replica(&s, address, info, roster))
        {
            return Ok(blob);
        }
    }
    main
}

#[derive(Default, Serialize, Deserialize)]
pub(super) struct Local {
    key: String,
    pub lists: Lists,
    #[serde(default)]
    pub origin: String,
    #[serde(default)]
    pub homes: Vec<String>,
    #[serde(default)]
    pub route: String,
    #[serde(default)]
    pub routes: std::collections::BTreeMap<String, String>,
    #[serde(default)]
    pub sources: std::collections::BTreeMap<String, String>,
    #[serde(default)]
    pub indexer: String,
    #[serde(default)]
    pub proofs: std::collections::BTreeMap<String, super::details::Proof>,
    pub profile: u64,
    pub revision: u64,
    pub blob: u64,
}

impl Drop for Local {
    fn drop(&mut self) {
        self.key.zeroize();
    }
}

fn seal(key: &[u8; 32], data: &[u8], aad: &str) -> Result<Vec<u8>> {
    let nonce = random::<24>()?;
    let encrypted = XChaCha20Poly1305::new(key.into())
        .encrypt((&nonce).into(), Payload { msg: data, aad: aad.as_bytes() })
        .map_err(|_| IO)?;
    Ok([nonce.as_slice(), &encrypted].concat())
}

fn open(key: &[u8; 32], bytes: &[u8], aad: &str) -> Result<Zeroizing<Vec<u8>>> {
    let (nonce, msg) = bytes.split_at_checked(24).ok_or(LOCKED)?;
    XChaCha20Poly1305::new(key.into())
        .decrypt(nonce.into(), Payload { msg, aad: aad.as_bytes() })
        .map(Zeroizing::new)
        .map_err(|_| LOCKED.into())
}

pub(super) fn path(file: &Path, d: &Device, authority: &str) -> PathBuf {
    file.with_extension(format!("social-{}-{}", d.id(), crate::sha256_hex(authority.as_bytes())))
}

impl Local {
    pub fn load(file: &Path, d: &Device) -> Result<Self> {
        let bytes = match std::fs::read(file) {
            Ok(b) => b,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                let mut local = Self::default();
                local.reset(0)?;
                return Ok(local);
            }
            Err(_) => return Err(IO.into()),
        };
        let plain = open(&d.storage_key(), &bytes, &d.root)?;
        serde_json::from_slice(&plain).map_err(|_| INVALID.into())
    }

    pub fn save(&self, file: &Path, d: &Device) -> Result<()> {
        let bytes = Zeroizing::new(serde_json::to_vec(self).map_err(|_| IO)?);
        let encrypted = seal(&d.storage_key(), &bytes, &d.root)?;
        let mut stage = tempfile::NamedTempFile::new_in(file.parent().ok_or(IO)?).map_err(|_| IO)?;
        stage.write_all(&encrypted).map_err(|_| IO)?;
        stage.as_file().sync_all().map_err(|_| IO)?;
        stage.persist(file).map_err(|_| IO)?;
        Ok(())
    }

    pub fn export(&self) -> String {
        self.key.clone()
    }

    pub fn import(&mut self, key: &str) -> Result<()> {
        let _ = Zeroizing::new(key_bytes(key)?);
        self.key.zeroize();
        self.key = key.to_owned();
        Ok(())
    }

    pub fn encrypted(&self, root: &str, revision: u64) -> Result<String> {
        let data = Zeroizing::new(serde_json::to_vec(&self.lists).map_err(|_| IO)?);
        let key = Zeroizing::new(key_bytes(&self.key)?);
        use flate2::write::ZlibEncoder;
        let mut encoder = ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
        encoder.write_all(&data).map_err(|_| IO)?;
        let compressed = Zeroizing::new(encoder.finish().map_err(|_| IO)?);
        let bytes = seal(
            &key,
            if compressed.len() < data.len() { &compressed } else { &data },
            &format!("openrac-lists-v1|{root}|{revision}"),
        )?;
        if bytes.len() > 3072 {
            return Err("Your list is too large. Remove some entries.".into());
        }
        Ok(STANDARD.encode(bytes))
    }

    pub fn reset(&mut self, version: u64) -> Result<()> {
        self.key.zeroize();
        self.key = hex::encode(*Zeroizing::new(random::<32>()?));
        self.lists = Lists::default();
        self.blob = version;
        Ok(())
    }

    pub fn restore(&mut self, root: &str, blob: Blob, expected: u64) -> Result<()> {
        let (kind, version, value) = verify(&blob.signed, root)?;
        if version < self.blob || version != expected || version != blob.version {
            return Err(INVALID.into());
        }
        if kind == "clear" && value.is_empty() {
            return self.reset(version);
        }
        if kind != "blob" {
            return Err(INVALID.into());
        }
        let bytes = STANDARD.decode(value).map_err(|_| INVALID)?;
        let key = Zeroizing::new(key_bytes(&self.key)?);
        let data = open(&key, &bytes, &format!("openrac-lists-v1|{root}|{version}"))?;
        use std::io::Read;
        let mut plain = Zeroizing::new(Vec::new());
        let json = if data.first() == Some(&b'{') {
            &data[..]
        } else {
            flate2::read::ZlibDecoder::new(&data[..]).take(65537).read_to_end(&mut plain).map_err(|_| INVALID)?;
            if plain.len() > 65536 {
                return Err(INVALID.into());
            }
            &plain[..]
        };
        let lists: Lists = serde_json::from_slice(json).map_err(|_| INVALID)?;
        lists.validate()?;
        self.lists = lists;
        self.blob = version;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::social::profile::command;

    #[test]
    fn mirror_cannot_change_the_ordered_blob_or_restore_a_tombstone() {
        let authority = Device::new("11".repeat(32)).unwrap();
        let info = super::super::Info { hub: authority.id(), root: "22".repeat(32), version: 5, ..Default::default() };
        let roster = Roster { blob: 6, revision: 7, hash: crate::sha256_hex(b"original"), ..Default::default() };
        let record = |blob: &str, removed: bool| {
            let image = serde_json::json!({"target":"m:8","root":info.root,"identity":5,"revision":6,"blob":blob,"removed":removed});
            let body = format!("openrac-mirror-v1|{}|{image}", info.hub);
            format!("{body}|{}", authority.social_sign(&body))
        };
        let valid = record("original", false);
        assert!(replica(&valid, "m:8", &info, &roster).is_ok());
        assert!(replica(&valid, "other:8", &info, &roster).is_err());
        assert!(replica(&record("conflict", false), "m:8", &info, &roster).is_err());
        assert!(replica(&record("original", true), "m:8", &info, &roster).is_err());
        assert!(replica(&valid.replace("original", "changed"), "m:8", &info, &roster).is_err());
    }

    #[test]
    fn two_devices_migration_and_signed_deletion() {
        let d = Device::new("aa".repeat(32)).unwrap();
        let dir = tempfile::tempdir().unwrap();
        let file = path(&dir.path().join("player.key"), &d, "hub");
        let mut a = Local::load(&file, &d).unwrap();
        a.lists.update("favourite", "example.org:7177").unwrap();
        a.lists.update("recent", "localhost:7770").unwrap();
        a.lists.career = "ab".repeat(256);
        a.lists.set_voice(&"11".repeat(32), "140,1").unwrap();
        a.lists.players.push(crate::social::history::Played {
            root: "11".repeat(32),
            name: "Sam".into(),
            map: "Bakisi Isles".into(),
            played: 1234,
            games: 4,
            wins: 2,
        });
        a.save(&file, &d).unwrap();
        assert!(!std::fs::read(&file).unwrap().windows(11).any(|b| b == b"example.org"));
        assert_eq!(Local::load(&file, &d).unwrap().lists.favourites, a.lists.favourites);
        let record = command(&d, "blob", 1, &a.encrypted(&d.root, 1).unwrap()).unwrap();
        assert!(record.len() < 1024);
        let old = || Blob { version: 1, signed: record.clone() };
        let mut b = Local::default();
        b.reset(0).unwrap();
        assert!(b.restore(&d.root, old(), 1).is_err());
        b.import(&a.export()).unwrap();
        b.restore(&d.root, old(), 1).unwrap();
        assert_eq!(a.lists.recent, b.lists.recent);
        assert!(a.lists == b.lists);
        assert!(b.lists.voices[0].muted);
        assert_eq!(b.lists.players[0].wins, 2);
        assert_eq!(b.lists.career, "ab".repeat(256));
        b.restore(&d.root, Blob { version: 2, signed: command(&d, "clear", 2, "").unwrap() }, 2).unwrap();
        assert!(b.lists.recent.is_empty());
        assert!(b.restore(&d.root, old(), 1).is_err());
    }
}

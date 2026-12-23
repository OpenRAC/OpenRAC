//! The password seals only a newly generated, restricted recovery seed.
//! No device, account or list key is an input to backup creation.

use std::path::Path;

use argon2::{Algorithm, Argon2, Params, Version};
use chacha20poly1305::{
    aead::{Aead, Payload},
    KeyInit, XChaCha20Poly1305,
};
use ed25519_dalek::SigningKey;
use zeroize::Zeroizing;
use zxcvbn::{zxcvbn, Score};

use super::{lookup, Info, Request, View, INVALID};
use crate::player::{checked, hub::Hub, key_bytes, public, random, signed, Device, Result};

const PARAMS: &str = "argon2id,19,65536,3,4";
const PASSWORD: &str = "Check the account and backup password.";
const PENDING: &str = "Use the device where you started recovery and its new passphrase.";

fn cipher(password: &str, salt: &[u8]) -> Result<XChaCha20Poly1305> {
    let mut key = Zeroizing::new([0u8; 32]);
    let params = Params::new(65536, 3, 4, None).map_err(|_| INVALID)?;
    Argon2::new(Algorithm::Argon2id, Version::V0x13, params)
        .hash_password_into(password.as_bytes(), salt, &mut *key)
        .map_err(|_| INVALID)?;
    Ok(XChaCha20Poly1305::new((&*key).into()))
}

pub(super) fn create(root: &str, name: &str, password: &str) -> Result<String> {
    if password.len() > 512 || zxcvbn(password, &[name, "OpenRAC", "Ratchet", "Clank"]).score() < Score::Three {
        return Err("Choose a stronger password. Use several unrelated words for a score of 3 or more.".into());
    }
    let seed = Zeroizing::new(random::<32>()?);
    let signer = SigningKey::from_bytes(&seed);
    let salt = random::<16>()?;
    let nonce = random::<24>()?;
    let header = format!("{},{PARAMS},{},{}", public(&signer), hex::encode(salt), hex::encode(nonce));
    let aad = format!("openrac-backup-v1|{root}|{header}");
    let sealed = cipher(password, &salt)?
        .encrypt((&nonce).into(), Payload { msg: seed.as_slice(), aad: aad.as_bytes() })
        .map_err(|_| INVALID)?;
    Ok(format!("{header},{}", hex::encode(sealed)))
}

fn authorize(root: &str, record: &str, password: &str, body: &str) -> Result<String> {
    if record.is_empty() {
        return Err("There is no password backup on this account.".into());
    }
    let (header, data) = record.rsplit_once(',').ok_or(INVALID)?;
    let fields: Vec<_> = header.split(',').collect();
    let [key, "argon2id", "19", "65536", "3", "4", salt, nonce] = fields.as_slice() else {
        return Err(INVALID.into());
    };
    let mut salt_bytes = [0u8; 16];
    let mut nonce_bytes = [0u8; 24];
    let mut sealed = [0u8; 48];
    hex::decode_to_slice(salt, &mut salt_bytes).map_err(|_| INVALID)?;
    hex::decode_to_slice(nonce, &mut nonce_bytes).map_err(|_| INVALID)?;
    hex::decode_to_slice(data, &mut sealed).map_err(|_| INVALID)?;
    let aad = format!("openrac-backup-v1|{root}|{header}");
    let seed = Zeroizing::new(
        cipher(password, &salt_bytes)?
            .decrypt((&nonce_bytes).into(), Payload { msg: &sealed, aad: aad.as_bytes() })
            .map_err(|_| PASSWORD)?,
    );
    let signer = SigningKey::from_bytes(seed.as_slice().try_into().map_err(|_| PASSWORD)?);
    if public(&signer) != *key
        || !body.starts_with(&format!("openrac-recovery-v1|{root}|"))
        || !body.ends_with("|password")
    {
        return Err(PASSWORD.into());
    }
    Ok(signed(&signer, body))
}

fn challenge(info: &Info, id: &str, expires: u64, method: &str) -> Result<String> {
    key_bytes(id)?;
    if !info.candidate.is_empty() || info.now < info.blocked {
        return Err("A recovery or cancellation delay is still in effect.".into());
    }
    if expires <= info.now || expires > info.now + 86400 {
        return Err("Make a new recovery request. This one expired.".into());
    }
    Ok(format!("openrac-recovery-v1|{}|{}|{}|{id}|{expires}|{method}", info.root, info.version, info.policy))
}

fn check(hub: &Hub<'_>, text: &str) -> Result<Info> {
    let fields: Vec<_> = text.split('|').collect();
    let ["openrac-recovery-v1", root, _, _, id, expiry, "friends"] = fields.as_slice() else {
        return Err(INVALID.into());
    };
    let info = lookup(hub, root)?;
    if challenge(&info, id, expiry.parse().map_err(|_| INVALID)?, "friends")? != text {
        return Err(INVALID.into());
    }
    Ok(info)
}

pub(super) fn approve(hub: &Hub<'_>, d: &Device, text: &str) -> Result<String> {
    let info = check(hub, text)?;
    let roster = super::read(hub, d, "read", info.now)?;
    if !roster.friends.iter().any(|p| p.root == info.root && p.since + 30 * 86400 <= info.now) {
        return Err("Only a friend of at least 30 days can approve this request.".into());
    }
    Ok(format!("{}{}", d.id(), d.social_sign(text)))
}

fn approvals(body: &str, text: &str) -> Result<String> {
    let invalid = "Paste approvals from three different friends for this request, one per line.";
    let mut keys = std::collections::BTreeSet::new();
    let mut records = Vec::new();
    for record in text.split_whitespace() {
        if records.len() == 3 || record.len() != 192 || !record.is_ascii() {
            return Err(invalid.into());
        }
        let (key, signature) = record.split_at(64);
        if !checked(key, body, signature) || !keys.insert(key_bytes(key)?) {
            return Err(invalid.into());
        }
        records.push(record);
    }
    if records.len() != 3 {
        return Err(invalid.into());
    }
    Ok(records.join(","))
}

fn ready_time(answer: &str, device: &Device) -> Result<u64> {
    let info: Info = super::decode(answer)?;
    if info.root != device.root || info.candidate != device.id() || info.ready <= info.now {
        return Err(INVALID.into());
    }
    Ok(info.ready)
}

/// Persist the candidate *before* submitting. Completion is retryable even if
/// the launcher's connection drops after the hub rotates the active device.
pub(crate) fn recover(hub: &Hub<'_>, file: &Path, req: &Request) -> Result<(View, Option<Device>)> {
    let pending = file.with_extension("pending");
    let mut result = View::default();
    let mut device = if matches!(req.action.as_str(), "password" | "prepare") {
        if pending.exists() {
            return Err("Finish or discard the recovery already started on this device.".into());
        }
        let info = lookup(hub, &req.value)?;
        let d = Device::new(info.root.clone())?;
        let method = if req.action == "password" { "password" } else { "friends" };
        let body = challenge(&info, &d.id(), info.now + 86400, method)?;
        if method == "friends" {
            d.save(&pending, &req.passphrase)?;
            result.output = body;
            return Ok((result, None));
        }
        let approval = authorize(&info.root, &info.backup, &req.password, &body)?;
        d.save(&pending, &req.passphrase)?;
        let answer = hub.ask(&format!("home:{body}|{}|{approval}", d.social_sign(&body)), "")?;
        result.ready = ready_time(&answer, &d)?;
        return Ok((result, None));
    } else {
        Device::unlock(&pending, &req.passphrase).map_err(|_| PENDING)?
    };
    if req.action == "discard" {
        std::fs::remove_file(&pending).map_err(|_| PENDING)?;
        return Ok((result, None));
    }
    if req.action == "submit" {
        let info = check(hub, &req.value)?;
        if info.root != device.root || req.value.split('|').nth(4) != Some(device.id().as_str()) {
            return Err(PENDING.into());
        }
        let approvals = approvals(&req.value, &req.extra)?;
        let answer = hub.ask(&format!("home:{}|{}|{approvals}", req.value, device.social_sign(&req.value)), "")?;
        result.ready = ready_time(&answer, &device)?;
        return Ok((result, None));
    }
    let info = lookup(hub, &device.root)?;
    if !info.candidate.is_empty() {
        if info.candidate != device.id() {
            return Err(PENDING.into());
        }
        if info.now < info.ready {
            result.ready = info.ready;
            return Ok((result, None));
        }
        let body = format!("openrac-finish-v1|{}|{}|{}", info.root, info.version, device.id());
        let reply = hub.ask(&format!("home:{body}|{}", device.social_sign(&body)), "")?;
        let completed: Info = super::decode(&reply)?;
        if completed.root != info.root || !completed.candidate.is_empty() || completed.version <= info.version {
            return Err(INVALID.into());
        }
    }
    if hub.ask(&format!("owner:{}", device.id()), "")? != info.root {
        return Err("Recovery was cancelled or never submitted. Discard this request to try again.".into());
    }
    device.check_path(hub.ask(&format!("certificate:{}", device.id()), "")?, &info.hub)?;
    device.save_player(file, &req.passphrase)?;
    let _ = std::fs::remove_file(&pending);
    result.output = "Your replacement device is active. Set up new recovery methods.".into();
    Ok((result, Some(device)))
}

#[cfg(test)]
mod tests {
    use super::*;
    fn friend(seed: u8, body: &str) -> String {
        let signer = SigningKey::from_bytes(&[seed; 32]);
        format!("{}{}", public(&signer), signed(&signer, body))
    }

    #[test]
    fn password_recovery_waits_the_full_72_hours() {
        delayed("password", true);
    }

    #[test]
    fn wrong_backup_password_cannot_start_recovery() {
        delayed("password", false);
    }

    #[test]
    fn three_friends_can_recover_after_the_full_72_hours() {
        delayed("friends", true);
    }

    #[test]
    fn reusing_one_friends_approval_cannot_start_recovery() {
        delayed("friends", false);
    }

    #[test]
    fn a_friends_signature_is_only_good_for_the_original_request() {
        let trio = [friend(6, "request"), friend(7, "request"), friend(8, "other")];
        assert!(approvals("request", &trio.join("\n")).is_err());
        assert!(approvals("request", &trio[..2].join("\n")).is_err());
    }

    fn delayed(method: &'static str, accepted: bool) {
        use std::{cell::Cell, rc::Rc};
        let start = include_str!("../../tests/friend-certificates.txt").lines().next().unwrap();
        let root = start.split(':').nth(1).unwrap();
        let signer = SigningKey::from_bytes(&[44; 32]);
        let hub_key = public(&signer);
        let password = "cedar-pony-63-SKY-magic!";
        let backup = if method == "password" { create(root, "Nick", password).unwrap() } else { String::new() };
        let now = Rc::new(Cell::new(100u64));
        let clock = now.clone();
        let mut candidate = String::new();
        let mut version = 2;
        let ready = 100 + 72 * 3600;
        let peer = move |request: &str| {
            if let Some(text) = request.strip_prefix("home:openrac-recovery-v1|") {
                assert!(accepted);
                let fields = text.split('|').collect::<Vec<_>>();
                assert_eq!(fields.len(), 8);
                assert_eq!(fields[0], root);
                candidate = fields[3].to_owned();
                let body = format!("openrac-recovery-v1|{root}|2|1|{candidate}|86500|{method}");
                assert!(checked(&candidate, &body, fields[6]));
                if method == "password" {
                    assert!(checked(&backup[..64], &body, fields[7]));
                } else {
                    assert_eq!(fields[7], [6, 7, 8].map(|seed| friend(seed, &body)).join(","));
                }
                version = 3;
            } else if let Some(text) = request.strip_prefix("home:openrac-finish-v1|") {
                assert_eq!(clock.get(), ready);
                assert_eq!(version, 3);
                let body = format!("openrac-finish-v1|{root}|3|{candidate}");
                assert!(checked(&candidate, &body, text.rsplit('|').next().unwrap()));
                version = 4;
            } else if request == format!("owner:{candidate}") {
                assert_eq!(version, 4);
                return Ok(root.to_string());
            } else if request == format!("certificate:{candidate}") {
                let body = format!("openrac-id-v1:{root}:4:replace:{hub_key}:{candidate}:0");
                return Ok(format!("{start}~{body}:{}", signed(&signer, &body)));
            } else {
                assert_eq!(request, format!("home:lookup:{root}"));
            }
            let waiting = version == 3;
            Ok(serde_json::json!({"root":root,"name":"Nick","id":1,"version":version,"policy":1,"revision":1,
                "candidate":if waiting {candidate.as_str()}else{""}, "ready":if waiting{ready}else{0},
                "blocked":0,"recovered":0,"backup":backup,"hub":hub_key,"now":clock.get(),"profile":""})
            .to_string())
        };
        crate::player::hub::with_peer(Box::new(peer), || {
            let dir = tempfile::tempdir().unwrap();
            let vault = dir.path().join("player.key");
            let hub = Hub { host: "home", port: 1 };
            let mut request = Request::default();
            request.value = root.into();
            request.passphrase = "a private new device passphrase".into();
            if method == "friends" {
                request.action = "prepare".into();
                request.value = recover(&hub, &vault, &request).unwrap().0.output;
                request.action = "submit".into();
                let seeds = if accepted { [6, 7, 8] } else { [6, 7, 6] };
                request.extra = seeds.map(|seed| friend(seed, &request.value)).join("\n");
            } else {
                request.action = "password".into();
                request.password = if accepted { password } else { "wrong password" }.into();
            }
            let response = recover(&hub, &vault, &request);
            if !accepted {
                assert!(response.is_err());
                assert!(!vault.exists());
                assert_eq!(vault.with_extension("pending").exists(), method == "friends");
                return;
            }
            assert_eq!(response.unwrap().0.ready, ready);
            request.action = "complete".into();
            now.set(ready - 1);
            assert!(recover(&hub, &vault, &request).unwrap().1.is_none());
            assert!(!vault.exists());
            now.set(ready);
            let device = recover(&hub, &vault, &request).unwrap().1.unwrap();
            assert_eq!(device.root, root);
            assert_eq!(Device::unlock(&vault, &request.passphrase).unwrap().id(), device.id());
            assert!(!vault.with_extension("pending").exists());
            crate::player::boot::forget(&vault);
        });
    }

    #[test]
    fn restricted_password_seed_authenticates_the_account_parameters_and_candidate() {
        let root = "ab".repeat(32);
        let password = "peony-53-huckleberry-circus!62";
        assert!(create(&root, "Bob", "password").is_err());
        let a = create(&root, "Bob", password).unwrap();
        let b = create(&root, "Bob", password).unwrap();
        assert_ne!(a.split(',').nth(6), b.split(',').nth(6));
        let body = format!("openrac-recovery-v1|{root}|3|1|{}|86400|password", "cc".repeat(32));
        let signature = authorize(&root, &a, password, &body).unwrap();
        assert!(checked(&a[..64], &body, &signature));
        assert!(!checked(&root, &body, &signature));
        assert!(authorize(&root, &a, "wrong", &body).is_err());
        assert!(authorize(&root, &a.replace(",65536,", ",1,"), password, &body).is_err());
        assert!(authorize(&"bb".repeat(32), &a, password, &body).is_err());
    }
}

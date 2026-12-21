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
use crate::player::{hub::Hub, key_bytes, public, random, signed, Device, Result};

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
        result.ready = super::decode::<Info>(&answer)?.ready;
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
        let approvals: Vec<_> = req.extra.split_whitespace().collect();
        if approvals.len() != 3 || !approvals.iter().all(|v| v.len() == 192 && v.bytes().all(|b| b.is_ascii_hexdigit()))
        {
            return Err("Paste three separate approvals, one per line.".into());
        }
        let answer =
            hub.ask(&format!("home:{}|{}|{}", req.value, device.social_sign(&req.value), approvals.join(",")), "")?;
        result.ready = super::decode::<Info>(&answer)?.ready;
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
    device.save(file, &req.passphrase)?;
    let _ = std::fs::remove_file(&pending);
    result.output = "Your replacement device is active. Set up new recovery methods.".into();
    Ok((result, Some(device)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::player::checked;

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

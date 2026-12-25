//! The hub checks the author against the live directory at commit. A profile
//! remains readable after the device that published it has been revoked.

use crate::multiplayer::normalize;
use crate::player::{checked, key_bytes, Device, Result};

pub(super) const INVALID: &str = "Invalid or out-of-date home record.";

pub(super) fn command(device: &Device, action: &str, version: u64, value: &str) -> Result<String> {
    if !value.bytes().all(|b| (32..=126).contains(&b) && b != b'|') {
        return Err(INVALID.into());
    }
    let body = format!("openrac-social-v1|{}|{}|{action}|{version}|{value}", device.root, device.id());
    let record = format!("{body}|{}", device.social_sign(&body));
    if record.len() > if matches!(action, "blob" | "receipt" | "pair") { 25000 } else { 4096 } {
        return Err("This list is too large for a home.".into());
    }
    Ok(record)
}

pub(super) fn verify<'a>(signed: &'a str, root: &str) -> Result<(&'a str, u64, &'a str)> {
    let (body, signature) = signed.rsplit_once('|').ok_or(INVALID)?;
    let fields: Vec<_> = body.split('|').collect();
    let ["openrac-social-v1", owner, author, action, version, value] = fields.as_slice() else {
        return Err(INVALID.into());
    };
    let version = version.parse().map_err(|_| INVALID)?;
    if *owner != root || version == 0 || !checked(author, body, signature) {
        return Err(INVALID.into());
    }
    Ok((action, version, value))
}

pub(super) fn endpoints(csv: &str) -> Result<Vec<String>> {
    let mut homes = Vec::new();
    for entry in csv.split(',') {
        let address = normalize(entry)?;
        if homes.len() == 3 || homes.contains(&address) {
            return Err("Choose up to three different homes.".into());
        }
        homes.push(address);
    }
    Ok(homes)
}

pub(super) fn read(signed: &str, root: &str, floor: u64) -> Result<(u64, String, Vec<String>)> {
    key_bytes(root)?;
    if signed.len() > 4096 {
        return Err(INVALID.into());
    }
    let (kind, version, value) = verify(signed, root)?;
    if kind != "profile" || version < floor {
        return Err(INVALID.into());
    }
    let (name, homes) = value.split_once(';').ok_or(INVALID)?;
    let name = String::from_utf8(hex::decode(name).map_err(|_| INVALID)?).map_err(|_| INVALID)?;
    if !(1..=16).contains(&name.len()) || !name.bytes().all(|b| (32..=126).contains(&b)) {
        return Err(INVALID.into());
    }
    Ok((version, name, endpoints(homes)?))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn profile_size_endpoints_and_rollback() {
        let d = Device::new("01".repeat(32)).unwrap();
        let record = command(&d, "profile", 4, "4e69636b;hub:1,[::1]:2,a:3").unwrap();
        let (_, name, homes) = read(&record, &d.root, 4).unwrap();
        assert_eq!(name, "Nick");
        assert_eq!(homes.len(), 3);
        assert!(read(&record, &d.root, 5).is_err());
        assert!(read(&record.replace("hub", "bad"), &d.root, 4).is_err());
        assert!(read(&record, &"02".repeat(32), 0).is_err());
        assert!(endpoints("a:1,a:1").is_err());
        assert!(endpoints("a:1,b:2,c:3,d:4").is_err());
        assert!(command(&d, "profile", 5, &"x".repeat(4096)).is_err());
    }
}

//! The player chooses a ranking hub independently of game and home addresses.
//! Replays require an explicit launcher action. The game can only read ladders.
use super::{history, lookup, profile, Device, Hub, Result, INVALID};
use crate::multiplayer::endpoint;

pub(super) fn check(address: &str, d: &Device) -> Result<u64> {
    let (host, port) = endpoint(address)?;
    let info = lookup(&Hub { host: &host, port }, &d.root)?;
    if info.features & 2 == 0 || info.id == 0 {
        return Err("Choose a ranking hub that knows this player key.".into());
    }
    Ok(info.now)
}

pub(super) fn rank(address: &str, d: &Device, fields: &str) -> Result<String> {
    if fields.len() > 48 || !fields.bytes().all(|b| b == b' ' || b.is_ascii_digit()) {
        return Err(INVALID.into());
    }
    let args =
        fields.split(' ').map(|s| s.parse::<u32>().map_err(|_| INVALID)).collect::<std::result::Result<Vec<_>, _>>()?;
    let [op, id, index, order, start, count] = args[..] else {
        return Err(INVALID.into());
    };
    if !(2..=4).contains(&op)
        || id > i32::MAX as u32
        || index >= 100
        || order > 1
        || start == 0
        || start > i32::MAX as u32
        || !(1..=32).contains(&count)
    {
        return Err(INVALID.into());
    }
    let (host, port) = endpoint(address)?;
    let command = profile::command(d, "rank", check(address, d)?, fields)?;
    let reply = Hub { host: &host, port }.ask(&format!("home:{command}"), "")?;
    let bytes = hex::decode(&reply).map_err(|_| INVALID)?;
    if !valid(&bytes, op, count as usize) {
        return Err(INVALID.into());
    }
    Ok(reply)
}

fn valid(mut data: &[u8], op: u32, limit: usize) -> bool {
    if op == 4 {
        return data.len() == 8;
    }
    if data.len() < 5 {
        return false;
    }
    let n = usize::from(data[4]);
    if op == 2 {
        return n <= 9 && data.len() == 5 + n * 4;
    }
    if n > limit {
        return false;
    }
    data = &data[5..];
    for _ in 0..n {
        if data.len() < 15 {
            return false;
        }
        let length = usize::from(u16::from_be_bytes([data[12], data[13]]));
        if length > 32 || data.len() < 15 + length || !data[14..14 + length].iter().all(|b| (32..=126).contains(b)) {
            return false;
        }
        let values = usize::from(data[14 + length]);
        if values > 9 || data.len() < 15 + length + values * 4 {
            return false;
        }
        data = &data[15 + length + values * 4..];
    }
    data.is_empty()
}

pub(super) fn replay(address: &str, d: &Device) -> Result<String> {
    let now = check(address, d)?;
    let at = std::time::Instant::now();
    let (host, port) = endpoint(address)?;
    let hub = Hub { host: &host, port };
    let (mut stored, mut duplicate, mut refused) = (0, 0, 0);
    for file in history::files() {
        let Some(bytes) = history::receipt(&file) else {
            continue;
        };
        if history::parse(&bytes, &d.root).is_none() {
            continue;
        }
        let command = profile::command(d, "receipt", now + at.elapsed().as_secs(), &hex::encode(bytes))?;
        match hub.ask(&format!("home:{command}"), "")?.as_str() {
            "STORED" => stored += 1,
            "DUPLICATE" => duplicate += 1,
            "REJECTED" | "UNTRUSTED" | "DELETED" | "CONFLICT" => refused += 1,
            _ => return Err(INVALID.into()),
        }
    }
    Ok(format!("{stored} added, {duplicate} already ranked, {refused} refused."))
}

#[test]
fn ladder_pages_have_exact_rows_and_no_trailing_bytes() {
    let mut page = vec![0, 0, 0, 1, 1];
    page.extend([0; 12]);
    page.extend([0, 1, b'A', 1, 0, 0, 0, 1]);
    assert!(valid(&page, 3, 1));
    for n in 0..page.len() {
        assert!(!valid(&page[..n], 3, 1));
    }
    page.push(1);
    assert!(!valid(&page, 3, 1));
    assert!(valid(&[0; 8], 4, 1));
    assert!(!valid(&[0; 8], 2, 1));
}

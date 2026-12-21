//! Bounded game STATUS and hub REGIONS frames. Neither operation logs the player in.

use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};

use super::{endpoint, Result};
use crate::{multiplayer, player::hub, transport};

#[derive(Clone, Debug, Serialize, Deserialize)]
pub(super) struct Status {
    pub name: String,
    pub region: String,
    pub players: u32,
    pub ms: u32,
    pub key: String,
    pub rules: String,
    pub privacy: String,
    pub policy: String,
    pub locked: bool,
    pub hidden: bool,
    pub peers: Vec<String>,
}

const INVALID: &str = "Invalid discovery reply.";

struct Reader<'a>(&'a [u8]);

impl Reader<'_> {
    fn take(&mut self, n: usize) -> Result<&[u8]> {
        let (value, rest) = self.0.split_at_checked(n).ok_or(INVALID)?;
        self.0 = rest;
        Ok(value)
    }

    fn byte(&mut self) -> Result<u8> {
        Ok(self.take(1)?[0])
    }

    fn count(&mut self) -> Result<u32> {
        let n = i32::from_be_bytes(self.take(4)?.try_into().unwrap());
        n.try_into().map_err(|_| INVALID.to_owned())
    }

    fn text(&mut self, max: usize) -> Result<String> {
        let n = i16::from_be_bytes(self.take(2)?.try_into().unwrap());
        if n < -1 || n > max as i16 {
            return Err(INVALID.into());
        }
        let s = std::str::from_utf8(self.take(n.max(0) as usize)?).map_err(|_| INVALID)?;
        if s.chars().any(char::is_control) {
            return Err(INVALID.into());
        }
        Ok(s.to_owned())
    }
}

pub(super) fn probe(address: &str, expected: Option<&str>) -> Result<Status> {
    let (host, port) = endpoint(address)?;
    let (mut stream, key) = transport::discovery(&host, port, expected).map_err(|e| e.to_string())?;
    let start = Instant::now();
    hub::send(&mut stream, &[16, 1]).map_err(|_| "Status unavailable.")?;
    let frame = hub::receive(&mut stream).map_err(|_| "No TLS status reply. Older servers may need an update.")?;
    parse(&frame, key, start.elapsed().as_millis() as u32)
}

fn parse(frame: &[u8], key: String, ms: u32) -> Result<Status> {
    let mut r = Reader(frame);
    if r.take(2)? != [16, 1] {
        return Err(INVALID.into());
    }
    let flags = r.byte()?;
    let players = r.count()?;
    let name = r.text(32)?;
    let region = r.text(5)?;
    let rules = r.text(1024)?;
    let privacy = r.text(1024)?;
    let count = r.byte()?;
    if flags & !3 != 0
        || count > 8
        || !name.is_ascii()
        || region.is_empty()
        || !region.bytes().all(|b| b.is_ascii_uppercase())
        || rules.trim().is_empty()
        || privacy.trim().is_empty()
    {
        return Err(INVALID.into());
    }
    let mut peers = Vec::new();
    for _ in 0..count {
        let peer = r.text(259)?;
        peers.push(super::normalize(&peer)?);
    }
    if !r.0.is_empty() {
        return Err(INVALID.into());
    }
    let policy = crate::sha256_hex(format!("{rules}\0{privacy}").as_bytes());
    Ok(Status {
        name,
        region,
        players,
        ms,
        key,
        rules,
        privacy,
        policy,
        locked: flags & 2 != 0,
        hidden: flags & 1 != 0,
        peers,
    })
}

pub(super) fn regions(server: &str) -> Result<Vec<(String, String)>> {
    let (host, port) = endpoint(server)?;
    let mut stream = transport::connect_tls(&host, port, Duration::from_secs(3)).map_err(|e| e.to_string())?;
    parse_regions(&hub::regions(&mut stream)?, &host)
}

fn parse_regions(frame: &[u8], hub: &str) -> Result<Vec<(String, String)>> {
    let mut r = Reader(frame);
    if r.byte()? != 8 {
        return Err(INVALID.into());
    }
    let count = r.byte()?;
    if count > 32 {
        return Err(INVALID.into());
    }
    let mut rows = Vec::new();
    for _ in 0..count {
        let region = r.text(63)?;
        let host = r.text(253)?;
        let port = r.count()?;
        r.count()?;
        if !multiplayer::is_valid_port(port) || (!host.is_empty() && !multiplayer::is_valid_host(&host)) {
            return Err(INVALID.into());
        }
        rows.push((multiplayer::address(if host.is_empty() { hub } else { &host }, port as u16), region));
    }
    // Old hubs stop here. Never confuse the 17th region with the names trailer.
    if !r.0.is_empty() {
        for (_, label) in &mut rows {
            let name = r.text(32)?;
            if !name.is_empty() {
                *label = name;
            }
        }
    }
    if !r.0.is_empty() {
        return Err(INVALID.into());
    }
    Ok(rows)
}

#[cfg(test)]
pub(super) fn fixture(flags: u8) -> Vec<u8> {
    let mut out = vec![16, 1, flags, 0, 0, 0, 12];
    for s in ["Game", "EU", "Play fair.", "No chat logs."] {
        out.extend((s.len() as i16).to_be_bytes());
        out.extend(s.as_bytes());
    }
    out.push(1);
    out.extend(b"\0\x0a[::1]:7770");
    out
}

#[cfg(test)]
pub(super) fn example(flags: u8) -> Status {
    parse(&fixture(flags), "a".repeat(64), 42).unwrap()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn status_matches_game_policy_and_excludes_short_or_extra_bytes() {
        let reply = example(3);
        assert!(reply.hidden && reply.locked);
        assert_eq!(reply.players, 12);
        assert_eq!(reply.policy, "bf3359918ac1a99b8288b9e70ebc167632138cfb343b161d7291ee4d31406cc1");
        let mut bytes = fixture(0);
        for i in 0..bytes.len() {
            assert!(parse(&bytes[..i], String::new(), 0).is_err());
        }
        bytes.push(0);
        assert!(parse(&bytes, String::new(), 0).is_err());
        assert!(parse(&fixture(4), String::new(), 0).is_err());
    }

    #[test]
    fn all_regions_precede_optional_names() {
        let mut frame = vec![8, 32];
        for i in 1..=32 {
            frame.extend([0, 2, b'C', b'A', 255, 255, 0, 0, 30, i, 0, 0, 0, 10]);
        }
        assert_eq!(parse_regions(&frame, "::1").unwrap()[31], ("[::1]:7712".to_owned(), "CA".to_owned()));
        for _ in 0..32 {
            frame.extend(b"\0\x03LAN");
        }
        assert_eq!(parse_regions(&frame, "test").unwrap()[16].1, "LAN");
        frame[1] = 33;
        assert!(parse_regions(&frame, "test").is_err());
    }
}

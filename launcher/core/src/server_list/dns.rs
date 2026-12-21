//! DNS hints carry no authority. The same bounded DNS message reader handles DNS over HTTPS
//! for an explicitly entered domain and legacy unicast replies to a multicast DNS-SD query.

use std::io::Read;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, UdpSocket};
use std::time::{Duration, Instant};

use super::{normalize, signed, Result};
use crate::multiplayer::{address, is_valid_host};

const SERVICE: &str = "_openrac._tcp.local";
const INVALID: &str = "Invalid DNS reply.";
const MAX: usize = 8192;

fn query(name: &str, kind: u16, id: u16) -> Result<Vec<u8>> {
    let mut packet = Vec::from(id.to_be_bytes());
    packet.extend([if id == 0 { 0 } else { 1 }, 0, 0, 1, 0, 0, 0, 0, 0, 0]);
    for label in name.split('.') {
        if !(1..=63).contains(&label.len()) {
            return Err(INVALID.into());
        }
        packet.push(label.len() as u8);
        packet.extend(label.as_bytes());
    }
    if packet.len() > 266 {
        return Err("Domain too long for the service prefix.".into());
    }
    packet.push(0);
    packet.extend(kind.to_be_bytes());
    packet.extend([0, 1]);
    Ok(packet)
}

struct Reader<'a> {
    data: &'a [u8],
    at: usize,
}
impl<'a> Reader<'a> {
    fn take(&mut self, n: usize) -> Result<&'a [u8]> {
        let bytes = self.data.get(self.at..self.at + n).ok_or(INVALID)?;
        self.at += n;
        Ok(bytes)
    }
    fn word(&mut self) -> Result<u16> {
        Ok(u16::from_be_bytes(self.take(2)?.try_into().unwrap()))
    }
    // A compression pointer only refers back to a previous label. Bound the expansion
    // separately so even a loop through a label and a pointer cannot monopolize the browser.
    fn name(&mut self) -> Result<String> {
        let mut name = String::new();
        let mut back = None;
        for _ in 0..128 {
            let n = self.take(1)?[0] as usize;
            if n == 0 {
                if let Some(at) = back {
                    self.at = at;
                }
                return Ok(name.to_ascii_lowercase());
            }
            if n >= 192 {
                let offset = ((n & 63) << 8) | self.take(1)?[0] as usize;
                if offset < 12 || offset >= self.at - 2 {
                    return Err(INVALID.into());
                }
                back.get_or_insert(self.at);
                self.at = offset;
                continue;
            }
            if n > 63 || name.len() + n + usize::from(!name.is_empty()) > 253 {
                return Err(INVALID.into());
            }
            let label = std::str::from_utf8(self.take(n)?).map_err(|_| INVALID)?;
            if label.contains('.') || label.chars().any(char::is_control) {
                return Err(INVALID.into());
            }
            if !name.is_empty() {
                name.push('.');
            }
            name.push_str(label);
        }
        Err(INVALID.into())
    }
}

#[derive(Default)]
struct Answers {
    instances: Vec<String>,
    services: Vec<(u16, String, String, u16)>,
    addresses: Vec<(String, IpAddr)>,
    txt: Vec<(String, String)>,
}

impl Answers {
    fn parse(&mut self, packet: &[u8], id: u16) -> Result<()> {
        let mut r = Reader { data: packet, at: 0 };
        if packet.len() > MAX || r.word()? != id || r.word()? & 0xfa0f != 0x8000 {
            return Err(INVALID.into());
        }
        let questions = r.word()?;
        let records = usize::from(r.word()?) + usize::from(r.word()?) + usize::from(r.word()?);
        if questions > 4 || records > 128 {
            return Err(INVALID.into());
        }
        for _ in 0..questions {
            r.name()?;
            r.take(4)?;
        }
        for _ in 0..records {
            let owner = r.name()?;
            let kind = r.word()?;
            let class = r.word()? & 0x7fff;
            let ttl = r.take(4)?;
            let n = r.word()? as usize;
            let mut body = Reader { data: packet, at: r.at };
            let bytes = r.take(n)?;
            if class != 1 || ttl == [0; 4] {
                continue;
            }
            match kind {
                12 if owner == SERVICE => {
                    let instance = body.name()?;
                    if body.at == r.at && instance.ends_with(&format!(".{SERVICE}")) {
                        self.instances.push(instance);
                    }
                }
                33 => {
                    let priority = body.word()?;
                    body.word()?;
                    let port = body.word()?;
                    let host = body.name()?;
                    if body.at == r.at && port != 0 && is_valid_host(&host) {
                        self.services.push((priority, owner, host, port));
                    }
                }
                16 => {
                    let mut text = Vec::new();
                    while body.at < r.at {
                        let len = body.take(1)?[0] as usize;
                        text.extend_from_slice(body.take(len)?);
                    }
                    if body.at == r.at {
                        if let Some(value) = std::str::from_utf8(&text).ok().and_then(|s| s.strip_prefix("openrac=")) {
                            if let Ok(target) = normalize(value) {
                                self.txt.push((owner, target));
                            }
                        }
                    }
                }
                1 if n == 4 => {
                    self.addresses.push((owner, IpAddr::V4(Ipv4Addr::from(<[u8; 4]>::try_from(bytes).unwrap()))))
                }
                28 if n == 16 => {
                    self.addresses.push((owner, IpAddr::V6(Ipv6Addr::from(<[u8; 16]>::try_from(bytes).unwrap()))))
                }
                _ => {}
            }
        }
        Ok(())
    }

    fn endpoints(&mut self, domain: Option<&str>) -> Vec<String> {
        let mut result = Vec::new();
        self.services.sort();
        for (_, owner, host, port) in &self.services {
            if let Some(d) = domain {
                if owner == &format!("_openrac._tcp.{d}") {
                    result.push(address(host, *port));
                }
            } else if self.instances.contains(owner) {
                // Some platforms cannot resolve .local via getaddrinfo. Prefer the additional A/AAAA.
                let ip = self.addresses.iter().find(|(name, _)| name == host);
                result.push(address(&ip.map(|(_, addr)| addr.to_string()).unwrap_or_else(|| host.clone()), *port));
            }
        }
        if let Some(d) = domain {
            for (name, target) in &self.txt {
                if name == &format!("_openrac.{d}") {
                    result.push(target.clone());
                }
            }
        }
        result.truncate(32);
        result
    }
}

pub(super) fn lookup(domain: &str) -> Result<Vec<String>> {
    if !is_valid_host(domain) || domain.parse::<IpAddr>().is_ok() {
        return Err("Enter a DNS domain.".into());
    }
    let client = signed::https()?;
    let mut answers = Answers::default();
    for (prefix, kind) in [("_openrac._tcp", 33), ("_openrac", 16)] {
        let packet = query(&format!("{prefix}.{domain}"), kind, 1)?;
        let mut bytes = Vec::new();
        let reply = client
            .post("https://cloudflare-dns.com/dns-query")
            .header("accept", "application/dns-message")
            .header("content-type", "application/dns-message")
            .body(packet)
            .send()
            .and_then(|r| r.error_for_status());
        if let Ok(r) = reply {
            if r.take(MAX as u64 + 1).read_to_end(&mut bytes).is_ok() {
                let mut parsed = Answers::default();
                if parsed.parse(&bytes, 1).is_ok() {
                    answers.services.extend(parsed.services);
                    answers.txt.extend(parsed.txt);
                }
            }
        }
    }
    Ok(answers.endpoints(Some(domain)))
}

pub(super) fn lan() -> Result<Vec<String>> {
    let socket = UdpSocket::bind("0.0.0.0:0").map_err(|e| e.to_string())?;
    let target = "224.0.0.251:5353";
    socket.set_multicast_ttl_v4(255).map_err(|e| e.to_string())?;
    socket.send_to(&query(SERVICE, 12, 0)?, target).map_err(|e| e.to_string())?;
    let mut answers = Answers::default();
    let end = Instant::now() + Duration::from_millis(1250);
    let mut buf = [0; MAX + 1];
    for _ in 0..32 {
        let Some(wait) = end.checked_duration_since(Instant::now()) else { break };
        socket.set_read_timeout(Some(wait)).map_err(|e| e.to_string())?;
        let Ok((len, source)) = socket.recv_from(&mut buf) else { break };
        let mut part = Answers::default();
        if source.port() != 5353 || part.parse(&buf[..len], 0).is_err() {
            continue;
        }
        for instance in part.instances {
            if answers.instances.len() < 32 && !answers.instances.contains(&instance) {
                // A responder may omit SRV from the additional section.
                if !part.services.iter().any(|(_, name, _, _)| name == &instance) {
                    socket.send_to(&query(&instance, 33, 0)?, target).map_err(|e| e.to_string())?;
                }
                answers.instances.push(instance);
            }
        }
        answers.services.extend(part.services);
        answers.addresses.extend(part.addresses);
    }
    Ok(answers.endpoints(None))
}

#[cfg(test)]
mod tests {
    use super::*;
    fn record(owner: &str, kind: u16, data: &[u8]) -> Vec<u8> {
        let mut out = query(owner, kind, 0).unwrap()[12..].to_vec();
        out.extend(30u32.to_be_bytes());
        out.extend((data.len() as u16).to_be_bytes());
        out.extend(data);
        out
    }
    #[test]
    fn compressed_lan_service_needs_an_instance() {
        let mut p = vec![0, 0, 132, 0, 0, 0, 0, 3, 0, 0, 0, 0];
        p.extend(record(SERVICE, 12, b"\x04Game\xc0\x0c"));
        p.extend(record("Game._openrac._tcp.local", 33, b"\0\0\0\0\x1e\x5a\x03box\x05local\0"));
        p.extend(record("box.local", 1, &[192, 168, 0, 5]));
        let mut a = Answers::default();
        a.parse(&p, 0).unwrap();
        assert_eq!(a.endpoints(None), ["192.168.0.5:7770"]);
        a.instances.clear();
        assert!(a.endpoints(None).is_empty());
        for n in 0..p.len() {
            assert!(Answers::default().parse(&p[..n], 0).is_err());
        }
        p[12] = 192;
        p[13] = 12;
        assert!(Answers::default().parse(&p, 0).is_err());
    }
    #[test]
    fn only_requested_txt_and_srv_records() {
        let mut p = vec![0, 1, 129, 128, 0, 0, 0, 2, 0, 0, 0, 0];
        p.extend(record("_openrac.test", 16, b"\x08openrac=\x08box:7770"));
        p.extend(record("_openrac._tcp.test", 33, b"\0\0\0\0\x1e\x5a\x04host\x04test\0"));
        let mut a = Answers::default();
        a.parse(&p, 1).unwrap();
        assert_eq!(a.endpoints(Some("test")), ["host.test:7770", "box:7770"]);
        assert!(a.endpoints(Some("elsewhere")).is_empty());
    }
}

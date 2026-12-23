//! A short TLS 1.3 connection to the selected hub for one launcher operation.
//! The game uses the very same framed ACCOUNT packet over its own TLS connection.

use std::io::{Read, Write};
use std::time::Duration;

use zeroize::Zeroizing;

use super::Result;

pub(super) const BUSY: &str = "Wait a few minutes before trying again.";
pub(super) const OFFLINE: &str = "The hub isn't available. You can still play under your key tag.";
const INVALID: &str = "The hub didn't send a valid reply.";
const HELLO: u8 = 0;
const OFFER: u8 = 6;
const ACCOUNT: u8 = 13;
const IDENTITY: u8 = 8;
const REPLY: u8 = 9;
const CLIENT_KEYS: u8 = 8;
const FEATURE_KEYS: u8 = 128;
const FEATURE_SERVERS: u8 = 64;

pub(crate) struct Hub<'a> {
    pub host: &'a str,
    pub port: u16,
}

#[cfg(test)]
type Reply = Box<dyn FnMut(&str, &str) -> Result<String>>;

/// A reply to a request that sends no password.
#[cfg(test)]
type PlainReply = Box<dyn FnMut(&str) -> Result<String>>;

#[cfg(test)]
std::thread_local! {
    static PEER: std::cell::RefCell<Option<Reply>> = const { std::cell::RefCell::new(None) };
}

#[cfg(test)]
pub(crate) fn with_peer(mut reply: PlainReply, test: impl FnOnce()) {
    with_password_peer(
        Box::new(move |request, password| {
            assert!(password.is_empty());
            reply(request)
        }),
        test,
    );
}

#[cfg(test)]
pub(crate) fn with_password_peer(reply: Reply, test: impl FnOnce()) {
    struct Clear;
    impl Drop for Clear {
        fn drop(&mut self) {
            PEER.set(None);
        }
    }
    let _clear = Clear;
    PEER.set(Some(reply));
    test();
}

impl Hub<'_> {
    pub fn ask(&self, request: &str, password: &str) -> Result<String> {
        #[cfg(test)]
        if let Some(result) = PEER.with_borrow_mut(|peer| peer.as_mut().map(|ask| ask(request, password))) {
            return result;
        }
        let mut stream =
            crate::transport::connect_tls(self.host, self.port, Duration::from_secs(5)).map_err(|_| OFFLINE)?;
        exchange(&mut stream, request, password)
    }
}

fn string(data: &mut Vec<u8>, text: &str) -> Result<()> {
    let length = i16::try_from(text.len()).map_err(|_| INVALID)?;
    data.extend(if length == 0 { -1i16 } else { length }.to_be_bytes());
    data.extend(text.as_bytes());
    Ok(())
}

pub(crate) fn send(stream: &mut impl Write, frame: &[u8]) -> Result<()> {
    stream
        .write_all(&(frame.len() as u32).to_be_bytes())
        .and_then(|_| stream.write_all(frame))
        .and_then(|_| stream.flush())
        .map_err(|_| OFFLINE.into())
}

pub(crate) fn receive(stream: &mut impl Read) -> Result<Vec<u8>> {
    receive_bounded(stream, 8192)
}

fn receive_bounded(stream: &mut impl Read, max: usize) -> Result<Vec<u8>> {
    let mut length = [0; 4];
    stream.read_exact(&mut length).map_err(|_| OFFLINE)?;
    let size = u32::from_be_bytes(length) as usize;
    if !(1..=max).contains(&size) {
        return Err(INVALID.into());
    }
    let mut frame = vec![0; size];
    stream.read_exact(&mut frame).map_err(|_| OFFLINE)?;
    Ok(frame)
}

/// REGIONS is also available on older hubs, before account authentication.
pub(crate) fn regions(stream: &mut (impl Read + Write)) -> Result<Vec<u8>> {
    let offer = introduce(stream)?;
    if offer & FEATURE_SERVERS == 0 {
        return Err("This address is a game server. Add it by address.".into());
    }
    let mut request = vec![8];
    string(&mut request, "rac3-60-1")?;
    send(stream, &request)?;
    receive_bounded(stream, 16384)
}

fn introduce(stream: &mut (impl Read + Write)) -> Result<u8> {
    let mut hello = vec![HELLO];
    string(&mut hello, "launcher-1")?;
    string(&mut hello, "Player")?;
    hello.push(CLIENT_KEYS);
    // The rest of the trailer, so a hub that requires a mod declaration admits the launcher: relay
    // protocol 0 (it relays nothing), no build, unknown disc, no width, and no mods.
    hello.extend_from_slice(&[0, 0]);
    string(&mut hello, "")?;
    hello.extend_from_slice(&[0, 0]);
    string(&mut hello, "none")?;
    send(stream, &hello)?;
    let greeting = receive(stream)?;
    let offer = receive(stream)?;
    if greeting.len() != 5 || greeting[0] != HELLO || offer.len() < 14 || offer[0] != OFFER {
        return Err(INVALID.into());
    }
    Ok(offer[13])
}

fn exchange(stream: &mut (impl Read + Write), request: &str, password: &str) -> Result<String> {
    if introduce(stream)? & (FEATURE_KEYS | FEATURE_SERVERS) != FEATURE_KEYS | FEATURE_SERVERS {
        return Err("This hub needs an update to use player keys.".into());
    }
    let mut frame = Zeroizing::new(vec![ACCOUNT, IDENTITY]);
    string(&mut frame, request)?;
    string(&mut frame, password)?;
    send(stream, &frame)?;
    drop(frame);
    // Newer hubs can put a single MOTD between the offer and our answer.
    let limit = if request.starts_with("home:") { 32771 } else { 8192 };
    let mut answer = receive_bounded(stream, limit)?;
    if answer.starts_with(&[10, 3]) {
        answer = receive_bounded(stream, limit)?;
    }
    if answer.len() < 4 || answer[..2] != [ACCOUNT, REPLY] {
        return Err(INVALID.into());
    }
    let length = i16::from_be_bytes([answer[2], answer[3]]);
    if length.max(0) as usize != answer.len() - 4 || length < -1 {
        return Err(INVALID.into());
    }
    let code = std::str::from_utf8(&answer[4..]).map_err(|_| INVALID)?;
    match code {
        "quota" => Err("That list is full, or an invitation is already pending. Wait before sending more.".into()),
        "home" => Err("Check each home address and ask your hub which mirrors it supports.".into()),
        "quorum" => Err("Choose five friends of at least 30 days. Three different approvals are required.".into()),
        "wait" => Err("A recovery or cancellation delay is still in effect.".into()),
        "missing" if request.starts_with("home:") => Err("Player or invitation not found.".into()),
        "expired" if request.starts_with("home:") => Err("This request expired. Refresh and check your clock.".into()),
        "invalid" if request.starts_with("home:") => {
            Err("The home refused this request. Check its address and version.".into())
        }
        "password" => Err("Check the name, including capitals, and password.".into()),
        "expired" if request.starts_with("web:") => Err("That code expired. Get a new one on the website.".into()),
        "stale" => Err("Another device changed your account. Refresh and try again.".into()),
        "owner" | "linked" => Err("This device can't make that change.".into()),
        "depth" => Err("Link from an earlier device or use your recovery words.".into()),
        "expired" => Err("Make a new code on the device you're linking.".into()),
        "cooldown" => Err("You can change your name once every 30 days.".into()),
        "busy" => Err(BUSY.into()),
        "invalid" => Err("Check the name or device code and try again.".into()),
        "taken" | "close" if request.starts_with("apply:") => {
            Err("That name is taken or too close to another name.".into())
        }
        _ => Ok(code.to_owned()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    #[derive(Default)]
    struct Peer {
        replies: Cursor<Vec<u8>>,
        sent: Vec<u8>,
    }
    impl Read for Peer {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            self.replies.read(buf)
        }
    }
    impl Write for Peer {
        fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
            self.sent.write(buf)
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }
    #[test]
    fn the_hub_offer_precedes_a_framed_directory_request() {
        let mut peer = Peer::default();
        send(peer.replies.get_mut(), &[0; 5]).unwrap();
        let mut offer = [0; 22];
        offer[0] = OFFER;
        offer[13] = FEATURE_SERVERS | FEATURE_KEYS;
        send(peer.replies.get_mut(), &offer).unwrap();
        send(peer.replies.get_mut(), &[ACCOUNT, REPLY, 0, 4, b'f', b'r', b'e', b'e']).unwrap();
        assert_eq!(exchange(&mut peer, "check:41", "").unwrap(), "free");
        let mut sent = Cursor::new(peer.sent);
        let hello = receive(&mut sent).unwrap();
        let mut trailer = vec![CLIENT_KEYS, 0, 0];
        string(&mut trailer, "").unwrap();
        trailer.extend_from_slice(&[0, 0]);
        string(&mut trailer, "none").unwrap();
        assert_eq!(hello.first(), Some(&HELLO));
        assert!(hello.ends_with(&trailer));
        let mut expected = vec![ACCOUNT, IDENTITY];
        string(&mut expected, "check:41").unwrap();
        string(&mut expected, "").unwrap();
        assert_eq!(receive(&mut sent).unwrap(), expected);
    }

    #[test]
    fn no_credentials_to_a_legacy_hub() {
        let mut peer = Peer::default();
        send(peer.replies.get_mut(), &[0; 5]).unwrap();
        send(peer.replies.get_mut(), &[OFFER; 22]).unwrap();
        assert!(exchange(&mut peer, "apply:test", "old password").is_err());
        assert!(!peer.sent.windows(12).any(|s| s == b"old password"));
        assert!(receive(&mut Cursor::new(u32::MAX.to_be_bytes())).is_err());
    }
}

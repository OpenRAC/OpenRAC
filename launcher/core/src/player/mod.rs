//! Player identities. Only public records cross the game pipe. Recovery material lives
//! just long enough to certify a device and is never part of the saved device.

use bip39::{Language, Mnemonic};
use ed25519_dalek::{Signature, Signer, SigningKey, VerifyingKey};
use hmac::{Hmac, KeyInit, Mac};
use sha2::{Digest, Sha256};
use zeroize::Zeroizing;

mod account;
pub(crate) mod boot;
#[cfg(target_os = "android")]
pub use boot::platform::BOOT;
#[cfg(any(target_os = "macos", target_os = "linux"))]
pub use boot::session_process;
pub(crate) mod hub;
mod pipe;
mod system;
mod vault;
#[cfg(target_os = "android")]
pub use system::platform::VAULT;

pub use account::{Player, Request, View};
pub use pipe::{GameSigner, REQUEST, SIGNER_ENV};

pub type Result<T> = std::result::Result<T, String>;

pub(crate) fn random<const N: usize>() -> Result<[u8; N]> {
    let mut bytes = [0; N];
    getrandom::fill(&mut bytes).map_err(|_| "This device could not make a new key.")?;
    Ok(bytes)
}

pub(crate) fn public(key: &SigningKey) -> String {
    hex::encode(key.verifying_key().as_bytes())
}

pub(crate) fn signed(key: &SigningKey, body: &str) -> String {
    hex::encode(key.sign(body.as_bytes()).to_bytes())
}

fn digest(text: &str) -> String {
    hex::encode(Sha256::digest(text.as_bytes()))
}

pub(crate) fn key_bytes(value: &str) -> Result<[u8; 32]> {
    let mut bytes = [0; 32];
    hex::decode_to_slice(value, &mut bytes).map_err(|_| "Invalid public key.")?;
    Ok(bytes)
}

pub(crate) fn checked(key: &str, text: &str, signature: &str) -> bool {
    let Ok(bytes) = key_bytes(key) else { return false };
    let Ok(key) = VerifyingKey::from_bytes(&bytes) else { return false };
    let mut sig = [0; 64];
    hex::decode_to_slice(signature, &mut sig).is_ok()
        && key.verify_strict(text.as_bytes(), &Signature::from_bytes(&sig)).is_ok()
}

/// Signed changes are ordered per account. Work covers the exact name and version.
fn event(key: &SigningKey, root: &str, version: u64, kind: &str, value: &str) -> String {
    let prefix = format!("openrac-id-v1:{root}:{version}:{kind}:{}:{value}:", public(key));
    let mut work = 0u64;
    if matches!(kind, "start" | "claim" | "migrate") {
        let sha = Sha256::new_with_prefix(prefix.as_bytes());
        loop {
            let hash = sha.clone().chain_update(work.to_string()).finalize();
            if hash[0] == 0 && hash[1] == 0 && hash[2] == 0 {
                break;
            }
            work += 1;
        }
    }
    let body = format!("{prefix}{work}");
    format!("{body}:{}", signed(key, &body))
}

pub struct Setup {
    words: Mnemonic,
    pub positions: [usize; 3],
}

impl Setup {
    pub fn new() -> Result<Self> {
        let words =
            Mnemonic::from_entropy(&*Zeroizing::new(random::<32>()?)).map_err(|_| "Could not make recovery words.")?;
        let mut positions = [0; 3];
        for i in 0..3 {
            loop {
                let [byte] = random()?;
                let pos = usize::from(byte % 24) + 1;
                if byte < 240 && !positions[..i].contains(&pos) {
                    positions[i] = pos;
                    break;
                }
            }
        }
        positions.sort();
        Ok(Self { words, positions })
    }

    pub fn words(&self) -> Vec<&'static str> {
        self.words.words().collect()
    }

    /// The page asks first, so that a slip shows beside the words and not after the passphrase.
    pub fn check(&self, answers: &[String]) -> Result<()> {
        let words = self.words();
        if answers.len() != 3
            || self.positions.iter().zip(answers).any(|(&p, a)| words[p - 1] != a.trim().to_ascii_lowercase())
        {
            return Err("Check the three words against your paper.".into());
        }
        Ok(())
    }

    pub fn confirm(&self, answers: &[String], extra: &str) -> Result<Device> {
        self.check(answers)?;
        let root = recovery_key(&self.words, extra);
        let mut device = Device::new(public(&root))?;
        device.certificate = event(&root, &device.root, 1, "start", &device.id());
        Ok(device)
    }
}

fn parse_words(text: &str) -> Result<Mnemonic> {
    let fail = "Check the 24 words and their order.";
    if text.split_whitespace().count() != 24 {
        return Err(fail.into());
    }
    Mnemonic::parse_in(Language::English, text).map_err(|_| fail.into())
}

fn recovery_key(words: &Mnemonic, extra: &str) -> SigningKey {
    let seed = Zeroizing::new(words.to_seed(extra));
    SigningKey::from_bytes(seed[..32].try_into().unwrap())
}

#[derive(Clone)]
pub struct Device {
    key: SigningKey,
    pub root: String,
    certificate: String,
}

impl Device {
    pub(crate) fn new(root: String) -> Result<Self> {
        Ok(Self { key: SigningKey::from_bytes(&Zeroizing::new(random()?)), root, certificate: String::new() })
    }

    #[cfg(test)]
    pub(crate) fn fixture_key(&mut self, byte: u8) {
        self.key = SigningKey::from_bytes(&[byte; 32]);
    }
    pub fn id(&self) -> String {
        public(&self.key)
    }

    /// Check the approvals before sealing them. Only a server's current
    /// directory can grant names, stats and an up-to-date revocation check.
    fn set_certificate(&mut self, path: String) -> Result<()> {
        self.check_path(path, "")
    }

    /// A delayed grant is valid only for the ordering key of the authenticated hub.
    pub(crate) fn check_path(&mut self, path: String, hub: &str) -> Result<()> {
        Self::verify_path(&path, hub, &self.root, &self.id())?;
        self.certificate = path;
        Ok(())
    }

    pub(crate) fn verify_path(path: &str, hub: &str, owner: &str, expected: &str) -> Result<()> {
        let invalid = "The device approvals didn't match this account.";
        if path.is_empty() || path.len() > 7168 {
            return Err(invalid.into());
        }
        let mut device = "";
        let mut version = 0;
        for (i, record) in path.split('~').enumerate() {
            let (body, sig) = record.rsplit_once(':').ok_or(invalid)?;
            let fields: Vec<_> = body.split(':').collect();
            let ["openrac-id-v1", root, revision, kind, author, next, work] = fields.as_slice() else {
                return Err(invalid.into());
            };
            let revision = revision.parse::<u64>().map_err(|_| invalid)?;
            let authorized = match *kind {
                "start" => i == 0 && revision == 1 && author == root && digest(body).starts_with("000000"),
                "recover" => i == 1 && author == root,
                "replace" => i == 1 && !hub.is_empty() && *author == hub,
                "link" => i > 0 && *author == device,
                _ => false,
            };
            if !authorized
                || *root != owner
                || revision <= version
                || work.parse::<u64>().is_err()
                || key_bytes(next).is_err()
                || next == root
                || !checked(author, body, sig)
            {
                return Err(invalid.into());
            }
            device = next;
            version = revision;
        }
        if device != expected {
            return Err(invalid.into());
        }
        Ok(())
    }

    pub(crate) fn social_sign(&self, message: &str) -> String {
        signed(&self.key, message)
    }

    pub(crate) fn start_record(&self) -> &str {
        self.certificate.split('~').next().unwrap_or_default()
    }

    /// A move never exports the mnemonic or signs an arbitrary request.
    pub(crate) fn route(
        &self,
        words: &str,
        extra: &str,
        version: u64,
        hub: &str,
        address: &str,
        register: bool,
    ) -> Result<(String, String)> {
        let key = recovery_key(&parse_words(words)?, extra);
        if public(&key) != self.root {
            return Err("The recovery words do not match this player.".into());
        }
        let body = format!("openrac-route-v1|{}|{version}|{hub}|{}|{address}", self.root, self.id());
        let start = if register && self.certificate.contains('~') {
            event(&key, &self.root, 1, "start", &self.id())
        } else {
            self.start_record().to_owned()
        };
        Ok((format!("{body}|{}", signed(&key, &body)), start))
    }

    pub(crate) fn storage_key(&self) -> Zeroizing<[u8; 32]> {
        let mut mac = Hmac::<Sha256>::new_from_slice(self.key.as_bytes()).expect("HMAC accepts a 32-byte key");
        mac.update(b"openrac-local-social-v1");
        Zeroizing::new(mac.finalize().into_bytes().into())
    }

    pub fn pair_code(&self) -> String {
        digest(&format!("openrac-pair-v1:{}", self.id()))[..12].to_owned()
    }

    /// A game may ask only for a fresh login, never for a profile or name signature.
    pub fn answer(&self, role: &str, challenge: &str, install: &str, replace: bool, now: u64) -> Result<String> {
        let invalid = "Could not check the server's login request.";
        if challenge.len() > 340 || !matches!(role, "HUB" | "GAME") || !crate::multiplayer::is_valid_key(install) {
            return Err(invalid.into());
        }
        let fields = challenge.split(':').collect::<Vec<_>>();
        let ["openrac-challenge-v1", service, server, nonce, time, sig] = fields.as_slice() else {
            return Err(invalid.into());
        };
        let (body, _) = challenge.rsplit_once(':').ok_or(invalid)?;
        if *service != role
            || key_bytes(nonce).is_err()
            || time.parse::<u64>().map_err(|_| invalid)?.abs_diff(now) > 60
            || !checked(server, body, sig)
        {
            return Err(invalid.into());
        }
        let mut mac = Hmac::<Sha256>::new_from_slice(install.as_bytes()).map_err(|_| invalid)?;
        mac.update(server.as_bytes());
        let scoped = hex::encode(mac.finalize().into_bytes());
        let data = format!("{}:{}:{scoped}:{}", self.root, self.id(), u8::from(replace));
        let message = format!("openrac-login-v1:{challenge}:{data}:{}", digest(&self.certificate));
        Ok(format!("{data}:{}:{}", signed(&self.key, &message), self.certificate))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_linked_device_checks_the_entire_signed_approval_path() {
        let start = include_str!("start.txt").trim();
        let root = start.split(':').nth(1).unwrap();
        let first = SigningKey::from_bytes(&[11; 32]);
        let mut phone = Device::new(root.into()).unwrap();
        let link = event(&first, root, 3, "link", &phone.id());
        let path = format!("{start}~{link}");
        phone.set_certificate(path.clone()).unwrap();
        assert!(phone.set_certificate(link).is_err());
        assert!(phone.set_certificate(path.replace(":3:", ":4:")).is_err());
        let paper = SigningKey::from_bytes(&[1; 32]);
        let reset = event(&paper, root, 5, "recover", &phone.id());
        phone.set_certificate(format!("{start}~{reset}")).unwrap();
        assert!(Device::new(root.into()).unwrap().set_certificate(path).is_err());
    }

    #[test]
    fn different_device_keys_and_link_codes() {
        let a = Device::new(String::new()).unwrap();
        let b = Device::new(String::new()).unwrap();
        assert_ne!(a.id(), b.id());
        assert_ne!(a.pair_code(), b.pair_code());
        assert_eq!(a.pair_code().len(), 12);
    }

    #[test]
    fn checksum_and_extra_passphrase() {
        let setup = Setup::new().unwrap();
        let phrase = setup.words().join(" ");
        assert!(parse_words(&phrase).unwrap() == setup.words);
        assert_ne!(public(&recovery_key(&setup.words, "")), public(&recovery_key(&setup.words, "phrase")));
        assert!(parse_words(&vec!["abandon"; 24].join(" ")).is_err());
        assert!(setup.confirm(&[], "").is_err());
        assert!(setup.positions.windows(2).all(|p| p[0] < p[1]));
    }

    #[test]
    fn login_only_signs_a_fresh_server_challenge() {
        let server = SigningKey::from_bytes(&[1; 32]);
        let device = Device::new("ab".repeat(32)).unwrap();
        let body = format!("openrac-challenge-v1:GAME:{}:{}:100", public(&server), "ef".repeat(32));
        let challenge = format!("{body}:{}", signed(&server, &body));
        let install = "dd".repeat(16);
        let answer = device.answer("GAME", &challenge, &install, false, 101).unwrap();
        let fields = answer.splitn(6, ':').collect::<Vec<_>>();
        let text = format!("openrac-login-v1:{challenge}:{}:{}", fields[..4].join(":"), digest(fields[5]));
        assert!(checked(&device.id(), &text, fields[4]));
        assert!(!answer.contains(&install));
        assert!(device.answer("HUB", &challenge, &install, false, 101).is_err());
        assert!(device.answer("GAME", &challenge, &install, false, 161).is_err());
        assert!(device.answer("GAME", &challenge.replace(":100:", ":99:"), &install, false, 101).is_err());
    }
}

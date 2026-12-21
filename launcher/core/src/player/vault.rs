//! The launcher has no system credential store. The passphrase unlocks just this
//! process. Write only authenticated ciphertext, even in temporary files.

use std::io::Write;
use std::path::Path;

use argon2::{Algorithm, Argon2, Params, Version};
use chacha20poly1305::{aead::Aead, KeyInit, XChaCha20Poly1305};
use ed25519_dalek::SigningKey;
use zeroize::Zeroizing;

use super::{key_bytes, random, Device, Result};

const MAGIC: &[u8] = b"ORACKEY1";
const INVALID: &str = "Check your passphrase and player key file.";
const IO: &str = "Could not save your player key. Check the launcher folder.";

fn cipher(passphrase: &str, salt: &[u8]) -> Result<XChaCha20Poly1305> {
    let mut key = Zeroizing::new([0u8; 32]);
    let params = Params::new(64 * 1024, 3, 1, None).map_err(|_| INVALID)?;
    Argon2::new(Algorithm::Argon2id, Version::V0x13, params)
        .hash_password_into(passphrase.as_bytes(), salt, &mut *key)
        .map_err(|_| INVALID)?;
    Ok(XChaCha20Poly1305::new((&*key).into()))
}

impl Device {
    pub fn save(&self, path: &Path, passphrase: &str) -> Result<()> {
        if passphrase.trim().chars().count() < 12 {
            return Err("Choose a passphrase with at least 12 characters.".into());
        }
        let parent = path.parent().ok_or(IO)?;
        std::fs::create_dir_all(parent).map_err(|_| IO)?;
        let salt = random::<16>()?;
        let nonce = random::<24>()?;
        let mut plain = Zeroizing::new(Vec::with_capacity(64 + self.certificate.len()));
        plain.extend(self.key.as_bytes());
        plain.extend(key_bytes(&self.root)?);
        plain.extend(self.certificate.as_bytes());
        let sealed = cipher(passphrase, &salt)?.encrypt((&nonce).into(), plain.as_slice()).map_err(|_| IO)?;
        let mut file = tempfile::NamedTempFile::new_in(parent).map_err(|_| IO)?;
        for bytes in [MAGIC, &salt, &nonce, &sealed] {
            file.write_all(bytes).map_err(|_| IO)?;
        }
        file.as_file().sync_all().map_err(|_| IO)?;
        file.persist(path).map_err(|_| IO)?;
        Ok(())
    }

    pub fn unlock(path: &Path, passphrase: &str) -> Result<Self> {
        let bytes = std::fs::read(path).map_err(|_| INVALID)?;
        if !(128..=8192).contains(&bytes.len()) || !bytes.starts_with(MAGIC) {
            return Err(INVALID.into());
        }
        let plain = Zeroizing::new(
            cipher(passphrase, &bytes[8..24])?.decrypt((&bytes[24..48]).into(), &bytes[48..]).map_err(|_| INVALID)?,
        );
        let key = SigningKey::from_bytes(plain[..32].try_into().map_err(|_| INVALID)?);
        let root = hex::encode(&plain[32..64]);
        let certificate = std::str::from_utf8(&plain[64..]).map_err(|_| INVALID)?.to_owned();
        Ok(Self { key, root, certificate })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_the_passphrase_opens_an_intact_file() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("player.key");
        let device = Device::new("ee".repeat(32)).unwrap();
        let phrase = "test-only passphrase";
        device.save(&path, phrase).unwrap();
        let mut bytes = std::fs::read(&path).unwrap();
        assert!(!bytes.windows(32).any(|b| b == device.key.as_bytes()));
        assert_eq!(Device::unlock(&path, phrase).unwrap().id(), device.id());
        assert!(Device::unlock(&path, "wrong").is_err());
        bytes[60] ^= 1;
        std::fs::write(&path, bytes).unwrap();
        assert!(Device::unlock(&path, phrase).is_err());
    }
}

impl Device {
    /// Keep the cosmetic profile beside this device's encrypted key, isolated from other accounts.
    pub(super) fn career_path(&self, vault: &Path) -> std::path::PathBuf {
        vault.with_extension(format!("{}.rac3", self.id()))
    }

    /// Seal only the game's 256 opaque career bytes. Derivation and storage stay inside the launcher.
    pub(super) fn career(&self, vault: &Path, request: &str) -> Result<String> {
        use hmac::{Hmac, KeyInit as _, Mac};
        use sha2::Sha256;

        let path = self.career_path(vault);
        let mut mac = Hmac::<Sha256>::new_from_slice(self.key.as_bytes()).map_err(|_| IO)?;
        mac.update(b"openrac-rac3-career-v1");
        mac.update(self.root.as_bytes());
        let key = Zeroizing::new(<[u8; 32]>::from(mac.finalize().into_bytes()));
        let cipher = XChaCha20Poly1305::new((&*key).into());
        if request == "read" {
            let bytes = match std::fs::read(path) {
                Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok("empty".into()),
                Ok(data) if data.len() == 24 + 256 + 16 => data,
                _ => return Err(INVALID.into()),
            };
            let plain = cipher.decrypt((&bytes[..24]).into(), &bytes[24..]).map_err(|_| INVALID)?;
            return Ok(hex::encode(plain));
        }
        let mut bytes = [0; 256];
        hex::decode_to_slice(request, &mut bytes).map_err(|_| INVALID)?;
        let nonce = random::<24>()?;
        let sealed = cipher.encrypt((&nonce).into(), &bytes[..]).map_err(|_| IO)?;
        let mut file = tempfile::NamedTempFile::new_in(path.parent().ok_or(IO)?).map_err(|_| IO)?;
        file.write_all(&nonce).and_then(|_| file.write_all(&sealed)).map_err(|_| IO)?;
        file.as_file().sync_all().map_err(|_| IO)?;
        file.persist(path).map_err(|_| IO)?;
        Ok("saved".into())
    }
}

#[test]
fn career_round_trip_through_the_private_game_pipe() {
    let dir = tempfile::tempdir().unwrap();
    let vault = dir.path().join("player.key");
    let device = std::sync::Arc::new(Device::new("aa".repeat(32)).unwrap());
    let mut game = super::GameSigner::new(std::sync::Arc::downgrade(&device), "", false, Default::default());
    game.vault = vault.clone();
    assert_eq!(game.answer("openrac-sign CAREER read"), "empty");
    let bytes = "5a".repeat(256);
    assert_eq!(game.answer(&format!("openrac-sign CAREER {bytes}")), "saved");
    assert_eq!(game.answer("openrac-sign CAREER 00"), "refused");
    assert_eq!(game.answer("openrac-sign CAREER read"), bytes);
    let path = device.career_path(&vault);
    let mut file = std::fs::read(&path).unwrap();
    assert!(!file.windows(32).any(|part| part == [0x5a; 32]));
    file[30] ^= 1;
    std::fs::write(path, file).unwrap();
    assert_eq!(game.answer("openrac-sign CAREER read"), "refused");
}

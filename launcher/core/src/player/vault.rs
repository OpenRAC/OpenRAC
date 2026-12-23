//! The encrypted file is also the fallback when device storage is unavailable.

use std::io::Write;
use std::path::Path;

use argon2::{Algorithm, Argon2, Params, Version};
use chacha20poly1305::{aead::Aead, KeyInit, XChaCha20Poly1305};
use ed25519_dalek::SigningKey;
use zeroize::Zeroizing;

use super::{boot, key_bytes, random, Device, Result};

const MAGIC: &[u8] = b"ORACKEY1";
const INVALID: &str = "Check your passphrase and player key file.";
const IO: &str = "Could not save your player key. Check the launcher folder.";

fn derive(passphrase: &str, salt: &[u8]) -> Result<Zeroizing<[u8; 32]>> {
    let mut key = Zeroizing::new([0u8; 32]);
    let params = Params::new(64 * 1024, 3, 1, None).map_err(|_| INVALID)?;
    Argon2::new(Algorithm::Argon2id, Version::V0x13, params)
        .hash_password_into(passphrase.as_bytes(), salt, &mut *key)
        .map_err(|_| INVALID)?;
    Ok(key)
}

impl Device {
    pub fn save(&self, path: &Path, passphrase: &str) -> Result<()> {
        self.seal(path, passphrase).map(|_| ())
    }

    pub(crate) fn save_player(&self, path: &Path, passphrase: &str) -> Result<()> {
        boot::forget(path);
        let secret = self.seal(path, passphrase)?;
        boot::remember(path, &secret);
        Ok(())
    }

    pub(super) fn seal(&self, path: &Path, passphrase: &str) -> Result<boot::Secret> {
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
        let secret = derive(passphrase, &salt)?;
        let sealed =
            XChaCha20Poly1305::new((&*secret).into()).encrypt((&nonce).into(), plain.as_slice()).map_err(|_| IO)?;
        let mut file = tempfile::NamedTempFile::new_in(parent).map_err(|_| IO)?;
        for bytes in [MAGIC, &salt, &nonce, &sealed] {
            file.write_all(bytes).map_err(|_| IO)?;
        }
        file.as_file().sync_all().map_err(|_| IO)?;
        file.persist(path).map_err(|_| IO)?;
        Ok(secret)
    }

    pub fn unlock(path: &Path, passphrase: &str) -> Result<Self> {
        let bytes = Self::read_sealed(path)?;
        Self::decrypt(&bytes, &derive(passphrase, &bytes[8..24])?)
    }

    fn read_sealed(path: &Path) -> Result<Vec<u8>> {
        if std::fs::metadata(path).map_err(|_| INVALID)?.len() > 8192 {
            return Err(INVALID.into());
        }
        let bytes = std::fs::read(path).map_err(|_| INVALID)?;
        if !(128..=8192).contains(&bytes.len()) || !bytes.starts_with(MAGIC) {
            return Err(INVALID.into());
        }
        Ok(bytes)
    }

    pub(super) fn resume(path: &Path) -> Option<Self> {
        let secret = boot::load(path)?;
        Self::decrypt(&Self::read_sealed(path).ok()?, &secret).ok()
    }

    pub(super) fn open(path: &Path, passphrase: Option<&str>, remember: bool) -> Result<Self> {
        let bytes = Self::read_sealed(path)?;
        let secret = match passphrase {
            Some(phrase) => derive(phrase, &bytes[8..24])?,
            None => Zeroizing::new(super::system::load(path)?.as_slice().try_into().map_err(|_| INVALID)?),
        };
        let device = Self::decrypt(&bytes, &secret)?;
        if remember {
            super::system::remember(path, &secret[..])?;
        } else if passphrase.is_some() {
            boot::remember(path, &secret);
        }
        Ok(device)
    }

    fn decrypt(bytes: &[u8], secret: &boot::Secret) -> Result<Self> {
        let plain = Zeroizing::new(
            XChaCha20Poly1305::new((&**secret).into())
                .decrypt((&bytes[24..48]).into(), &bytes[48..])
                .map_err(|_| INVALID)?,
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

    #[cfg(any(target_os = "macos", windows, target_os = "linux"))]
    #[test]
    fn a_new_launcher_can_resume_only_the_same_file_until_lock() {
        let folder = tempfile::tempdir().unwrap();
        let file = folder.path().join("player.key");
        let d = Device::new("ab".repeat(32)).unwrap();
        d.save_player(&file, "a fresh device phrase").unwrap();
        let mut player = crate::player::Player::default();
        let request = |action: &str| serde_json::from_value(serde_json::json!({"action":action})).unwrap();
        player.run(&file, "home", 1, request("state")).unwrap();
        assert!(player.unlocked());
        assert_eq!(Device::resume(&file).unwrap().id(), d.id());
        let bytes = std::fs::read(&file).unwrap();
        assert_eq!(std::fs::read_dir(folder.path()).unwrap().count(), 1);
        let secret = boot::load(&file).unwrap();
        assert!(!bytes.windows(32).any(|v| v == d.key.as_bytes() || v == &secret[..]));
        let mut altered = bytes.clone();
        altered[88] ^= 1;
        std::fs::write(&file, altered).unwrap();
        assert!(Device::resume(&file).is_none());
        std::fs::write(&file, bytes).unwrap();
        player.run(&file, "home", 1, request("lock")).unwrap();
        assert!(Device::resume(&file).is_none());
    }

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
    pub(crate) fn career_path(&self, vault: &Path) -> std::path::PathBuf {
        vault.with_extension(format!("{}.rac3", self.id()))
    }

    /// Seal only the game's 256 opaque career bytes. Derivation and storage stay inside the launcher.
    pub(crate) fn career(&self, vault: &Path, request: &str) -> Result<String> {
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

//! OS protection for the key of one encrypted file. The passphrase stays independent.
use super::Result;
use std::path::Path;
use zeroize::Zeroizing;

const ERROR: &str = "Device storage is unavailable. Unlock with your passphrase.";
type Secret = Zeroizing<Vec<u8>>;

pub(super) fn label() -> &'static str {
    if cfg!(target_os = "macos") {
        "Keychain"
    } else if cfg!(windows) {
        "Windows DPAPI"
    } else if cfg!(target_os = "android") {
        "Android Keystore"
    } else if cfg!(target_os = "linux") {
        if Path::new("/.flatpak-info").exists() {
            "Flatpak Secret portal"
        } else {
            "Secret Service"
        }
    } else {
        ""
    }
}

pub(super) fn slot(path: &Path) -> Result<String> {
    if std::fs::metadata(path).map_err(|_| ERROR)?.len() > 8192 {
        return Err(ERROR.into());
    }
    let bytes = std::fs::read(path).map_err(|_| ERROR)?;
    if !(128..=8192).contains(&bytes.len()) {
        return Err(ERROR.into());
    }
    Ok(crate::sha256_hex(&bytes))
}

pub(super) fn remember(path: &Path, key: &[u8]) -> Result<()> {
    let id = slot(path)?;
    let sealed = platform::protect(&id, key).ok_or(ERROR)?;
    if sealed.len() > 4096 {
        return Err(ERROR.into());
    }
    let mut file = tempfile::NamedTempFile::new_in(path.parent().ok_or(ERROR)?).map_err(|_| ERROR)?;
    use std::io::Write;
    file.write_all(id.as_bytes()).and_then(|_| file.write_all(&sealed)).map_err(|_| ERROR)?;
    file.as_file().sync_all().map_err(|_| ERROR)?;
    file.persist(path.with_extension("vault")).map_err(|_| ERROR)?;
    Ok(())
}

fn record(path: &Path) -> Result<(String, Vec<u8>)> {
    let id = slot(path)?;
    let file = path.with_extension("vault");
    if std::fs::metadata(&file).map_err(|_| ERROR)?.len() > 4160 {
        return Err(ERROR.into());
    }
    let bytes = std::fs::read(file).map_err(|_| ERROR)?;
    if !bytes.starts_with(id.as_bytes()) {
        return Err(ERROR.into());
    }
    Ok((id, bytes[64..].to_vec()))
}

pub(super) fn saved(path: &Path) -> bool {
    record(path).is_ok()
}

pub(super) fn load(path: &Path) -> Result<Secret> {
    let (id, data) = record(path)?;
    platform::open(&id, &data).filter(|k| k.len() == 32).ok_or_else(|| ERROR.into())
}

pub(super) fn forget(path: &Path) -> Result<()> {
    let (id, _) = record(path)?;
    platform::remove(&id).ok_or(ERROR)?;
    std::fs::remove_file(path.with_extension("vault")).map_err(|_| ERROR.into())
}

#[cfg(target_os = "macos")]
mod platform {
    use super::*;
    use security_framework::passwords::{delete_generic_password, get_generic_password, set_generic_password};
    const SERVICE: &str = "dev.openrac.launcher.player";
    pub fn protect(id: &str, key: &[u8]) -> Option<Vec<u8>> {
        set_generic_password(SERVICE, id, key).ok()?;
        Some(Vec::new())
    }
    pub fn open(id: &str, _: &[u8]) -> Option<Secret> {
        get_generic_password(SERVICE, id).ok().map(Zeroizing::new)
    }
    pub fn remove(id: &str) -> Option<()> {
        delete_generic_password(SERVICE, id).ok()
    }
}

#[cfg(windows)]
mod platform {
    use super::*;
    use windows_sys::Win32::{Foundation::LocalFree, Security::Cryptography::*};
    fn crypt(input: &[u8], encrypt: bool) -> Option<Secret> {
        let source = CRYPT_INTEGER_BLOB { cbData: input.len().try_into().ok()?, pbData: input.as_ptr().cast_mut() };
        let mut out = CRYPT_INTEGER_BLOB { cbData: 0, pbData: std::ptr::null_mut() };
        // DPAPI allocates the returned buffer. Copy it once and clear it before LocalFree.
        unsafe {
            use std::ptr::{null, null_mut};
            let success = if encrypt {
                CryptProtectData(&source, null(), null(), null(), null(), CRYPTPROTECT_UI_FORBIDDEN, &mut out)
            } else {
                CryptUnprotectData(&source, null_mut(), null(), null(), null(), CRYPTPROTECT_UI_FORBIDDEN, &mut out)
            };
            if success == 0 || out.pbData.is_null() {
                return None;
            }
            let bytes = std::slice::from_raw_parts_mut(out.pbData, out.cbData as usize);
            let data = Zeroizing::new(bytes.to_vec());
            zeroize::Zeroize::zeroize(bytes);
            LocalFree(out.pbData.cast());
            Some(data)
        }
    }
    pub fn protect(_: &str, key: &[u8]) -> Option<Vec<u8>> {
        Some(crypt(key, true)?.to_vec())
    }
    pub fn open(_: &str, data: &[u8]) -> Option<Secret> {
        crypt(data, false)
    }
    pub fn remove(_: &str) -> Option<()> {
        Some(())
    }
}

#[cfg(target_os = "linux")]
mod platform {
    use super::*;
    use chacha20poly1305::{
        aead::{Aead, Payload},
        KeyInit, XChaCha20Poly1305,
    };
    use std::io::{Read, Write};
    use std::process::{Command, Stdio};

    fn flatpak() -> bool {
        Path::new("/.flatpak-info").exists()
    }

    // The portal writes a per-application secret to a private descriptor.
    fn portal() -> Option<XChaCha20Poly1305> {
        use std::os::unix::net::UnixStream;
        use zbus::zvariant::{Fd, OwnedObjectPath, Value};
        let bus = zbus::blocking::Connection::session().ok()?;
        let proxy = zbus::blocking::Proxy::new(
            &bus,
            "org.freedesktop.portal.Desktop",
            "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.Secret",
        )
        .ok()?;
        let (reader, writer) = UnixStream::pair().ok()?;
        reader.set_read_timeout(Some(std::time::Duration::from_secs(30))).ok()?;
        let options = std::collections::HashMap::<&str, Value>::new();
        let _: OwnedObjectPath = proxy.call("RetrieveSecret", &(Fd::from(&writer), options)).ok()?;
        drop(writer);
        let mut bytes = Zeroizing::new(Vec::with_capacity(1025));
        reader.take(1025).read_to_end(&mut bytes).ok()?;
        if !(32..=1024).contains(&bytes.len()) {
            return None;
        }
        use sha2::{Digest, Sha256};
        let key = Zeroizing::new(<[u8; 32]>::from(Sha256::digest(&bytes[..])));
        Some(XChaCha20Poly1305::new((&*key).into()))
    }

    // libsecret's helper reads the secret on stdin. No secret is a process argument.
    fn service(op: &str, id: &str) -> Command {
        let mut cmd = Command::new("secret-tool");
        cmd.arg(op);
        if op == "store" {
            cmd.arg("--label=OpenRAC player key");
        }
        cmd.args(["application", "dev.openrac.launcher", "file", id]).stderr(Stdio::null());
        cmd
    }
    pub fn protect(id: &str, key: &[u8]) -> Option<Vec<u8>> {
        if flatpak() {
            let nonce = crate::player::random::<24>().ok()?;
            let encrypted = portal()?.encrypt((&nonce).into(), Payload { msg: key, aad: id.as_bytes() }).ok()?;
            return Some([nonce.as_slice(), &encrypted].concat());
        }
        let mut child = service("store", id).stdin(Stdio::piped()).spawn().ok()?;
        let written = child.stdin.take()?.write_all(Zeroizing::new(hex::encode(key)).as_bytes());
        let status = child.wait().ok()?;
        written.ok()?;
        status.success().then(Vec::new)
    }
    pub fn open(id: &str, data: &[u8]) -> Option<Secret> {
        if flatpak() {
            let (nonce, msg) = data.split_at_checked(24)?;
            return portal()?.decrypt(nonce.into(), Payload { msg, aad: id.as_bytes() }).ok().map(Zeroizing::new);
        }
        let output = service("lookup", id).output().ok()?;
        let text = Zeroizing::new(output.stdout);
        if !output.status.success() || text.len() > 66 {
            return None;
        }
        hex::decode(std::str::from_utf8(&text).ok()?.trim()).ok().map(Zeroizing::new)
    }
    pub fn remove(id: &str) -> Option<()> {
        (flatpak() || service("clear", id).status().ok()?.success()).then_some(())
    }
}

#[cfg(target_os = "android")]
pub(crate) mod platform {
    use super::*;
    pub type Handler = Box<dyn Fn(bool, &[u8]) -> Option<Vec<u8>> + Send + Sync>;
    pub static VAULT: std::sync::OnceLock<Handler> = std::sync::OnceLock::new();
    pub fn protect(_: &str, key: &[u8]) -> Option<Vec<u8>> {
        VAULT.get()?(true, key)
    }
    pub fn open(_: &str, data: &[u8]) -> Option<Secret> {
        VAULT.get()?(false, data).map(Zeroizing::new)
    }
    pub fn remove(_: &str) -> Option<()> {
        Some(())
    }
}

#[cfg(not(any(target_os = "android", target_os = "linux", target_os = "macos", windows)))]
mod platform {
    use super::*;
    pub fn protect(_: &str, _: &[u8]) -> Option<Vec<u8>> {
        None
    }
    pub fn open(_: &str, _: &[u8]) -> Option<Secret> {
        None
    }
    pub fn remove(_: &str) -> Option<()> {
        None
    }
}

#[test]
fn another_key_file_cannot_reuse_device_storage() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("player.key");
    std::fs::write(&path, [1; 128]).unwrap();
    let marker = slot(&path).unwrap();
    std::fs::write(path.with_extension("vault"), marker).unwrap();
    assert!(saved(&path));
    std::fs::write(&path, [2; 128]).unwrap();
    assert!(!saved(&path));
    assert!(load(&path).is_err());
}

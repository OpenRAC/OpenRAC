//! Cache only the file's unlock secret. Never cache the signing key, words or passphrase.
use std::path::Path;

use super::system;
use zeroize::Zeroizing;

#[cfg(any(target_os = "macos", target_os = "linux"))]
mod session;
#[cfg(any(target_os = "macos", target_os = "linux"))]
pub use session::session_process;

pub(super) type Secret = Zeroizing<[u8; 32]>;

pub(super) fn remember(path: &Path, secret: &Secret) {
    if let Ok(id) = system::slot(path) {
        #[cfg(not(target_os = "macos"))]
        platform::store(&id, secret);
        #[cfg(target_os = "linux")]
        if platform::load(&id).is_some() {
            return;
        }
        #[cfg(any(target_os = "macos", target_os = "linux"))]
        let _ = session::store(&id, secret);
    }
}

pub(super) fn load(path: &Path) -> Option<Secret> {
    let id = system::slot(path).ok()?;
    #[cfg(not(target_os = "macos"))]
    if let Some(key) = platform::load(&id) {
        return Some(key);
    }
    #[cfg(any(target_os = "macos", target_os = "linux"))]
    return session::load(&id);
    #[cfg(not(any(target_os = "macos", target_os = "linux")))]
    None
}

pub(crate) fn forget(path: &Path) {
    if let Ok(id) = system::slot(path) {
        #[cfg(not(target_os = "macos"))]
        platform::remove(&id);
        #[cfg(any(target_os = "macos", target_os = "linux"))]
        session::remove(&id);
    }
}

#[cfg(target_os = "linux")]
mod platform {
    use super::*;
    use libc::{c_long, syscall, SYS_add_key, SYS_keyctl};
    use std::ffi::CString;

    // The kernel's per-UID keyring outlives a process but has no persistent backing store.
    const USER_RING: c_long = -4;
    const UNLINK: c_long = 9;
    const SEARCH: c_long = 10;
    const READ: c_long = 11;

    fn name(id: &str) -> CString {
        CString::new(format!("openrac-player:{id}")).unwrap()
    }

    fn find(id: &str) -> Option<c_long> {
        // The description and type are NUL-terminated for the duration of the call.
        let key = unsafe { syscall(SYS_keyctl, SEARCH, USER_RING, c"user".as_ptr(), name(id).as_ptr(), 0 as c_long) };
        (key > 0).then_some(key)
    }

    pub fn store(id: &str, key: &Secret) {
        // add_key copies exactly 32 bytes. Use the memory helper if this keyring is disabled.
        unsafe {
            syscall(SYS_add_key, c"user".as_ptr(), name(id).as_ptr(), key.as_ptr(), key.len(), USER_RING);
        }
    }

    pub fn load(id: &str) -> Option<Secret> {
        let mut secret = Zeroizing::new([0; 32]);
        let key = find(id)?;
        // Reject short or truncated values, even though decryption also authenticates the file.
        let size = unsafe { syscall(SYS_keyctl, READ, key, secret.as_mut_ptr(), secret.len(), 0 as c_long) };
        (size == 32).then_some(secret)
    }

    pub fn remove(id: &str) {
        if let Some(key) = find(id) {
            unsafe {
                syscall(SYS_keyctl, UNLINK, key, USER_RING, 0 as c_long, 0 as c_long);
            }
        }
    }
}

#[cfg(windows)]
mod platform {
    use super::*;
    use windows_sys::Win32::Security::Credentials::*;

    fn name(id: &str) -> Vec<u16> {
        format!("OpenRAC/Player/{id}").encode_utf16().chain(Some(0)).collect()
    }

    pub fn store(id: &str, key: &Secret) {
        let mut name = name(id);
        let credential = CREDENTIALW {
            Type: CRED_TYPE_GENERIC,
            TargetName: name.as_mut_ptr(),
            CredentialBlobSize: 32,
            CredentialBlob: key.as_ptr().cast_mut(),
            Persist: CRED_PERSIST_SESSION,
            ..Default::default()
        };
        // Both buffers remain alive until Windows copies the session credential.
        unsafe {
            CredWriteW(&credential, 0);
        }
    }

    pub fn load(id: &str) -> Option<Secret> {
        let mut p = std::ptr::null_mut();
        // CredReadW supplies the allocation and its length. Copy only a session credential.
        unsafe {
            if CredReadW(name(id).as_ptr(), CRED_TYPE_GENERIC, 0, &mut p) == 0 {
                return None;
            }
            let mut result = None;
            if (*p).Persist == CRED_PERSIST_SESSION && (*p).CredentialBlobSize == 32 && !(*p).CredentialBlob.is_null() {
                let mut key = Zeroizing::new([0; 32]);
                let bytes = std::slice::from_raw_parts_mut((*p).CredentialBlob, 32);
                key.copy_from_slice(bytes);
                zeroize::Zeroize::zeroize(bytes);
                result = Some(key);
            }
            CredFree(p.cast());
            result
        }
    }

    pub fn remove(id: &str) {
        unsafe {
            CredDeleteW(name(id).as_ptr(), CRED_TYPE_GENERIC, 0);
        }
    }
}

#[cfg(target_os = "android")]
pub(super) mod platform {
    use super::*;
    pub type Handler = Box<dyn Fn(&str, &str, &[u8]) -> Option<Vec<u8>> + Send + Sync>;
    pub static BOOT: std::sync::OnceLock<Handler> = std::sync::OnceLock::new();

    pub fn store(id: &str, key: &Secret) {
        if let Some(call) = BOOT.get() {
            call("store", id, &key[..]);
        }
    }
    pub fn load(id: &str) -> Option<Secret> {
        let data = Zeroizing::new(BOOT.get()?("load", id, &[])?);
        Some(Zeroizing::new(data.as_slice().try_into().ok()?))
    }
    pub fn remove(id: &str) {
        if let Some(call) = BOOT.get() {
            call("remove", id, &[]);
        }
    }
}

#[cfg(not(any(target_os = "linux", target_os = "android", target_os = "macos", windows)))]
mod platform {
    use super::*;
    pub fn store(_: &str, _: &Secret) {}
    pub fn load(_: &str) -> Option<Secret> {
        None
    }
    pub fn remove(_: &str) {}
}

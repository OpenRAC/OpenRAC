//! The launcher owns setup, approval and recovery. The page receives public state
//! and the single setup response containing the words.

use std::path::Path;
use std::sync::Arc;
use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};

use super::hub::{Hub, OFFLINE};
use super::{digest, event, key_bytes, parse_words, public, recovery_key, signed, Device, Result, Setup};

pub(super) fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs()
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Request {
    action: String,
    #[serde(default)]
    value: String,
    #[serde(default)]
    answers: Vec<String>,
    #[serde(default)]
    passphrase: String,
    #[serde(default)]
    extra: String,
    #[serde(default)]
    password: String,
}

impl Request {
    pub fn refresh_social(&self) -> bool {
        matches!(self.action.as_str(), "refresh" | "unlock" | "confirm" | "recover" | "finish" | "cancel")
    }
}

impl Drop for Request {
    fn drop(&mut self) {
        use zeroize::Zeroize;
        self.passphrase.zeroize();
        self.extra.zeroize();
        self.password.zeroize();
        self.value.zeroize();
        self.answers.zeroize();
    }
}

#[derive(Default, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct View {
    state: &'static str,
    tag: String,
    device: String,
    name: String,
    devices: Vec<String>,
    version: u64,
    words: Vec<&'static str>,
    positions: Vec<usize>,
    message: String,
    code: String,
    ready: u64,
    blocked: u64,
    recovered: u64,
    replace: bool,
}

#[derive(Default)]
pub struct Player {
    setup: Option<Setup>,
    linking: Option<Device>,
    active: Option<Arc<Device>>,
    vault: std::path::PathBuf,
    social: Arc<std::sync::Mutex<crate::social::Session>>,
    view: View,
    hub: String,
}

fn name_hex(name: &str) -> Result<String> {
    if !(1..=16).contains(&name.len()) || name.trim() != name || !name.bytes().all(|b| (32..=126).contains(&b)) {
        return Err("Use 1 to 16 game characters. Leave spaces off both ends.".into());
    }
    Ok(hex::encode(name))
}

fn status(text: &str, device: &Device) -> Result<View> {
    let invalid = "The hub didn't send a valid profile.";
    let parts: Vec<_> = text.split(':').collect();
    let ["ok", version, name, devices, recovered, ready, blocked] = parts.as_slice() else {
        return Err(match text {
            "deleted" => "This account was deleted.",
            "missing" => "Check your recovery words, extra passphrase and hub.",
            _ => invalid,
        }
        .into());
    };
    let name = String::from_utf8(hex::decode(name).map_err(|_| invalid)?).map_err(|_| invalid)?;
    if !name.is_empty() {
        name_hex(&name)?;
    }
    let devices = devices.split(',').map(str::to_string).collect::<Vec<_>>();
    if devices.len() > 16 || devices.iter().any(|d| key_bytes(d).is_err()) {
        return Err(invalid.into());
    }
    let number = |s: &str| s.parse::<u64>().map_err(|_| invalid.to_owned());
    let id = device.id();
    let active = devices.contains(&id);
    Ok(View {
        state: if active { "active" } else { "revoked" },
        tag: device.root[..4].to_uppercase(),
        device: id,
        devices,
        name,
        version: number(version)?,
        ready: number(ready)?,
        blocked: number(blocked)?,
        recovered: number(recovered)?,
        ..View::default()
    })
}

impl Player {
    fn activate(&mut self, device: Device, file: &Path, phrase: &str) -> Result<()> {
        device.save(file, phrase)?;
        self.local(device);
        Ok(())
    }

    fn local(&mut self, device: Device) {
        self.view = View {
            state: "active",
            tag: device.root[..4].to_uppercase(),
            device: device.id(),
            version: 1,
            ..View::default()
        };
        self.social = Arc::default();
        self.active = Some(Arc::new(device));
        self.setup = None;
        self.linking = None;
    }

    fn device(&self) -> Result<&Device> {
        self.active.as_deref().ok_or_else(|| "Unlock your player key first.".into())
    }

    fn refresh(&mut self, hub: &Hub, file: &Path) -> Result<()> {
        let device = self.device()?;
        let mut reply = hub.ask(&format!("status:{}", device.root), "")?;
        if reply == "missing" && !device.certificate.is_empty() && !device.certificate.contains('~') {
            reply = hub.ask(&format!("apply:{}", device.certificate), "")?;
        }
        if reply == "deleted" {
            self.active = None;
            self.view.state = "revoked";
            self.view.message = "This account was deleted.".into();
            return Ok(());
        }
        let current = status(&reply, device)?;
        let pending = file.with_extension("claim");
        let mut current = current;
        current.replace = self.view.replace;
        if current.state == "revoked" {
            self.active = None;
        } else if let Ok(text) = std::fs::read_to_string(&pending) {
            if let Some((target, record)) = text.split_once('\n') {
                if target == self.hub
                    && record.starts_with(&format!("openrac-id-v1:{}:{}:claim:", device.root, current.version + 1))
                {
                    match hub.ask(&format!("apply:{record}"), "") {
                        Ok(reply) => current = status(&reply, device)?,
                        Err(e) if e == OFFLINE => return Err(e),
                        Err(e) => current.message = e,
                    }
                }
                if target == self.hub {
                    let _ = std::fs::remove_file(pending);
                }
            }
        }
        self.view = current;
        Ok(())
    }

    /// A key is usable only after the word check, recovery, or an existing device's approval.
    pub fn signer(&mut self, install: &str) -> Option<super::GameSigner> {
        let device = Arc::downgrade(self.active.as_ref()?);
        let replace = std::mem::take(&mut self.view.replace);
        let mut signer = super::GameSigner::new(device, install, replace, self.social.clone());
        signer.vault = self.vault.clone();
        Some(signer)
    }

    /// Only the launcher can begin recovery or reveal a list key. The game has
    /// a separate, smaller vocabulary even when it shares this device.
    pub fn social(
        &mut self,
        file: &Path,
        host: &str,
        port: u16,
        request: crate::social::Request,
    ) -> Result<crate::social::View> {
        let hub = Hub { host, port };
        if matches!(request.action.as_str(), "password" | "prepare" | "submit" | "complete" | "discard") {
            let (result, replacement) = crate::social::recover(&hub, file, &request)?;
            if let Some(device) = replacement {
                self.local(device);
                self.hub = crate::multiplayer::address(host, port);
                self.sync(&hub, file);
            }
            return Ok(result);
        }
        if self.hub != crate::multiplayer::address(host, port) {
            return Err("Refresh your player key on the selected hub first.".into());
        }
        let device = self.device()?;
        let result = self.social.lock().map_err(|_| "Restart the launcher.")?.run(&hub, device, file, &request);
        if let Ok(view) = &result {
            self.view.ready = view.ready;
            self.view.blocked = view.blocked;
            self.view.recovered = view.recovered;
        } else if request.action == "poll" {
            self.sync(&hub, file);
        }
        result
    }

    pub fn unlocked(&self) -> bool {
        self.active.is_some()
    }

    /// All hub work is called on a blocking worker. Never include the request in diagnostics.
    pub fn run(&mut self, file: &Path, host: &str, port: u16, request: Request) -> Result<View> {
        self.vault = file.to_owned();
        let hub = Hub { host, port };
        let address = crate::multiplayer::address(host, port);
        let action = request.action.as_str();
        let value = request.value.as_str();
        if self.view.state.is_empty() {
            self.view.state = if file.is_file() { "locked" } else { "guest" };
        }
        if self.hub != address {
            self.social = Arc::default();
            self.hub = address;
            self.view.name.clear();
            self.view.version = 1;
        }
        match action {
            "state" => {}
            "lock" => {
                self.active = None;
                self.setup = None;
                self.linking = None;
                self.view = View { state: if file.is_file() { "locked" } else { "guest" }, ..View::default() };
            }
            "create" if self.view.state == "guest" => {
                let setup = Setup::new()?;
                let result = View {
                    words: setup.words(),
                    positions: setup.positions.to_vec(),
                    state: "setup",
                    ..View::default()
                };
                self.setup = Some(setup);
                return Ok(result);
            }
            "confirm" if self.view.state == "guest" => {
                let setup = self.setup.as_ref().ok_or("Start setup again.")?;
                let device = setup.confirm(&request.answers, &request.extra)?;
                self.activate(device, file, &request.passphrase)?;
                self.sync(&hub, file);
            }
            "unlock" => {
                self.local(Device::unlock(file, &request.passphrase)?);
                self.sync(&hub, file);
            }
            "refresh" if self.active.is_some() => self.sync(&hub, file),
            "refresh" => {}
            "check" => {
                let mut result = self.view.clone();
                result.message =
                    match hub.ask(&format!("check:{}:{}", name_hex(value)?, self.device()?.root), "")?.as_str() {
                        "free" => "Free",
                        "taken" => "Taken",
                        "close" => "Too close to a taken name",
                        _ => "Choose another name",
                    }
                    .into();
                return Ok(result);
            }
            "recover" => {
                let key = recovery_key(&parse_words(value)?, &request.extra);
                let root = public(&key);
                let mut device = Device::new(root.clone())?;
                let view = status(&hub.ask(&format!("status:{root}"), "")?, &device)?;
                let record = event(&key, &root, view.version + 1, "recover", &device.id());
                let previous = view.devices.first().ok_or("No linked device found.")?;
                let path = hub.ask(&format!("certificate:{previous}"), "")?;
                let start = path.split('~').next().unwrap_or_default();
                device.set_certificate(format!("{start}~{record}"))?;
                // Make sure the replacement can be saved before revoking the old keys.
                let folder = file.parent().ok_or("No launcher folder.")?;
                std::fs::create_dir_all(folder).map_err(|_| "Could not open the launcher folder.")?;
                let temp = tempfile::NamedTempFile::new_in(folder)
                    .map_err(|_| "Could not save your new player key.")?
                    .into_temp_path();
                device.save(&temp, &request.passphrase)?;
                let reply = hub.ask(&format!("apply:{record}"), "")?;
                let recovered = status(&reply, &device)?;
                if recovered.state != "active" {
                    return Err("The hub didn't confirm your new device.".into());
                }
                // The staged file already contains the new authenticated ciphertext.
                temp.persist(file).map_err(|_| "Could not save your new key. Recover again with your paper.")?;
                self.local(device);
                self.view = recovered;
            }
            "pair" if self.view.state == "guest" || self.view.state == "revoked" => {
                let device = Device::new(String::new())?;
                let body = format!("{}:{}", device.id(), now());
                let sig = signed(&device.key, &format!("openrac-pair-v1:{body}"));
                let code = hub.ask(&format!("pair:{body}:{sig}"), "")?;
                if code != device.pair_code() {
                    return Err("The device code didn't match.".into());
                }
                self.view.code = code;
                self.linking = Some(device);
            }
            "finish" => {
                let mut device = self.linking.clone().ok_or("Make another code.")?;
                let root = hub.ask(&format!("owner:{}", device.id()), "")?;
                if root.is_empty() {
                    return Err("Approve the code on your other device first.".into());
                }
                key_bytes(&root)?;
                device.root = root;
                let path = hub.ask(&format!("certificate:{}", device.id()), "")?;
                if path.contains(":replace:") {
                    let authority = crate::social::authority(&hub, &device.root)?;
                    device.check_path(path, &authority)?;
                } else {
                    device.set_certificate(path)?;
                }
                let current = status(&hub.ask(&format!("status:{}", device.root), "")?, &device)?;
                if current.state != "active" {
                    return Err("The device link wasn't approved.".into());
                }
                self.activate(device, file, &request.passphrase)?;
                self.view = current;
            }
            "replace" => self.view.replace = value == "yes",
            "link" | "revoke" | "delete" | "claim" | "migrate" | "cancel" => {
                if action == "cancel" {
                    self.refresh(&hub, file)?;
                }
                let device = self.device()?;
                let arg = match action {
                    "link" => {
                        let code = value.trim().to_ascii_lowercase();
                        if code.len() != 12 || !code.bytes().all(|b| b.is_ascii_hexdigit()) {
                            return Err("Check the 12 characters in the code.".into());
                        }
                        let key = hub.ask(&format!("find:{code}"), "")?;
                        key_bytes(&key)?;
                        if !digest(&format!("openrac-pair-v1:{key}")).starts_with(&code) {
                            return Err("The device code didn't match.".into());
                        }
                        key
                    }
                    "revoke" => {
                        key_bytes(value)?;
                        value.to_owned()
                    }
                    "claim" | "migrate" => name_hex(value)?,
                    _ => String::new(),
                };
                let record = event(&device.key, &device.root, self.view.version + 1, action, &arg);
                let password = if action == "migrate" { request.password.as_str() } else { "" };
                match hub.ask(&format!("apply:{record}"), password) {
                    Ok(reply) if action == "delete" && reply == "deleted" => {
                        let profile = device.career_path(file);
                        crate::social::forget_local(file, &device.id());
                        self.active = None;
                        self.view = View {
                            state: "guest",
                            message: "Your account was deleted. Its name stays reserved for 30 days.".into(),
                            ..View::default()
                        };
                        std::fs::remove_file(file)
                            .map_err(|_| "Your account was deleted. Couldn't remove this device's encrypted file.")?;
                        if let Err(error) = std::fs::remove_file(profile) {
                            if error.kind() != std::io::ErrorKind::NotFound {
                                return Err("Your account was deleted. Couldn't remove the local career copy.".into());
                            }
                        }
                    }
                    Ok(reply) => self.view = status(&reply, device)?,
                    Err(e) if action == "claim" && e == OFFLINE => {
                        std::fs::write(file.with_extension("claim"), format!("{}\n{record}", self.hub))
                            .map_err(|_| "Could not save your signed name request.")?;
                        self.view.message =
                            "Your name will be requested when the hub returns. You can play under your key tag.".into();
                    }
                    Err(e) => return Err(e),
                }
            }
            _ => return Err("This action isn't available now.".into()),
        }
        Ok(self.view.clone())
    }

    fn sync(&mut self, hub: &Hub, file: &Path) {
        if let Err(message) = self.refresh(hub, file) {
            self.view.message = message;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recovery_wait_and_cancel_state() {
        let device = Device::new("ab".repeat(32)).unwrap();
        let record = format!("ok:7:4e69636b:{}:0:259200:0", device.id());
        let current = status(&record, &device).unwrap();
        assert_eq!(current.ready, 259200);
        assert_eq!(current.name, "Nick");
        let cancelled = status(&record.replace("259200:0", "0:604800"), &device).unwrap();
        assert_eq!(cancelled.ready, 0);
        assert_eq!(cancelled.blocked, 604800);
        assert_eq!(status(&record.replace(&device.id(), &"bb".repeat(32)), &device).unwrap().state, "revoked");
    }

    fn game_request(server: &ed25519_dalek::SigningKey) -> String {
        let body = format!(
            "openrac-challenge-v1:GAME:{}:{}:{}",
            public(server),
            hex::encode(super::super::random::<32>().unwrap()),
            now()
        );
        format!("openrac-sign GAME {body}:{}", signed(server, &body))
    }

    #[test]
    fn replacement_needs_consent_for_that_server_once_and_lock_ends_signing() {
        let mut player = Player::default();
        player.local(Device::new("aa".repeat(32)).unwrap());
        let mut signer = player.signer(&"11".repeat(16)).unwrap().with_prompt(|_, answer| answer(true));
        let one = ed25519_dalek::SigningKey::from_bytes(&[3; 32]);
        let other = ed25519_dalek::SigningKey::from_bytes(&[4; 32]);
        let conflict = "openrac-sign CONFLICT GAME";
        assert_eq!(signer.answer(conflict), "refused");
        assert_eq!(signer.answer(&game_request(&one)).split(':').nth(3), Some("0"));
        assert_eq!(signer.answer(conflict), "asked");
        assert_eq!(signer.answer(&game_request(&other)).split(':').nth(3), Some("0"));
        assert_eq!(signer.answer(&game_request(&one)).split(':').nth(3), Some("1"));
        assert_eq!(signer.answer(&game_request(&one)).split(':').nth(3), Some("0"));
        player.active = None;
        assert_eq!(signer.answer(&game_request(&one)), "refused");
    }

    #[cfg(unix)]
    #[test]
    fn only_the_game_reads_the_pipe_reply() {
        use crate::actions::Plan;
        use crate::jobs::{Event, Jobs};
        use std::sync::mpsc;
        use std::time::Duration;

        let mut player = Player::default();
        let device = Device::new("ab".repeat(32)).unwrap();
        let server = ed25519_dalek::SigningKey::from_bytes(&[6; 32]);
        let script = format!(
            r#"test "$OPENRAC_SIGNER" = pipe || exit 1
            echo '{}' >&2
            read -r proof || exit 2
            case "$proof" in '{}:{}:'*) exit 0 ;; *) exit 3 ;; esac"#,
            game_request(&server),
            device.root,
            device.id()
        );
        player.local(device);
        let plan = Plan {
            title: "game".into(),
            program: "/bin/sh".into(),
            args: vec!["-c".into(), script],
            cwd: std::env::temp_dir(),
            detached: false,
            env: vec![],
            output: None,
        };
        let (tx, rx) = mpsc::channel();
        let jobs = Jobs::default();
        let running = jobs
            .start_with_signer(&plan, None, player.signer(&"ab".repeat(16)), move |event| {
                let _ = tx.send(event);
            })
            .unwrap();
        // No challenge, signature or key should have appeared in a job log.
        if !matches!(rx.recv_timeout(Duration::from_secs(5)), Ok(Event::Exit { code: Some(0), .. })) {
            let _ = jobs.cancel(running.id);
            panic!("the login pipe failed or leaked a log line");
        }
    }

    #[test]
    fn guest_has_no_signer_and_words_only_return_once() {
        let mut player = Player::default();
        let folder = tempfile::tempdir().unwrap();
        let path = folder.path().join("player.key");
        let setup = player.run(&path, "localhost", 1, serde_json::from_str(r#"{"action":"create"}"#).unwrap()).unwrap();
        assert_eq!(setup.words.len(), 24);
        let view = player.run(&path, "localhost", 1, serde_json::from_str(r#"{"action":"state"}"#).unwrap()).unwrap();
        assert!(view.words.is_empty());
        assert!(player.signer("unused").is_none());
        assert!(!path.exists());
    }
}

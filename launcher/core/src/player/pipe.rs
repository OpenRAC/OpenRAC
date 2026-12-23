//! One signer per game launch. Desktop uses inherited pipes. Android's :game
//! process connects through a Unix socket under the app's private config folder.

use super::account::now;
use super::Device;
use std::sync::{Arc, Mutex, Weak};
use std::time::Instant;

type Prompt = Box<dyn Fn(String, Box<dyn FnOnce(bool) + Send>) + Send>;

pub const SIGNER_ENV: &str = "OPENRAC_SIGNER";
pub const REQUEST: &str = "openrac-sign ";

pub struct GameSigner {
    device: Weak<Device>,
    pub(super) vault: std::path::PathBuf,
    social: Arc<crate::social::Shared>,
    install: String,
    replace: bool,
    last_game: Option<String>,
    prompt: Option<Prompt>,
    visibility: Option<Box<dyn Fn(bool) + Send>>,
    approved: Arc<Mutex<Option<(String, Instant)>>>,
}

impl GameSigner {
    pub(super) fn new(device: Weak<Device>, install: &str, replace: bool, social: Arc<crate::social::Shared>) -> Self {
        Self {
            device,
            vault: Default::default(),
            social,
            install: install.to_owned(),
            replace,
            last_game: None,
            prompt: None,
            visibility: None,
            approved: Arc::default(),
        }
    }

    /// The game can ask the launcher to show a dialog. Only its user can consent.
    pub fn with_prompt(mut self, prompt: impl Fn(String, Box<dyn FnOnce(bool) + Send>) + Send + 'static) -> Self {
        self.prompt = Some(Box::new(prompt));
        self
    }

    /// Apply the same presence preference to chat integrations after an in-game change.
    pub fn with_visibility(mut self, apply: impl Fn(bool) + Send + 'static) -> Self {
        self.visibility = Some(Box::new(apply));
        self
    }

    pub fn answer(&mut self, line: &str) -> String {
        self.try_answer(line).unwrap_or_else(|| "refused".into())
    }

    fn try_answer(&mut self, line: &str) -> Option<String> {
        let device = self.device.upgrade()?;
        let (role, challenge) = line.strip_prefix(REQUEST)?.split_once(' ')?;
        // Only a fixed-size cosmetic record can cross this pipe. The device never exports the key.
        if role == "CAREER" && !self.vault.as_os_str().is_empty() {
            let reply = device.career(&self.vault, challenge).ok()?;
            if reply == "saved" {
                std::fs::write(device.career_path(&self.vault).with_extension("pending"), []).ok()?;
            }
            return Some(reply);
        }
        if role == "SOCIAL" {
            let (ticket, command) = challenge.split_once(' ')?;
            let ticket = ticket.parse::<u32>().ok()?;
            if command.len() > 1200 || !command.bytes().all(|b| b == b' ' || b.is_ascii_alphanumeric()) {
                return None;
            }
            // A late response on the shared pipe cannot answer the next
            // request, including an unrelated login challenge.
            let response = self.social.game(&self.device, command)?;
            if command.starts_with("change2 visible ") {
                let visible = self.social.visible() && response.starts_with("ok ");
                if let Some(update) = &self.visibility {
                    update(visible);
                }
            }
            return Some(format!("social {ticket} {response}"));
        }
        if role == "CONFLICT" && challenge == "GAME" {
            let peer = self.last_game.take()?;
            let approved = self.approved.clone();
            self.prompt.as_ref()?(
                peer[..8].to_uppercase(),
                Box::new(move |yes| {
                    if let Ok(mut slot) = approved.lock() {
                        *slot = yes.then(|| (peer, Instant::now()));
                    }
                }),
            );
            return Some("asked".into());
        }
        let peer = challenge.split(':').nth(2)?;
        let mut approved = self.approved.lock().ok()?;
        let replace = role == "GAME"
            && (self.replace || approved.as_ref().is_some_and(|(key, at)| key == peer && at.elapsed().as_secs() < 60));
        let proof = device.answer(role, challenge, &self.install, replace, now()).ok()?;
        if role == "GAME" {
            self.last_game = Some(peer.to_owned());
            if replace {
                self.replace = false;
                *approved = None;
            }
        }
        Some(proof)
    }

    #[cfg(target_os = "android")]
    pub fn listen(mut self, file: &std::path::Path) -> super::Result<String> {
        use std::io::{BufRead, BufReader, Read, Write};
        use std::os::unix::net::UnixListener;
        use std::sync::atomic::{AtomicUsize, Ordering};
        use std::time::Duration;

        static GENERATION: AtomicUsize = AtomicUsize::new(0);
        let socket = file.with_file_name(format!("play-{}", hex::encode(super::random::<8>()?)));
        let listener = UnixListener::bind(&socket).map_err(|_| "Could not start the game signer.")?;
        listener.set_nonblocking(true).map_err(|_| "Could not start the game signer.")?;
        let path = socket.to_string_lossy().into_owned();
        let generation = GENERATION.fetch_add(1, Ordering::SeqCst) + 1;
        std::thread::spawn(move || {
            while self.device.strong_count() != 0 && GENERATION.load(Ordering::SeqCst) == generation {
                match listener.accept() {
                    Ok((mut stream, _)) => {
                        let timeout = Some(Duration::from_secs(2));
                        if stream.set_read_timeout(timeout).is_err() || stream.set_write_timeout(timeout).is_err() {
                            continue;
                        }
                        let mut line = String::new();
                        let mut reader = BufReader::new((&stream).take(1280));
                        if reader.read_line(&mut line).is_ok() && line.ends_with('\n') {
                            let _ = writeln!(stream, "{}", self.answer(line.trim_end()));
                        }
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                        std::thread::sleep(Duration::from_millis(50))
                    }
                    _ => break,
                }
            }
            let _ = std::fs::remove_file(socket);
        });
        Ok(path)
    }
}

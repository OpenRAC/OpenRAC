//! Plays a game signed in, without the launcher's window: for tests of friends, clans, records and
//! staff roles against a server on this computer. It is a program in place of the game, and passes
//! its arguments on:
//!
//! ```text
//! SIGNED_HOME=/tmp/clank SIGNED_NAME=Clank SIGNED_HUB=7177 SIGNED_GAME=path/to/game play_signed ARGS...
//! ```
//!
//! `SIGNED_HOME` is the player's own folder, made on the first run with a new player key and the
//! name `SIGNED_NAME`. It is also `HOME` for the key, the pins and the game, so nothing of the
//! person running it is read or changed. `SIGNED_HUB` is the hub's port on 127.0.0.1.
//! docs/port/MULTIPLAYER_UI.md, section 9.

use std::path::{Path, PathBuf};
use std::sync::{mpsc, Mutex};

use openrac_launcher_core::actions::Plan;
use openrac_launcher_core::jobs::{Event, Jobs};
use openrac_launcher_core::player::{self, Player};
use openrac_launcher_core::social;
use serde_json::{json, Value};

const HOST: &str = "127.0.0.1";
/// Guards a key that is only ever known to a server on this computer.
const PASSPHRASE: &str = "a test on this computer";

struct Account {
    player: Player,
    key: PathBuf,
    hub: u16,
}

impl Account {
    fn run(&mut self, request: Value) -> Result<Value, String> {
        let request: player::Request = serde_json::from_value(request).map_err(|e| e.to_string())?;
        let view = self.player.run(&self.key, HOST, self.hub, request)?;
        serde_json::to_value(view).map_err(|e| e.to_string())
    }

    /// Signs in with the folder's key, or makes the key and takes `name`.
    fn open(folder: &Path, hub: u16, name: &str) -> Result<Self, String> {
        let mut account = Self { player: Player::default(), key: folder.join("player.key"), hub };
        let known = account.key.is_file();
        account.run(json!({"action": "state"}))?;
        if known {
            account.run(json!({"action": "unlock", "passphrase": PASSPHRASE}))?;
        } else {
            let setup = account.run(json!({"action": "create"}))?;
            let word = |n: &Value| setup["words"][n.as_u64().unwrap_or(1) as usize - 1].clone();
            let answers: Vec<Value> = setup["positions"].as_array().into_iter().flatten().map(word).collect();
            account.run(json!({"action": "confirm", "answers": answers, "passphrase": PASSPHRASE}))?;
        }
        // A test server starts empty every time: the name is taken again there.
        if account.run(json!({"action": "refresh"}))?["name"] != name {
            account.run(json!({"action": "claim", "value": name}))?;
        }
        let view = account.player.social(&account.key, HOST, hub, social::Request::poll())?;
        // The public key a server's SERVER_OWNER_KEY takes.
        println!("play_signed: {name} is {}", serde_json::to_value(view).map_err(|e| e.to_string())?["root"]);
        Ok(account)
    }
}

fn play() -> Result<i32, String> {
    let var = |name: &str| std::env::var(name).map_err(|_| format!("set {name}"));
    let (home, name) = (PathBuf::from(var("SIGNED_HOME")?), var("SIGNED_NAME")?);
    let hub = var("SIGNED_HUB")?.parse().map_err(|_| "SIGNED_HUB is a port".to_owned())?;
    let game = PathBuf::from(var("SIGNED_GAME")?);
    std::fs::create_dir_all(home.join("tmp")).map_err(|e| e.to_string())?;
    std::env::set_var("HOME", &home);
    std::env::set_var("XDG_DATA_HOME", home.join("share"));
    std::env::set_var("LOCALAPPDATA", &home);
    std::env::set_var("TMPDIR", home.join("tmp"));

    let mut account = Account::open(&home, hub, &name)?;
    let signer = account.player.signer(&"5a".repeat(16)).ok_or("the key is locked")?;
    let plan = Plan {
        title: name,
        program: game,
        args: std::env::args().skip(1).collect(),
        cwd: std::env::current_dir().map_err(|e| e.to_string())?,
        detached: false,
        env: Vec::new(),
        output: None,
    };
    let (send, ended) = mpsc::channel();
    let send = Mutex::new(send);
    // A game that is still running on the server is closed for this one.
    let signer = signer.with_prompt(|_, answer| answer(true));
    Jobs::default().start_with_signer(&plan, None, Some(signer), move |event| match event {
        Event::Output { line, .. } => println!("{line}"),
        Event::Exit { code, .. } => {
            let _ = send.lock().map(|send| send.send(code.unwrap_or(1)));
        }
    })?;
    // The game's own readings keep the friends list fresh, as with the launcher's window closed.
    ended.recv().map_err(|_| "the game was lost".into())
}

fn main() {
    // The key's unlock secret is kept by a second process of this program (player/boot).
    #[cfg(any(target_os = "macos", target_os = "linux"))]
    if player::session_process() {
        return;
    }
    match play() {
        Ok(code) => std::process::exit(code),
        Err(e) => {
            eprintln!("play_signed: {e}");
            std::process::exit(2);
        }
    }
}

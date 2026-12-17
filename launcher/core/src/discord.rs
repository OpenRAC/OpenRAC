//! Discord Rich Presence integration via local IPC socket.
//!
//! Connects to Discord's local IPC endpoint (`discord-ipc-0` .. `9`): a Unix domain socket on
//! Linux and macOS, a named pipe (`\\.\pipe\discord-ipc-N`) on Windows, and updates the
//! activity: in the launcher, working on a game, or playing one.
//!
//! A play job's presence is decided here too, so the launcher's `run_action` command only
//! forwards to it: [`play`] is the status a play job starts with, [`read_game_log`] what a line of
//! its log changes ([`places`] names its levels, [`multiplayer`] reads its multiplayer), and
//! [`Presence::end_play`] what is shown when it ends. [`Presence`] is what the launcher holds: it
//! sends from a thread of its own, inside Discord's limit of updates.
//!
//! What is never shown: a room's code, a server's address, another player's name, and the secrets
//! that let others join.

pub mod multiplayer;
pub mod places;
mod worker;

pub use worker::Presence;

use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};

use crate::actions::Scope;
use multiplayer::Multiplayer;
use places::Place;

/// The connection to Discord: its socket, or on Windows its named pipe opened as a file.
#[cfg(unix)]
type Connection = std::os::unix::net::UnixStream;
#[cfg(windows)]
type Connection = std::fs::File;

pub const DEFAULT_CLIENT_ID: &str = "1558096324602363955";

/// OpenRAC's wrench on its orange, an art asset of the Discord application (docs/discord/openrac.png):
/// the launcher's image, and the small one while a game plays.
pub const OPENRAC_IMAGE: &str = "openrac";

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct Activity {
    /// The name after "Playing": the Discord application's own name when left out. While a game
    /// plays it is the game's title, so Discord shows "Playing Ratchet & Clank".
    #[serde(skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
    /// 0: Playing.
    #[serde(rename = "type", skip_serializing_if = "Option::is_none")]
    pub kind: Option<u8>,
    /// What the member list shows after "Playing": 0 the name, 1 the state, 2 the details.
    #[serde(rename = "status_display_type", skip_serializing_if = "Option::is_none")]
    pub status_display_type: Option<u8>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub details: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub state: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub timestamps: Option<ActivityTimestamps>,
    /// The players in the room or the match: Discord writes "(3 of 8)" after the state.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub party: Option<ActivityParty>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub assets: Option<ActivityAssets>,
    /// Up to two links under the activity; Discord shows them to others, not to yourself.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub buttons: Option<Vec<ActivityButton>>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ActivityButton {
    pub label: String,
    pub url: String,
}

/// The links every activity carries.
fn buttons() -> Option<Vec<ActivityButton>> {
    Some(vec![
        ActivityButton { label: "OpenRAC".into(), url: "https://openrac.dev".into() },
        ActivityButton { label: "Source code".into(), url: "https://git.openrac.dev/OpenRAC/OpenRAC".into() },
    ])
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct ActivityTimestamps {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub start: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub end: Option<u64>,
}

/// A party's players and the most it takes. It has no id: that is for joining, which is not offered.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ActivityParty {
    pub size: [u32; 2],
}

/// Discord's field names: snake_case (`large_image`); other spellings are ignored.
#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct ActivityAssets {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub large_image: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub large_text: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub small_image: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub small_text: Option<String>,
}

/// What the page tells Discord it is doing. The page sends camelCase for the variants and for
/// their fields (`{ "kind": "viewingGame", "gameId": ... }`), so both are renamed:
/// `rename_all` alone renames only the variants.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "kind", rename_all = "camelCase", rename_all_fields = "camelCase")]
pub enum DiscordStatus {
    Idle,
    ViewingGame {
        title: String,
        region: String,
        progress_pct: Option<f64>,
        game_id: String,
    },
    PlayingGame {
        title: String,
        region: String,
        game_id: String,
        start_time: Option<u64>,
    },
    /// A long job for a game: setting it up from the disc, building it, preparing the editor.
    Working {
        task: String,
        title: String,
        game_id: String,
        start_time: Option<u64>,
    },
}

pub struct DiscordIpc {
    client_id: String,
    #[cfg(any(unix, windows))]
    stream: Option<Connection>,
    seq: u64,
    /// Where the running game last said the player is, shown while it plays, and since when (the
    /// elapsed time counts from there).
    scene: Scene,
    scene_since: u64,
    /// The player's bolts, as the running game last logged them.
    bolts: Option<u32>,
    /// Whether this play's game says what it does in its multiplayer, beyond its levels.
    told: bool,
    last: Option<(DiscordStatus, u64)>,
    /// No new connection attempt before this (seconds): a socket Discord no longer answers costs
    /// a whole handshake wait, so it is not retried on every status change.
    retry_at: u64,
}

impl DiscordIpc {
    pub fn new(client_id: impl Into<String>) -> Self {
        Self {
            client_id: client_id.into(),
            #[cfg(any(unix, windows))]
            stream: None,
            seq: 0,
            scene: Scene::Menus,
            scene_since: 0,
            bolts: None,
            told: false,
            last: None,
            retry_at: 0,
        }
    }

    /// Shows the presence as another Discord application from now on. Whether it is another one.
    pub fn set_client_id(&mut self, id: impl Into<String>) -> bool {
        let new_id = id.into();
        if self.client_id == new_id {
            return false;
        }
        self.client_id = new_id;
        self.disconnect();
        self.retry_at = 0;
        true
    }

    pub fn disconnect(&mut self) {
        #[cfg(any(unix, windows))]
        {
            self.stream = None;
        }
    }

    #[cfg(any(unix, windows))]
    fn connect(&mut self) -> Result<&mut Connection, String> {
        if self.stream.is_some() {
            return self.stream.as_mut().ok_or_else(|| "Discord IPC socket closed".to_string());
        }
        if now_sec() < self.retry_at {
            return Err("Discord IPC socket not available".to_string());
        }

        for path in find_socket_paths() {
            let Some(mut stream) = open_connection(&path) else {
                continue;
            };
            // Handshake (Opcode 0): {"v": 1, "client_id": "..."}
            let payload = serde_json::json!({
                "v": 1,
                "client_id": self.client_id
            })
            .to_string();

            if send_packet(&mut stream, 0, &payload).is_ok() {
                // Try reading handshake response packet
                match read_packet(&mut stream) {
                    Ok((opcode, data)) => {
                        if opcode == 1 {
                            set_reply_timeout(&stream);
                            return Ok(self.stream.insert(stream));
                        } else if opcode == 2 {
                            if let Ok(err) = std::str::from_utf8(&data) {
                                eprintln!("[discord-rpc] Handshake error: {err}");
                            }
                        }
                    }
                    Err(_) => {
                        // Read timeout or socket busy, proceed silently to next candidate
                    }
                }
            }
        }

        self.retry_at = now_sec() + RETRY_SECS;
        Err("Discord IPC socket not available".to_string())
    }

    pub fn update_activity(&mut self, activity: Option<&Activity>) -> Result<(), String> {
        #[cfg(any(unix, windows))]
        {
            self.seq += 1;
            let nonce = self.seq.to_string();
            let pid = std::process::id();

            let payload = serde_json::json!({
                "cmd": "SET_ACTIVITY",
                "args": {
                    "pid": pid,
                    "activity": activity
                },
                "nonce": nonce
            })
            .to_string();

            // Try sending to current or newly connected stream
            let stream = self.connect()?;
            let failed = send_packet(stream, 1, &payload).is_err();
            if !failed {
                // Drain the response without waiting for it.
                let _ = read_packet(stream);
            }

            if failed {
                self.disconnect();
                // Attempt one reconnect
                if let Ok(stream) = self.connect() {
                    let _ = send_packet(stream, 1, &payload);
                    let _ = read_packet(stream);
                }
            }
            Ok(())
        }
        #[cfg(not(any(unix, windows)))]
        {
            let _ = activity;
            Ok(())
        }
    }

    /// What a line of the running game's log said ([`read_game_log`]). Whether it changes what is
    /// shown, which it does only while a game plays.
    pub fn on_game_log(&mut self, log: GameLog) -> bool {
        let playing = matches!(self.last, Some((DiscordStatus::PlayingGame { .. }, _)));

        match log {
            GameLog::Bolts(bolts) => {
                let shown = matches!(self.scene, Scene::Level(_)) && self.bolts != Some(bolts);
                self.bolts = Some(bolts);
                playing && shown
            }
            GameLog::Scene(scene) => self.set_scene(scene) && playing,
            // A game that says what it does in its multiplayer says more than its level does.
            GameLog::MultiplayerLevel(_) if matches!(self.scene, Scene::Multiplayer(_)) && self.told => false,
            GameLog::MultiplayerLevel(level) => self.set_scene(Scene::Multiplayer(level)) && playing,
            GameLog::Multiplayer(now) => {
                self.told = true;
                match now {
                    Some(now) => self.set_scene(Scene::Multiplayer(now)) && playing,
                    // A level logged since the player left the multiplayer stays.
                    None if matches!(self.scene, Scene::Multiplayer(_)) => self.set_scene(Scene::Menus) && playing,
                    None => false,
                }
            }
        }
    }

    /// Puts the player in `scene`. Whether it is another one than before.
    fn set_scene(&mut self, scene: Scene) -> bool {
        if self.scene == scene {
            return false;
        }
        // A player who joins the room does not start its clock again.
        let goes_on = matches!((&scene, &self.scene), (Scene::Multiplayer(now), Scene::Multiplayer(before)) if now.goes_on(before));
        if !goes_on {
            self.scene_since = now_sec();
        }
        self.scene = scene;
        true
    }

    /// A play job ended: what its game logged is forgotten and the launcher is shown again.
    /// `app_start` is when the launcher started, the idle status's elapsed time.
    pub fn end_play(&mut self, app_start: u64) {
        self.scene = Scene::Menus;
        self.bolts = None;
        self.told = false;
        self.set_status(DiscordStatus::Idle, app_start);
    }

    /// Keeps `status` as what [`DiscordIpc::show`] shows. `app_start` is when the launcher started:
    /// the elapsed time of the statuses outside a game.
    pub fn set_status(&mut self, status: DiscordStatus, app_start: u64) {
        self.last = Some((status, app_start));
    }

    /// Sends the status, with what the running game last logged.
    pub fn show(&mut self) -> Result<(), String> {
        let activity = self.last.as_ref().map(|(status, app_start)| self.activity(status, *app_start));
        self.update_activity(activity.as_ref())
    }

    /// The activity `status` shows, with what the game last logged while one plays.
    fn activity(&self, status: &DiscordStatus, app_start: u64) -> Activity {
        let activity = match status {
            DiscordStatus::Idle => Activity {
                details: Some("In Launcher".into()),
                state: Some("Browsing Library".into()),
                timestamps: Some(ActivityTimestamps { start: Some(app_start), end: None }),
                assets: Some(ActivityAssets {
                    large_image: Some(OPENRAC_IMAGE.into()),
                    large_text: Some("OpenRAC Launcher".into()),
                    small_image: None,
                    small_text: None,
                }),
                ..Default::default()
            },
            DiscordStatus::ViewingGame { title, region, progress_pct, game_id } => {
                let state_str = match progress_pct {
                    Some(p) => format!("{region} · {p:.1}% matched"),
                    None => region.clone(),
                };
                Activity {
                    details: Some(format!("Viewing {title}")),
                    state: Some(state_str),
                    timestamps: Some(ActivityTimestamps { start: Some(app_start), end: None }),
                    assets: Some(ActivityAssets {
                        large_image: Some(game_image_url(game_id)),
                        large_text: Some(format!("{title} ({region})")),
                        small_image: Some(OPENRAC_IMAGE.into()),
                        small_text: Some("OpenRAC".into()),
                    }),
                    ..Default::default()
                }
            }
            DiscordStatus::PlayingGame { title, region, game_id, start_time } => {
                let current_sec = now_sec();
                Activity {
                    name: Some(title.clone()),
                    kind: Some(0),
                    status_display_type: Some(0),
                    details: Some(match &self.scene {
                        Scene::Menus => "In the menus".into(),
                        Scene::Level(Some(place)) => place.doing(),
                        Scene::Level(None) => "In a level".into(),
                        Scene::Multiplayer(now) => now.details(),
                    }),
                    state: match &self.scene {
                        Scene::Menus => None,
                        Scene::Level(_) => self.bolts.map(|b| format!("{} bolts", thousands(b))),
                        Scene::Multiplayer(now) => Some(now.state()),
                    },
                    party: match &self.scene {
                        Scene::Multiplayer(now) => now.party().map(|size| ActivityParty { size }),
                        _ => None,
                    },
                    timestamps: Some(ActivityTimestamps {
                        start: Some(match self.scene {
                            Scene::Menus => start_time.unwrap_or(current_sec),
                            _ => self.scene_since,
                        }),
                        end: None,
                    }),
                    assets: Some(ActivityAssets {
                        large_image: Some(game_image_url(game_id)),
                        large_text: Some(format!("{title} ({region})")),
                        small_image: Some(OPENRAC_IMAGE.into()),
                        small_text: Some("OpenRAC".into()),
                    }),
                    ..Default::default()
                }
            }
            DiscordStatus::Working { task, title, game_id, start_time } => Activity {
                details: Some(task.clone()),
                state: Some(title.clone()),
                timestamps: Some(ActivityTimestamps { start: Some(start_time.unwrap_or_else(now_sec)), end: None }),
                assets: Some(ActivityAssets {
                    large_image: Some(game_image_url(game_id)),
                    large_text: Some(title.clone()),
                    small_image: Some(OPENRAC_IMAGE.into()),
                    small_text: Some("OpenRAC".into()),
                }),
                ..Default::default()
            },
        };
        Activity { buttons: buttons(), ..activity }
    }

    pub fn clear(&mut self) -> Result<(), String> {
        self.update_activity(None)
    }
}

/// Where the running game last said the player is.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Scene {
    /// No level yet: the game's start and its menus.
    Menus,
    /// A level, and its place when its name is known.
    Level(Option<Place>),
    /// The game's multiplayer.
    Multiplayer(Multiplayer),
}

/// The number of the level a running port announces ("now playing level N",
/// port/game/common/program/vsync.cpp).
fn level_from_log(line: &str) -> Option<u32> {
    line.split("now playing level ").nth(1)?.trim().parse().ok()
}

/// The bolts a running port logs ("bolts N", port/game/common/program/vsync.cpp).
pub fn bolts_from_log(line: &str) -> Option<u32> {
    line.split("] bolts ").nth(1)?.trim().parse().ok()
}

/// What a line of a running game's log changes in its presence.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum GameLog {
    /// The game started a level of its story.
    Scene(Scene),
    /// The game started a level that is its multiplayer's: its menus or a map.
    MultiplayerLevel(Multiplayer),
    /// What the player does in the multiplayer now; none once it is left.
    Multiplayer(Option<Multiplayer>),
    /// The player's bolts.
    Bolts(u32),
}

/// What `line` of game `game`'s log changes in its presence; none for a line that changes nothing,
/// the most of them.
pub fn read_game_log(game: &str, line: &str) -> Option<GameLog> {
    if let Some(level) = level_from_log(line) {
        return Some(match Multiplayer::from_level(game, level) {
            Some(multiplayer) => GameLog::MultiplayerLevel(multiplayer),
            None => GameLog::Scene(Scene::Level(places::place(game, level))),
        });
    }
    multiplayer::from_log(line).map(GameLog::Multiplayer).or_else(|| bolts_from_log(line).map(GameLog::Bolts))
}

/// The presence of a play job: its game and the status it starts with.
#[derive(Debug, Clone, PartialEq)]
pub struct Play {
    /// The game's id (`rac1`): the game [`read_game_log`] names the planets of.
    pub game: String,
    /// "Playing" the version's title, counting from when the job started.
    pub status: DiscordStatus,
}

/// The presence of a play job for `scope` in the checkout at `root`, started at `start_time`
/// (seconds since the epoch): the version's title, region and game from the catalogue. None for
/// the repository's scope, a version the catalogue does not have, or a catalogue that cannot be
/// read: such a job shows no game.
pub fn play(root: &Path, scope: &Scope, start_time: u64) -> Option<Play> {
    let Scope::Version(key) = scope else {
        return None;
    };
    let catalog = crate::catalog::load(root).ok()?;
    let version = catalog.version(key)?;
    Some(Play {
        game: version.game.clone(),
        status: DiscordStatus::PlayingGame {
            title: version.title.clone(),
            region: version.region.clone(),
            game_id: version.game.clone(),
            start_time: Some(start_time),
        },
    })
}

/// 1250 as "1,250", the way the game writes bolts.
fn thousands(n: u32) -> String {
    let digits = n.to_string();
    let mut out = String::new();
    for (i, c) in digits.chars().enumerate() {
        if i > 0 && (digits.len() - i).is_multiple_of(3) {
            out.push(',');
        }
        out.push(c);
    }
    out
}

/// The large image while a game plays: the game's logo, an art asset of the Discord application
/// named after the game (Developer Portal, Rich Presence, Art Assets: `rac1` to `rac4`), so no
/// logo is kept in OpenRAC. Another game shows OpenRAC's wrench.
pub fn game_image_url(game_id: &str) -> String {
    match game_id {
        "rac1" | "rac2" | "rac3" | "rac4" => game_id.to_string(),
        _ => OPENRAC_IMAGE.to_string(),
    }
}

pub fn now_sec() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs()
}

/// Discord answers the handshake in anything from a few hundred milliseconds to several seconds;
/// a shorter wait never connects. Callers run off the UI thread, so the wait stalls nothing.
#[cfg(unix)]
const HANDSHAKE_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(10);
/// An activity's reply, read so that replies do not pile up in the socket.
#[cfg(unix)]
const REPLY_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(2);
#[cfg(any(unix, windows))]
const RETRY_SECS: u64 = 15;

#[cfg(unix)]
fn open_connection(path: &std::path::Path) -> Option<Connection> {
    let stream = std::os::unix::net::UnixStream::connect(path).ok()?;
    let _ = stream.set_read_timeout(Some(HANDSHAKE_TIMEOUT));
    let _ = stream.set_write_timeout(Some(REPLY_TIMEOUT));
    Some(stream)
}

#[cfg(unix)]
fn set_reply_timeout(stream: &Connection) {
    let _ = stream.set_read_timeout(Some(REPLY_TIMEOUT));
}

#[cfg(windows)]
fn set_reply_timeout(_: &Connection) {}

/// A pipe has no timeouts: Discord answers every packet, so a read returns.
#[cfg(windows)]
fn open_connection(path: &std::path::Path) -> Option<Connection> {
    std::fs::OpenOptions::new().read(true).write(true).open(path).ok()
}

#[cfg(windows)]
fn find_socket_paths() -> Vec<PathBuf> {
    (0..10).map(|i| PathBuf::from(format!(r"\\.\pipe\discord-ipc-{i}"))).collect()
}

#[cfg(unix)]
fn find_socket_paths() -> Vec<PathBuf> {
    socket_paths(&std::env::temp_dir())
}

/// The folders Discord's socket may be in, in the order they are probed. `temp_dir` is the
/// user's temporary folder: Discord keeps its socket there on macOS (`$TMPDIR`, a per-user
/// path under `/var/folders`), and on Linux unless `XDG_RUNTIME_DIR` is set.
#[cfg(unix)]
fn socket_paths(temp_dir: &std::path::Path) -> Vec<PathBuf> {
    let mut candidates = Vec::new();
    let mut seen_canonical = Vec::new();
    let mut add_candidate = |p: PathBuf| {
        if p.exists() {
            let canonical = p.canonicalize().unwrap_or_else(|_| p.clone());
            if !seen_canonical.contains(&canonical) {
                seen_canonical.push(canonical);
                candidates.push(p);
            }
        }
    };

    let flatpak_subdirs = [
        ".flatpak/com.discordapp.Discord/xdg-run",
        "app/dev.vencord.Vesktop",
        "app/io.github.spacingbat3.webcord",
        "app/com.discordapp.DiscordCanary",
        "app/com.discordapp.Discord",
    ];

    // Check XDG_RUNTIME_DIR
    if let Ok(runtime_dir) = std::env::var("XDG_RUNTIME_DIR") {
        let base = PathBuf::from(&runtime_dir);
        for i in 0..10 {
            add_candidate(base.join(format!("discord-ipc-{i}")));
        }
        for sub in &flatpak_subdirs {
            for i in 0..10 {
                add_candidate(base.join(sub).join(format!("discord-ipc-{i}")));
            }
        }
    }

    // The temporary folder: on macOS every Discord client puts its socket in $TMPDIR, which
    // is a per-user path (/var/folders/...), not /tmp. Skipping it left the launcher with
    // nothing to connect to on macOS.
    for i in 0..10 {
        add_candidate(temp_dir.join(format!("discord-ipc-{i}")));
    }

    if let Ok(uid) = std::env::var("UID") {
        let base = PathBuf::from(format!("/run/user/{uid}"));
        for sub in &flatpak_subdirs {
            for i in 0..10 {
                add_candidate(base.join(sub).join(format!("discord-ipc-{i}")));
            }
        }
        for i in 0..10 {
            add_candidate(base.join(format!("discord-ipc-{i}")));
        }
    }

    // Fallback: /tmp
    for i in 0..10 {
        add_candidate(PathBuf::from(format!("/tmp/discord-ipc-{i}")));
    }

    candidates
}

/// Gives a Flatpak Discord's socket the standard name, for programs that look only there: the
/// Flatpak's Discord listens at `<runtime>/app/com.discordapp.Discord/discord-ipc-0`, and a link at
/// `<runtime>/discord-ipc-0` leads to it. Nothing is done when that Discord is not running or the
/// name is taken. The launcher does this at each start on Linux (`src-tauri/src/lib.rs`).
#[cfg(unix)]
pub fn link_flatpak_socket_in(runtime_dir: &std::path::Path) {
    let standard_sock = runtime_dir.join("discord-ipc-0");
    let flatpak_sock = runtime_dir.join("app/com.discordapp.Discord/discord-ipc-0");
    if flatpak_sock.exists() && !standard_sock.exists() {
        let _ = std::os::unix::fs::symlink(&flatpak_sock, &standard_sock);
    }
}

/// [`link_flatpak_socket_in`] the user's runtime folder (`$XDG_RUNTIME_DIR`), when it is set.
#[cfg(unix)]
pub fn link_flatpak_socket() {
    if let Ok(runtime_dir) = std::env::var("XDG_RUNTIME_DIR") {
        link_flatpak_socket_in(std::path::Path::new(&runtime_dir));
    }
}

#[cfg(any(unix, windows))]
fn send_packet<W: Write>(writer: &mut W, opcode: u32, payload: &str) -> std::io::Result<()> {
    let bytes = payload.as_bytes();
    let len = bytes.len() as u32;

    let mut buf = Vec::with_capacity(8 + bytes.len());
    buf.extend_from_slice(&opcode.to_le_bytes());
    buf.extend_from_slice(&len.to_le_bytes());
    buf.extend_from_slice(bytes);

    writer.write_all(&buf)?;
    writer.flush()?;
    Ok(())
}

/// The largest a reply from Discord's socket may be: the launcher sends a presence and
/// reads a handshake or an acknowledgement, both small. The length comes from the other
/// side, and the socket's path is in a folder any local program can write, so it is
/// checked before anything is allocated for it.
const MAX_REPLY: usize = 1024 * 1024;

#[cfg(any(unix, windows))]
fn read_packet<R: Read>(reader: &mut R) -> std::io::Result<(u32, Vec<u8>)> {
    let mut header = [0u8; 8];
    reader.read_exact(&mut header)?;
    let opcode = u32::from_le_bytes(header[0..4].try_into().unwrap());
    let len = u32::from_le_bytes(header[4..8].try_into().unwrap()) as usize;
    if len > MAX_REPLY {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidData, "the reply is too large"));
    }

    let mut buf = vec![0u8; len];
    reader.read_exact(&mut buf)?;
    Ok((opcode, buf))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_status_reads_what_the_page_sends() {
        // The page's setDiscordStatus (src/lib/api.ts) writes the fields in camelCase.
        let viewing: DiscordStatus = serde_json::from_str(
            r#"{"kind":"viewingGame","title":"Ratchet & Clank","region":"PAL","progressPct":42.5,"gameId":"rac1"}"#,
        )
        .expect("the page's viewingGame status");
        assert_eq!(
            viewing,
            DiscordStatus::ViewingGame {
                title: "Ratchet & Clank".into(),
                region: "PAL".into(),
                progress_pct: Some(42.5),
                game_id: "rac1".into(),
            }
        );

        let playing: DiscordStatus = serde_json::from_str(
            r#"{"kind":"playingGame","title":"Ratchet & Clank","region":"PAL","gameId":"rac1","startTime":1700000000}"#,
        )
        .expect("the page's playingGame status");
        assert!(matches!(playing, DiscordStatus::PlayingGame { start_time: Some(1_700_000_000), .. }));

        let working: DiscordStatus = serde_json::from_str(
            r#"{"kind":"working","task":"Building","title":"Ratchet & Clank","gameId":"rac1","startTime":null}"#,
        )
        .expect("the page's working status");
        assert!(matches!(working, DiscordStatus::Working { start_time: None, .. }));

        let idle: DiscordStatus = serde_json::from_str(r#"{"kind":"idle"}"#).expect("the page's idle status");
        assert_eq!(idle, DiscordStatus::Idle);
    }

    #[test]
    fn a_reply_that_asks_for_too_much_is_refused() {
        // The length comes from the other side: a reply that asks for four gigabytes is
        // refused before anything is allocated for it.
        let mut packet = Vec::new();
        packet.extend_from_slice(&1u32.to_le_bytes());
        packet.extend_from_slice(&u32::MAX.to_le_bytes());
        assert!(read_packet(&mut packet.as_slice()).is_err());
    }

    #[test]
    fn serializes_activity_cleanly() {
        let act = Activity {
            name: Some("Ratchet & Clank".into()),
            kind: Some(0),
            status_display_type: Some(0),
            buttons: buttons(),
            details: Some("Exploring Kerwan".into()),
            state: None,
            timestamps: Some(ActivityTimestamps { start: Some(1700000000), end: None }),
            party: Some(ActivityParty { size: [3, 8] }),
            assets: Some(ActivityAssets {
                large_image: Some(game_image_url("rac1")),
                large_text: Some("Ratchet & Clank".into()),
                small_image: Some(OPENRAC_IMAGE.into()),
                small_text: Some("OpenRAC".into()),
            }),
        };

        let json = serde_json::to_string(&act).unwrap();
        assert!(json.contains("\"name\":\"Ratchet & Clank\",\"type\":0,\"status_display_type\":0"));
        assert!(json.contains("\"details\":\"Exploring Kerwan\""));
        assert!(!json.contains("\"state\""));
        assert!(json.contains("\"party\":{\"size\":[3,8]}"));
        assert!(json.contains("\"large_image\":\"rac1\""));
        assert!(json.contains("\"buttons\":[{\"label\":\"OpenRAC\",\"url\":\"https://openrac.dev\"}"));
    }

    #[test]
    fn reads_the_bolts_from_the_port_log() {
        assert_eq!(bolts_from_log("[info] bolts 1250"), Some(1250));
        assert_eq!(bolts_from_log("[info] 2500 frames"), None);
        assert_eq!(thousands(0), "0");
        assert_eq!(thousands(1250), "1,250");
        assert_eq!(thousands(1234567), "1,234,567");
    }

    /// What `ipc` would show now, as [`DiscordIpc::show`] sends it: nothing is sent, so the tests do
    /// not depend on a Discord running on the machine.
    fn shown(ipc: &DiscordIpc) -> Activity {
        let (status, app_start) = ipc.last.clone().expect("a status was set");
        ipc.activity(&status, app_start)
    }

    /// `line` of `game`'s log, as the play job hands it on. Whether what is shown changes.
    fn log(ipc: &mut DiscordIpc, game: &str, line: &str) -> bool {
        read_game_log(game, line).is_some_and(|log| ipc.on_game_log(log))
    }

    /// A client whose game, `game`, plays since 1,700,000,000.
    fn playing(game: &str) -> DiscordIpc {
        let mut ipc = DiscordIpc::new(DEFAULT_CLIENT_ID);
        let status = DiscordStatus::PlayingGame {
            title: "Ratchet & Clank".into(),
            region: "PAL".into(),
            game_id: game.into(),
            start_time: Some(1_700_000_000),
        };
        ipc.set_status(status, 1_600_000_000);
        ipc
    }

    /// The two lines `ipc` shows, and the party after the second.
    fn lines(ipc: &DiscordIpc) -> (String, String, Option<[u32; 2]>) {
        let activity = shown(ipc);
        (activity.details.unwrap(), activity.state.unwrap_or_default(), activity.party.map(|p| p.size))
    }

    #[test]
    fn a_play_shows_the_planet_and_bolts_the_game_logs() {
        let mut ipc = playing("rac1");
        let menus = shown(&ipc);
        assert_eq!(menus.name.as_deref(), Some("Ratchet & Clank"));
        assert_eq!(menus.details.as_deref(), Some("In the menus"));
        assert_eq!(menus.state, None);
        assert_eq!(menus.timestamps.unwrap().start, Some(1_700_000_000));

        // The lines port/game/common/program/vsync.cpp logs, as the play job reads them
        // (common/log.cpp's "[info] " prefix). Bolts before a planet are kept, not shown.
        assert!(!log(&mut ipc, "rac1", "[info] bolts 1250"));
        assert_eq!(shown(&ipc).state, None);
        assert!(log(&mut ipc, "rac1", "[info] now playing level 3"));
        assert!(!log(&mut ipc, "rac1", "[info] 4000 frames"));
        assert_eq!(lines(&ipc), ("Exploring Kerwan · Metropolis".into(), "1,250 bolts".into(), None));
        assert!(log(&mut ipc, "rac1", "[info] bolts 1300"));
        assert_eq!(shown(&ipc).state.as_deref(), Some("1,300 bolts"));
    }

    #[test]
    fn a_level_without_a_name_shows_no_number() {
        let mut ipc = playing("rac4");
        log(&mut ipc, "rac4", "[info] now playing level 3");
        assert_eq!(lines(&ipc).0, "In a level");
    }

    #[test]
    fn a_play_shows_the_multiplayer_the_game_logs() {
        let mut ipc = playing("rac3");
        log(&mut ipc, "rac3", "[info] now playing level 39");
        assert_eq!(lines(&ipc), ("Multiplayer".into(), "In the menus".into(), None));

        log(&mut ipc, "rac3", "[info] presence multiplayer stage=staging map=41 mode=ctf players=3 max=8");
        let staging = ("Capture the Flag · Hoven Gorge".to_string(), "In staging".to_string());
        assert_eq!(lines(&ipc), (staging.0, staging.1, Some([3, 8])));

        // The map's level says less than the line before it did, so it changes nothing.
        assert!(!log(&mut ipc, "rac3", "[info] now playing level 41"));
        assert_eq!(lines(&ipc).1, "In staging");
        // The bolts are the story's.
        assert!(!log(&mut ipc, "rac3", "[info] bolts 12"));

        log(&mut ipc, "rac3", "[info] presence none");
        assert_eq!(lines(&ipc), ("In the menus".into(), String::new(), None));
        log(&mut ipc, "rac3", "[info] now playing level 1");
        assert_eq!(lines(&ipc).0, "Exploring Veldin · Kyzil Plateau");
        // A level that starts before the line that ends the multiplayer stays.
        assert!(!log(&mut ipc, "rac3", "[info] presence none"));
        assert_eq!(lines(&ipc).0, "Exploring Veldin · Kyzil Plateau");
    }

    #[test]
    fn a_game_that_logs_its_levels_alone_shows_the_map() {
        let mut ipc = playing("rac3");
        log(&mut ipc, "rac3", "[info] now playing level 39");
        assert!(log(&mut ipc, "rac3", "[info] now playing level 44"));
        assert_eq!(lines(&ipc), ("Metropolis".into(), "In a match".into(), None));
    }

    #[test]
    fn the_clock_starts_with_the_match_and_not_with_a_player() {
        let mut ipc = playing("rac3");
        log(&mut ipc, "rac3", "[info] presence multiplayer stage=match map=40 mode=siege players=8 max=8");
        ipc.scene_since = 1_700_000_500;

        log(&mut ipc, "rac3", "[info] presence multiplayer stage=match map=40 mode=siege players=7 max=8");
        assert_eq!(lines(&ipc).2, Some([7, 8]));
        assert_eq!(shown(&ipc).timestamps.unwrap().start, Some(1_700_000_500));

        log(&mut ipc, "rac3", "[info] presence multiplayer stage=results map=40 mode=siege players=7 max=8");
        assert_ne!(shown(&ipc).timestamps.unwrap().start, Some(1_700_000_500));
    }

    /// Discord refuses a line shorter than 2 or longer than 128 characters.
    #[test]
    fn every_line_fits_what_discord_takes() {
        let games = [("rac1", 0..19), ("rac2", 0..31), ("rac3", 0..60)];
        for (game, level) in games.into_iter().flat_map(|(game, levels)| levels.map(move |level| (game, level))) {
            let mut ipc = playing(game);
            log(&mut ipc, game, &format!("[info] now playing level {level}"));
            let activity = shown(&ipc);
            for line in activity.details.iter().chain(activity.state.iter()) {
                assert!((2..=128).contains(&line.chars().count()), "{game} level {level}: {line}");
            }
        }
    }

    #[test]
    fn the_end_of_a_play_shows_the_launcher_and_forgets_the_game() {
        let mut ipc = playing("rac1");
        log(&mut ipc, "rac1", "[info] now playing level 3");
        log(&mut ipc, "rac1", "[info] bolts 1250");

        ipc.end_play(1_600_000_000);

        let idle = shown(&ipc);
        assert_eq!(idle.details.as_deref(), Some("In Launcher"));
        assert_eq!(idle.timestamps.unwrap().start, Some(1_600_000_000));
        // What its last lines say, read after its end, changes nothing that is shown.
        assert!(!log(&mut ipc, "rac1", "[info] now playing level 4"));
        ipc.end_play(1_600_000_000);
        // The next play starts in the menus, without the last one's planet or bolts.
        let (status, app_start) = playing("rac1").last.unwrap();
        ipc.set_status(status, app_start);
        assert_eq!(lines(&ipc), ("In the menus".into(), String::new(), None));
    }

    #[test]
    fn reads_what_a_log_line_changes() {
        let kerwan = Place::Planet { planet: "Kerwan", location: Some("Metropolis") };
        assert_eq!(
            read_game_log("rac1", "[info] now playing level 3"),
            Some(GameLog::Scene(Scene::Level(Some(kerwan))))
        );
        assert_eq!(read_game_log("rac1", "[info] bolts 1250"), Some(GameLog::Bolts(1250)));
        assert_eq!(read_game_log("rac3", "[info] presence none"), Some(GameLog::Multiplayer(None)));
        assert_eq!(read_game_log("rac1", "[info] 4000 frames"), None);
        assert_eq!(read_game_log("rac1", "[info] now playing level x"), None);
        assert_eq!(read_game_log("rac1", "[warning] bolts unknown"), None);
    }

    #[test]
    fn a_play_job_shows_its_versions_title() {
        let root = crate::testing::checkout();
        let catalog = crate::catalog::load(&root).unwrap();
        let version = catalog.version("rac1/pal").unwrap();

        let play = play(&root, &Scope::Version("rac1/pal".into()), 1_700_000_000).unwrap();

        assert_eq!(play.game, "rac1");
        assert_eq!(
            play.status,
            DiscordStatus::PlayingGame {
                title: version.title.clone(),
                region: version.region.clone(),
                game_id: "rac1".into(),
                start_time: Some(1_700_000_000),
            }
        );
    }

    #[test]
    fn a_job_outside_the_catalogue_shows_no_game() {
        let root = crate::testing::checkout();
        assert_eq!(play(&root, &Scope::Repository, 0), None);
        assert_eq!(play(&root, &Scope::Version("rac9/pal".into()), 0), None);
        let empty = tempfile::tempdir().unwrap();
        assert_eq!(play(empty.path(), &Scope::Version("rac1/pal".into()), 0), None);
    }

    #[test]
    fn handles_unconnected_ipc_gracefully() {
        // An application Discord does not know: a Discord running on the machine shows nothing.
        let mut ipc = DiscordIpc::new("0");
        // Does not panic or crash when Discord is offline
        ipc.set_status(DiscordStatus::Idle, now_sec());
        let _ = ipc.show();
        let _ = ipc.clear();
    }

    #[cfg(unix)]
    #[test]
    fn finds_the_socket_in_the_temporary_folder() {
        // On macOS Discord's socket is in the per-user $TMPDIR (/var/folders/...), not /tmp.
        let temp = tempfile::tempdir().unwrap();
        for i in [0, 2] {
            std::fs::write(temp.path().join(format!("discord-ipc-{i}")), b"").unwrap();
        }

        let paths = socket_paths(temp.path());

        assert!(paths.contains(&temp.path().join("discord-ipc-0")));
        assert!(paths.contains(&temp.path().join("discord-ipc-2")));
        assert!(!paths.contains(&temp.path().join("discord-ipc-1")));
    }

    #[cfg(unix)]
    #[test]
    fn a_flatpak_discords_socket_gets_the_standard_name() {
        let runtime = tempfile::tempdir().unwrap();
        // No Flatpak Discord running: nothing is linked.
        link_flatpak_socket_in(runtime.path());
        assert!(!runtime.path().join("discord-ipc-0").exists());

        let flatpak = runtime.path().join("app/com.discordapp.Discord");
        std::fs::create_dir_all(&flatpak).unwrap();
        std::fs::write(flatpak.join("discord-ipc-0"), b"").unwrap();
        link_flatpak_socket_in(runtime.path());
        let standard = runtime.path().join("discord-ipc-0");
        assert_eq!(std::fs::read_link(&standard).unwrap(), flatpak.join("discord-ipc-0"));
    }

    #[cfg(unix)]
    #[test]
    fn a_socket_already_at_the_standard_name_is_left_alone() {
        let runtime = tempfile::tempdir().unwrap();
        let flatpak = runtime.path().join("app/com.discordapp.Discord");
        std::fs::create_dir_all(&flatpak).unwrap();
        std::fs::write(flatpak.join("discord-ipc-0"), b"").unwrap();
        std::fs::write(runtime.path().join("discord-ipc-0"), b"native").unwrap();
        link_flatpak_socket_in(runtime.path());
        assert!(std::fs::read_link(runtime.path().join("discord-ipc-0")).is_err(), "not replaced by a link");
    }
}

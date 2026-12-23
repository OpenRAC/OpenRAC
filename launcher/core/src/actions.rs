//! What the launcher can run, from `launcher/actions.json`.
//!
//! The UI only ever names an action (`rac1/pal` + `build`); this module turns
//! that name into a program and its arguments, from the file in the user's
//! own checkout. Arguments are passed straight to the program, never through
//! a shell, and only the placeholders listed in [`PLACEHOLDERS`] are filled.
//! The file's format, and how to connect a game, are in docs/INTEGRATION.md.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use crate::catalog::{Catalog, Version};
use crate::config::Config;
use crate::status::{DiscState, VersionStatus};
use crate::under;

/// Where actions.json lives in a checkout.
pub const FILE: &str = "launcher/actions.json";

/// The only `{name}` placeholders an argument, `program` or `cwd` may hold.
pub const PLACEHOLDERS: &[&str] = &[
    "root",
    "dir",
    "python",
    "docker",
    "disc",
    "boot",
    "artifact",
    "serial",
    "key",
    "data",
    "level",
    "path",
    "option",
    "editor",
    "editor_tools",
    "projects",
    "levels",
    "packed",
    "states",
];

#[derive(Debug, Clone, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ActionFile {
    /// The format's version; this launcher reads 1.
    pub format: u32,
    /// Actions for the checkout as a whole (identify discs, place inputs, progress).
    #[serde(default)]
    pub repository: Vec<Action>,
    /// Actions per version, by key (`rac1/pal`).
    #[serde(default)]
    pub versions: BTreeMap<String, Vec<Action>>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct Action {
    /// Unique within its scope; what the UI sends back (`build`).
    pub id: String,
    /// The button's text (`Build`).
    pub label: String,
    /// One or two sentences under the button.
    #[serde(default)]
    pub description: String,
    pub kind: Kind,
    /// Which of the game's parts it works on; the decompilation when left out.
    #[serde(default)]
    pub area: Area,
    /// How far the action is wired up; see [`State`].
    #[serde(default)]
    pub state: State,
    /// The program: a placeholder for a configured tool (`{python}`,
    /// `{editor}`, `{docker}`) or a command found on PATH (`bash`, `make`).
    #[serde(default)]
    pub program: Option<String>,
    #[serde(default)]
    pub args: Vec<String>,
    /// The working folder, relative to the checkout; the version's own folder
    /// (`{dir}`) when left out for a version action, the checkout for a repository one.
    #[serde(default)]
    pub cwd: Option<String>,
    /// Where the action works; empty means everywhere.
    #[serde(default)]
    pub platforms: Vec<Platform>,
    /// What must be in place before it can run.
    #[serde(default)]
    pub requires: Vec<Requirement>,
    /// A file the action produces (a build) or uses (play a build),
    /// relative to the checkout. `{artifact}` in the arguments.
    #[serde(default)]
    pub artifact: Option<String>,
    /// A file the action leaves when it has done its work, when that is not its `artifact`
    /// (a check run with the game's own program leaves a stamp): what `done` looks for.
    #[serde(default)]
    pub makes: Option<String>,
    /// Files an earlier step makes and this one cannot run without, relative
    /// to the checkout: each is `{"path": ..., "from": the step's label}`.
    #[serde(default)]
    pub needs: Vec<Need>,
    /// Start it and let it run on its own (the game, the editor), instead of
    /// as a job in Tasks whose output the launcher shows.
    #[serde(default)]
    pub detached: bool,
    /// The document that explains the step, relative to the checkout.
    #[serde(default)]
    pub docs: Option<String>,
    /// For contributors connecting the action: what is left to do or check.
    /// Not shown to players.
    #[serde(default)]
    pub todo: Option<String>,
    /// The folder the action writes its results in (`assets/levels/rac1/pal`, `{data}/exports`),
    /// relative to the checkout: its job's result names it and the page can open it. The tool
    /// may name the exact folder it wrote on a line `openrac-output: <path>` (jobs.rs).
    #[serde(default)]
    pub output: Option<String>,
    /// The values `{option}` may take, one of which the UI chooses when it runs the action (what
    /// to export: `mobys`, `textures`...). An action with `{option}` lists them; anything else is
    /// refused.
    #[serde(default)]
    pub options: Vec<String>,
    /// Pass a structured, tool-validated value as one argument instead of an enumerated choice.
    /// The command still runs directly, without a shell.
    #[serde(default)]
    pub free_option: bool,
    /// For developers only: the launcher lists and runs it only with Developer tools on
    /// (Settings), for a step not fit for players yet (a game that reaches only its menus).
    #[serde(default)]
    pub developer: bool,
    /// Said before the action starts, for the player to confirm, and on its game's page: what to
    /// expect of a step that is far from finished.
    #[serde(default)]
    pub warning: Option<String>,
    /// Taken from the installed launcher's copy (installed_copy.rs): its program, or its step that
    /// builds the part from the disc. Never in actions.json.
    #[serde(skip)]
    pub from_copy: bool,
}

/// What an action works on. A game has two builds, and the launcher keeps them apart.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename = "ActionArea")]
#[serde(rename_all = "camelCase")]
pub enum Area {
    /// The decompilation: the original program rebuilt and compared with the disc.
    #[default]
    Decomp,
    /// The PC port: the game built for this computer, and playing it.
    Port,
    /// The level editor.
    Editor,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename = "ActionKind")]
#[serde(rename_all = "camelCase")]
pub enum Kind {
    /// Getting the inputs in place: discs, extracted files, toolchains.
    Setup,
    /// Building the game from the decompiled source.
    Build,
    /// Proving the build: the match checks, progress.
    Check,
    /// Playing: the native port.
    Play,
    /// The level editor.
    Edit,
}

/// How far an action is wired up. The launcher shows all three; it runs
/// `connected` and `unverified` ones, the latter with a warning.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename = "ActionState")]
#[serde(rename_all = "camelCase")]
pub enum State {
    /// Run from the launcher end to end, on the platforms listed.
    Connected,
    /// Written from the game's docs, not yet run from the launcher.
    Unverified,
    /// Wanted, but no command yet: shown greyed out with its `todo`.
    #[default]
    Planned,
}

/// Android: the GPU driver package a game picked ("system" or a package id), for
/// OpenracPlugin.kt's launchGame, which reads it instead of passing it on.
pub const GPU_DRIVER_ENV: &str = "OPENRAC_LAUNCHER_GPU_DRIVER";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub enum Platform {
    Linux,
    Macos,
    Windows,
    /// The Android launcher (docs/port/ANDROID.md): it plays from the copy it carries.
    Android,
    /// iPhone and iPad: local preparation and an engine carried in the signed application.
    Ios,
}

impl Platform {
    pub fn current() -> Platform {
        if cfg!(windows) {
            Platform::Windows
        } else if cfg!(target_os = "macos") {
            Platform::Macos
        } else if cfg!(target_os = "android") {
            Platform::Android
        } else if cfg!(target_os = "ios") {
            Platform::Ios
        } else {
            Platform::Linux
        }
    }

    fn name(self) -> &'static str {
        match self {
            Platform::Linux => "Linux",
            Platform::Macos => "macOS",
            Platform::Windows => "Windows",
            Platform::Android => "Android",
            Platform::Ios => "iOS",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum Requirement {
    /// The version's disc image is found (status.rs).
    Disc,
    /// Every input `openrac.py setup` places for the version is in place.
    Inputs,
    /// The shared toolchains/ folder holds a compiler.
    Toolchains,
    Python,
    /// OpenRAC Editor is downloaded and fits this OpenRAC (editor_install.rs).
    Editor,
    Docker,
    /// `artifact` exists (a build to play).
    Artifact,
}

/// A file an action needs and the step that makes it.
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Need {
    pub path: String,
    pub from: String,
}

/// Where an action belongs: the checkout, or one version.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase", tag = "kind", content = "key")]
pub enum Scope {
    Repository,
    Version(String),
}

/// What the UI shows for an action: the action, and whether it can run now.
#[derive(Debug, Clone, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct ActionView {
    pub id: String,
    pub label: String,
    pub description: String,
    pub kind: Kind,
    pub area: Area,
    pub state: State,
    pub detached: bool,
    pub docs: Option<String>,
    pub todo: Option<String>,
    /// It runs on this platform at all; the UI tucks the others away.
    pub this_platform: bool,
    /// It can run now.
    pub runnable: bool,
    /// Why not, in words, one per missing thing.
    pub blockers: Vec<String>,
    /// Its `artifact` exists: for a step that makes one, it has been done.
    pub done: bool,
    /// It needs its own `artifact` (Play, its program) and that is not there: only a step that
    /// makes it (a build) unblocks it, never reading the levels again.
    pub missing_artifact: bool,
    /// Listed only with Developer tools on (`Action::developer`).
    pub developer: bool,
    /// Confirmed before it starts (`Action::warning`).
    pub warning: Option<String>,
}

/// An action turned into a command line.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Plan {
    pub title: String,
    pub program: PathBuf,
    pub args: Vec<String>,
    pub cwd: PathBuf,
    pub detached: bool,
    /// Environment variables set for it besides the usual ones.
    pub env: Vec<(String, String)>,
    /// The action's `output`, filled in and absolute.
    pub output: Option<PathBuf>,
}

/// Everything an action's placeholders and requirements are filled from.
pub struct Context<'a> {
    pub root: &'a Path,
    pub config: &'a Config,
    pub version: Option<&'a Version>,
    pub status: Option<&'a VersionStatus>,
    pub toolchains: bool,
    pub platform: Platform,
    /// The level an action is run for (`{level}`, two digits: the level editor's per-level
    /// projects). None while an action is only listed: `{level}` is then level 00, so that
    /// "is the project there" has an answer.
    pub level: Option<u32>,
    /// A file or folder the player chose for this run (`{path}`: a pack to add, an edited export
    /// to import), absolute. None while an action is only listed.
    pub path: Option<&'a str>,
    /// The choice `{option}` stands for, one of the action's `options`.
    pub option: Option<&'a str>,
}

/// What the UI gives a run besides the action's name: the level, a chosen path, an option.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Inputs {
    pub level: Option<u32>,
    pub path: Option<String>,
    pub option: Option<String>,
}

/// The checkout's actions, and the level editor's when OpenRAC Editor is downloaded
/// (editor_install.rs): it brings its own, beside each version's. A checkout plays the games the
/// installed launcher carries when it has not built them itself (installed_copy.rs).
pub fn load(root: &Path) -> Result<ActionFile, String> {
    let mut file = load_own(root)?;
    if !standalone(root) {
        if let Some(copy) = crate::installed_copy::find() {
            crate::installed_copy::apply(&mut file, root, &copy);
        }
    }
    if let Some(editor) = crate::editor_install::find() {
        for (key, list) in file.versions.iter_mut() {
            for action in editor.actions(key) {
                if !list.iter().any(|a| a.id == action.id) {
                    list.push(action);
                }
            }
        }
    }
    Ok(file)
}

/// The checkout's actions.json alone.
pub fn load_own(root: &Path) -> Result<ActionFile, String> {
    let path = under(root, FILE);
    let text = std::fs::read_to_string(&path).map_err(|e| format!("cannot read {}: {e}", path.display()))?;
    parse(&text).map_err(|e| format!("{}: {e}", path.display()))
}

pub fn parse(text: &str) -> Result<ActionFile, String> {
    let file: ActionFile = serde_json::from_str(text).map_err(|e| e.to_string())?;
    if file.format != 1 {
        return Err(format!("format {} is newer than this launcher reads (1): update the launcher", file.format));
    }
    Ok(file)
}

impl ActionFile {
    pub fn find(&self, scope: &Scope, id: &str) -> Option<&Action> {
        let list = match scope {
            Scope::Repository => &self.repository,
            Scope::Version(key) => self.versions.get(key)?,
        };
        list.iter().find(|a| a.id == id)
    }

    /// Whether action `id` of `scope` plays a game: a version's action of kind `play`. The
    /// launcher follows a play for Discord's presence and, on Android, starts it as an activity of
    /// its own instead of a program. A repository action never plays.
    pub fn is_play(&self, scope: &Scope, id: &str) -> bool {
        matches!(scope, Scope::Version(_)) && self.find(scope, id).is_some_and(|a| a.kind == Kind::Play)
    }

    /// Every mistake in the file, checked against the checkout's catalogue:
    /// unknown versions, duplicate ids, unknown placeholders, runnable actions
    /// without a program. Run by the tests, so CI catches them.
    pub fn problems(&self, catalog: &Catalog) -> Vec<String> {
        let mut problems = Vec::new();
        let keys = catalog.version_keys();
        let mut scopes: Vec<(String, &Vec<Action>)> = vec![("repository".into(), &self.repository)];
        for (key, list) in &self.versions {
            if !keys.contains(key) {
                problems.push(format!("{key}: no such version in games/*/game.json"));
            }
            scopes.push((key.clone(), list));
        }
        for (scope, list) in scopes {
            let mut ids: Vec<&str> = Vec::new();
            for action in list {
                let at = format!("{scope}: {}", action.id);
                if ids.contains(&action.id.as_str()) {
                    problems.push(format!("{at}: duplicate id"));
                }
                ids.push(&action.id);
                if action.state != State::Planned && action.program.is_none() {
                    problems.push(format!("{at}: {:?} but no program", action.state));
                }
                if action.state == State::Planned && action.todo.is_none() {
                    problems.push(format!("{at}: planned, so it needs a todo saying what is missing"));
                }
                let needs = action.needs.iter().map(|n| &n.path);
                let texts =
                    action.program.iter().chain(&action.args).chain(&action.cwd).chain(needs).chain(&action.makes);
                for text in texts {
                    for name in placeholders(text) {
                        if !PLACEHOLDERS.contains(&name.as_str()) {
                            problems.push(format!("{at}: unknown placeholder {{{name}}} in {text:?}"));
                        }
                        if scope == "repository" && VERSION_ONLY.contains(&name.as_str()) {
                            problems.push(format!("{at}: {{{name}}} needs a version"));
                        }
                    }
                }
                let uses_option = action.args.iter().any(|a| placeholders(a).iter().any(|n| n == "option"));
                if uses_option && action.options.is_empty() && !action.free_option {
                    problems.push(format!("{at}: uses {{option}} but lists no options"));
                }
                if action.warning.as_deref().is_some_and(|w| w.trim().is_empty()) {
                    problems.push(format!("{at}: an empty warning"));
                }
                if action.requires.contains(&Requirement::Artifact) && action.artifact.is_none() {
                    problems.push(format!("{at}: requires an artifact but names none"));
                }
            }
        }
        problems
    }
}

/// Placeholders that only mean something for a version.
const VERSION_ONLY: &[&str] =
    &["dir", "disc", "boot", "serial", "key", "data", "projects", "levels", "packed", "states"];

/// The `{name}`s in `text`.
fn placeholders(text: &str) -> Vec<String> {
    let mut names = Vec::new();
    let mut rest = text;
    while let Some(start) = rest.find('{') {
        let Some(len) = rest[start + 1..].find('}') else { break };
        names.push(rest[start + 1..start + 1 + len].to_string());
        rest = &rest[start + 1 + len + 1..];
    }
    names
}

impl Action {
    /// Whether the action can run in `ctx`, and if not, why.
    pub fn view(&self, ctx: &Context) -> ActionView {
        let blockers = self.blockers(ctx);
        ActionView {
            id: self.id.clone(),
            label: self.label.clone(),
            description: self.description.clone(),
            kind: self.kind,
            area: self.area,
            state: self.state,
            detached: self.detached,
            docs: self.docs.clone(),
            todo: self.todo.clone(),
            this_platform: self.runs_on(ctx.platform),
            runnable: blockers.is_empty(),
            blockers,
            done: match &self.makes {
                Some(made) => fill(made, ctx, None).is_ok_and(|p| abs(ctx.root, &p).exists()),
                None => self.artifact_path(ctx).is_ok_and(|p| p.exists()),
            },
            // Android plays the game its APK carries, so its Play never misses a program.
            missing_artifact: ctx.platform != Platform::Android
                && self.requires.contains(&Requirement::Artifact)
                && !self.artifact_path(ctx).is_ok_and(|p| p.exists()),
            developer: self.developer,
            warning: self.warning.clone(),
        }
    }

    /// Whether the launcher lists the action with `config`: a developer's one only with Developer
    /// tools on.
    pub fn shown(&self, config: &Config) -> bool {
        !self.developer || config.developer
    }

    /// Whether the action is for `platform`: one of its `platforms`, or any when it lists none.
    /// Android has no shell, editor or compiler: only a play action, which starts the game's
    /// activity (src-tauri/src/android.rs), runs there unless it names Android, as the steps that
    /// get the levels ready do (they run on the Python the APK carries).
    fn runs_on(&self, platform: Platform) -> bool {
        if self.platforms.is_empty() {
            platform != Platform::Android || self.kind == Kind::Play
        } else {
            self.platforms.contains(&platform)
        }
    }

    fn blockers(&self, ctx: &Context) -> Vec<String> {
        let mut out = Vec::new();
        if !self.shown(ctx.config) {
            out.push("for developers only: turn on Developer tools in Settings".to_string());
            return out;
        }
        if self.state == State::Planned {
            out.push("not connected to the launcher yet".to_string());
            return out;
        }
        if !self.runs_on(ctx.platform) {
            let names: Vec<_> = self.platforms.iter().map(|p| p.name()).collect();
            out.push(if names.is_empty() {
                "runs on a computer only".to_string()
            } else {
                format!("runs on {} only", names.join(" and "))
            });
        }
        for need in &self.requires {
            let missing = match need {
                Requirement::Disc => (ctx.status.map(|s| s.disc.state) != Some(DiscState::Found))
                    .then_some("your disc image (choose it in Storage)"),
                Requirement::Inputs => {
                    (!ctx.status.is_some_and(|s| s.inputs_ready)).then_some("the inputs Place inputs puts in the game")
                }
                Requirement::Toolchains => (!ctx.toolchains).then_some("the compilers in toolchains/"),
                Requirement::Python => ctx.config.python.is_none().then_some("Python (Settings)"),
                Requirement::Editor => {
                    match crate::editor_install::find() {
                        None => out.push("needs OpenRAC Editor (Mods, Level editor: Download)".to_string()),
                        Some(editor) => out.extend(editor.problem(ctx.root)),
                    }
                    None
                }
                Requirement::Docker => {
                    (ctx.config.docker.is_none() && crate::detect::which("docker").is_none()).then_some("Docker")
                }
                Requirement::Artifact => {
                    if !self.artifact_path(ctx).is_ok_and(|p| p.exists()) {
                        // As written in actions.json, with its placeholders filled ({level}).
                        let named = self.artifact.as_deref().unwrap_or("its artifact");
                        let what = fill(named, ctx, None).unwrap_or_else(|_| named.to_string());
                        out.push(format!("needs {what}, which an earlier step makes"));
                    }
                    None
                }
            };
            if let Some(what) = missing {
                out.push(format!("needs {what}"));
            }
        }
        for need in &self.needs {
            if !fill(&need.path, ctx, None).is_ok_and(|p| abs(ctx.root, &p).exists()) {
                out.push(format!("needs {}", need.from));
            }
        }
        out
    }

    /// The command line for this action, or why it cannot run.
    pub fn plan(&self, ctx: &Context) -> Result<Plan, String> {
        let blockers = self.blockers(ctx);
        if !blockers.is_empty() {
            return Err(format!("{}: {}", self.label, blockers.join("; ")));
        }
        let program = self.program.as_deref().ok_or_else(|| format!("{} has no program", self.label))?;
        // Only the stock Play action accepts the per-launch online policy.
        let online = self.kind == Kind::Play && self.id == "play" && ctx.option == Some("online");
        if let Some(option) = ctx.option.filter(|_| !online) {
            if !self.free_option && !self.options.iter().any(|o| o == option) {
                return Err(format!("{}: {option:?} is not one of {}", self.label, self.options.join(", ")));
            }
        }
        let fill = |text: &str| fill(text, ctx, self.artifact_path(ctx).ok().as_deref());
        let program = PathBuf::from(fill(program)?);
        let mut args = self.args.iter().map(|a| fill(a)).collect::<Result<Vec<_>, _>>()?;
        if self.id == "overrides-stack" && !args.iter().any(|a| a == "--disc") {
            if let Some(disc) = ctx.status.and_then(|s| s.disc.path.as_ref()) {
                args.extend(["--disc".to_string(), disc.display().to_string()]);
            }
        }
        // The Mods switch under Play: off (the default), the game loads none of the native
        // mods the Mods tab switched on (docs/port/MODS.md). On, the game is told where the launcher
        // keeps the list, in the game's set-up folder in the per-user install folder, so that the
        // port never guesses it: the same in a checkout and in an installed launcher, whose own
        // folder is read-only.
        if self.kind == Kind::Play {
            let with_mods = ctx.config.play_with_mods && !online;
            if online {
                let mut skip_path = false;
                args.retain(|arg| {
                    if std::mem::take(&mut skip_path) {
                        return false;
                    }
                    skip_path = matches!(arg.as_str(), "--mods" | "--plugins");
                    !skip_path && !matches!(arg.as_str(), "--map" | "--destinations" | "--ship-map" | "--no-mods")
                });
            }
            if !with_mods {
                args.push("--no-mods".to_string());
            } else if let Ok(data) = fill("{data}") {
                args.push("--plugins".to_string());
                args.push(PathBuf::from(data).join("plugins").join(crate::plugins::LIST).display().to_string());
            }
            // An older port must refuse a map session rather than play its files as a campaign
            // replacement (which would also allow it to save over the campaign's card).
            if with_mods
                && args.windows(2).any(|pair| pair[0] == "--mods" && Path::new(&pair[1]).join("map.json").is_file())
            {
                args.push("--map".to_string());
            }
            if with_mods
                && args
                    .windows(2)
                    .any(|pair| pair[0] == "--mods" && Path::new(&pair[1]).join("destinations.json").is_file())
            {
                args.push("--destinations".to_string());
            }
        }
        let cwd = match (&self.cwd, ctx.version) {
            (Some(cwd), _) => abs(ctx.root, &fill(cwd)?),
            (None, Some(version)) => under(ctx.root, &version.dir),
            (None, None) => ctx.root.to_path_buf(),
        };
        // A folder that is not there cannot be started in (Windows: "the directory name is
        // invalid", error 267): the copy an installer carries has no folder for each version.
        let cwd = if cwd.is_dir() { cwd } else { ctx.root.to_path_buf() };
        let title = match ctx.version {
            Some(v) => format!("{} · {} ({})", self.label, v.title, v.region),
            None => self.label.clone(),
        };
        let mut env = Vec::new();
        // The bake transcript identifies the running launcher even when it uses another checkout.
        if self.area == Area::Editor {
            // OpenRAC Editor's tools find this OpenRAC's extractor by it (openrac_root.py).
            env.push(("OPENRAC_ROOT".to_string(), crate::detect::plain(ctx.root).display().to_string()));
        }
        if self.id == crate::enhanced::BAKE_ACTION {
            env.push(("OPENRAC_LAUNCHER_VERSION".to_string(), env!("CARGO_PKG_VERSION").to_string()));
        }
        // Developer tools on: the native port offers its developer features (a level select in the
        // front end's Options).
        if self.kind == Kind::Play && ctx.config.developer {
            env.push(("OPENRAC_DEVELOPER".to_string(), "1".to_string()));
        }
        // Settings, "Theme": the game's options drawer wears the launcher's colours (theme.rs).
        if self.kind == Kind::Play {
            let game = ctx.version.map(|v| v.game.as_str());
            env.push((
                crate::theme::ENV.to_string(),
                crate::theme::ui_colors(&ctx.config.theme, game, ctx.config.game_colors),
            ));
        }
        // The save folder (Saves, Move): the game keeps its memory card in the player's own folder
        // (`--cards`, port/game/common/program/options.cpp), the one the save manager reads too.
        // Only for the port's own program (it takes --data); Android keeps its files in one place.
        if self.kind == Kind::Play && !matches!(ctx.platform, Platform::Android) && args.iter().any(|a| a == "--data") {
            if let (Some(v), Some(dir)) = (ctx.version, ctx.config.save_dir.as_deref()) {
                let theirs = args.iter().any(|a| a == "--cards" || a == "--no-card");
                if !dir.as_os_str().is_empty() && !v.serial.is_empty() && !theirs {
                    let card = crate::saves::card_dir_in(Some(dir), &v.serial);
                    args.extend(["--cards".to_string(), card.display().to_string()]);
                }
            }
        }
        // Settings, "Multiplayer name": the name online mods show the other players
        // (multiplayer.rs); one that is not valid is left out, and the mod uses its own.
        if self.kind == Kind::Play && crate::multiplayer::is_valid(&ctx.config.multiplayer_name) {
            env.push((crate::multiplayer::ENV.to_string(), ctx.config.multiplayer_name.clone()));
        }
        if self.kind == Kind::Play && crate::multiplayer::is_valid_key(&ctx.config.multiplayer_key) {
            env.push((crate::multiplayer::KEY_ENV.to_string(), ctx.config.multiplayer_key.clone()));
        }
        // Settings, "Multiplayer server": where every game's online play goes, the official
        // server unless the player named another (multiplayer.rs).
        if self.kind == Kind::Play {
            env.push((crate::multiplayer::SERVER_ENV.to_string(), crate::multiplayer::server(ctx.config)));
            if ctx.version.is_some_and(|v| v.game == "rac3") {
                env.push(("OPENRAC_SERVER_CATALOG".into(), crate::server_list::catalog()?));
                env.push(("OPENRAC_SERVER_STATUS".into(), crate::server_list::city_status()?));
            }
        }
        // Settings, "Detailed game logs": the port's verbose log (port/common/log.h).
        if self.kind == Kind::Play && ctx.config.detailed_game_log {
            env.push(("OPENRAC_LOG".to_string(), "verbose".to_string()));
        }
        // The renderer: the game's own pick on its page, else the default. On the desktops the
        // default is Settings' Renderer; on macOS Vulkan is shown as Metal and runs through the
        // bundle's MoltenVK. On Android the default is the Graphics setting (OpenracPlugin.kt),
        // and a game's own pick overrides it: this environment comes last there.
        if self.kind == Kind::Play {
            let game = ctx.version.map(|v| v.game.as_str()).unwrap_or_default();
            match ctx.platform {
                Platform::Windows | Platform::Linux | Platform::Macos => {
                    if ctx.config.renderer_of(game) == "vulkan" {
                        env.push(("OPENRAC_GL_API".to_string(), "vulkan".to_string()));
                    }
                }
                Platform::Android => {
                    if let Some(picked) = ctx.config.game_renderers.get(game) {
                        let api = if crate::config::renderer_for(picked) == "vulkan" { "vulkan" } else { "es" };
                        env.push(("OPENRAC_GL_API".to_string(), api.to_string()));
                    }
                    // The game's GPU driver: OpenracPlugin.kt reads it and sets the port's
                    // OPENRAC_GPU_DRIVER_* from the package.
                    if let Some(driver) = ctx.config.game_gpu_drivers.get(game) {
                        env.push((GPU_DRIVER_ENV.to_string(), driver.clone()));
                    }
                }
                Platform::Ios => {}
            }
        }
        // The Mods tab's Enhanced graphics (enhanced.rs): with `enhanced_rendering = 1` in the
        // version's settings file the game draws with Vulkan, the one renderer that has it, and
        // takes the probe bakes made from the player's levels. Off, nothing is added. On Android
        // too: the game's activity is started with this environment (src-tauri/src/android.rs).
        if self.kind == Kind::Play {
            if let (Some(v), Ok(data)) = (ctx.version, fill("{data}")) {
                if crate::enhanced::supported(&v.game, &v.name) {
                    let file = crate::differences::settings_file(&crate::saves::data_home(), &v.game, &v.name);
                    let text = std::fs::read_to_string(file).unwrap_or_default();
                    if let Some((more_env, more_args)) =
                        crate::enhanced::play_additions(&text, Path::new(&data), &v.name)
                    {
                        for (key, value) in more_env {
                            if key == "OPENRAC_GL_API" {
                                // Enhanced graphics takes precedence over the renderer setting.
                                env.retain(|(k, _)| *k != key);
                                env.push((key, value));
                            } else if !env.iter().any(|(k, _)| *k == key) {
                                env.push((key, value));
                            }
                        }
                        args.extend(more_args);
                    }
                }
            }
        }
        // A game's Texture packs, "Save the game's textures while you play" (texture_packs.rs):
        // the dump folder in the data home, for the port to write each texture it meets into.
        if self.kind == Kind::Play {
            if let Some(v) = ctx.version {
                if let Some(pair) = crate::texture_packs::play_env(&crate::saves::data_home(), &v.game, &v.name) {
                    if !env.iter().any(|(k, _)| *k == pair.0) {
                        env.push(pair);
                    }
                }
                if let Some(path) =
                    crate::texture_packs::pcsx2::selected_for(&crate::saves::data_home(), &v.game, &v.name, &v.serial)?
                {
                    let key = crate::texture_packs::pcsx2::ENV;
                    env.retain(|(name, _)| name != key);
                    env.push((key.to_string(), path.display().to_string()));
                }
            }
        }
        let output = match &self.output {
            Some(output) => Some(abs(ctx.root, &fill(output)?)),
            None => None,
        };
        Ok(Plan { title, program, args, cwd, detached: self.detached, env, output })
    }
}

impl Action {
    /// The arguments with their placeholders filled in, and the artifact, whether or not the
    /// action can run now: what a page shows about an action's files before it runs.
    pub fn filled(&self, ctx: &Context) -> Result<(Vec<String>, Option<PathBuf>), String> {
        let artifact = self.artifact_path(ctx).ok();
        let args = self.args.iter().map(|a| fill(a, ctx, artifact.as_deref())).collect::<Result<Vec<_>, _>>()?;
        Ok((args, artifact))
    }

    /// `artifact`, filled in and absolute.
    fn artifact_path(&self, ctx: &Context) -> Result<PathBuf, String> {
        let artifact = self.artifact.as_deref().ok_or_else(|| format!("{} names no artifact", self.label))?;
        let filled = fill(artifact, ctx, None)?;
        let full_path = abs(ctx.root, &filled);
        if !cfg!(windows) && filled.ends_with(".exe") {
            // A program built here: without .exe, and on macOS in its application bundle.
            let without_exe = crate::program_path(abs(ctx.root, &filled[..filled.len() - 4]));
            if without_exe.exists() || !full_path.exists() {
                return Ok(without_exe);
            }
        }
        Ok(full_path)
    }
}

/// A path that may be relative to the checkout, absolute.
fn abs(root: &Path, path: &str) -> PathBuf {
    let p = Path::new(path);
    if p.is_absolute() {
        p.to_path_buf()
    } else {
        under(root, path)
    }
}

/// Whether `root` is the copy an installer carries (bundle_standalone.py), not a checkout.
fn standalone(root: &Path) -> bool {
    root.join("STANDALONE").is_file()
}

/// `text` with its placeholders filled in from `ctx` (and `{artifact}` from `artifact`).
fn fill(text: &str, ctx: &Context, artifact: Option<&Path>) -> Result<String, String> {
    let mut out = text.to_string();
    for name in placeholders(text) {
        let value = match (name.as_str(), artifact) {
            ("artifact", Some(path)) => path.display().to_string(),
            ("artifact", None) => return Err("{artifact} needs the action's artifact".into()),
            _ => value(&name, ctx)?,
        };
        out = out.replace(&format!("{{{name}}}"), &value);
    }
    Ok(out)
}

fn value(name: &str, ctx: &Context) -> Result<String, String> {
    // Without Windows' `\\?\` prefix (detect::plain): a build that bakes a program's path into a
    // `cmd /C` line (CMake's hostgen step) cannot start a program named that way.
    let path = |p: &Option<PathBuf>, what: &str| {
        p.as_ref()
            .map(|p| crate::detect::plain(p).display().to_string())
            .ok_or_else(|| format!("{what} is not set (Settings)"))
    };
    let version = || ctx.version.ok_or_else(|| format!("{{{name}}} needs a version"));
    Ok(match name {
        "root" => ctx.root.display().to_string(),
        "python" => path(&ctx.config.python, "Python")?,
        "editor" | "editor_tools" => {
            let editor =
                crate::editor_install::find().ok_or("OpenRAC Editor is not downloaded (Mods, Level editor)")?;
            let path = if name == "editor" {
                editor.program().ok_or("OpenRAC Editor has no program for this system")?
            } else {
                editor.tools()
            };
            crate::detect::plain(&path).display().to_string()
        }
        // The level editor's folders for the version: in a checkout under its assets/, in the
        // copy an installer carries (read-only) in the game's data folder.
        "projects" | "levels" | "packed" => {
            let v = version()?;
            let kind = match name {
                "projects" => "levels",
                "levels" => "port",
                _ => "packed",
            };
            match (standalone(ctx.root), ctx.config.install_dir.as_ref()) {
                (true, Some(install)) => {
                    crate::install::data_dir(install, &v.game).join(kind).join(&v.name).display().to_string()
                }
                (true, None) => return Err("the install folder is not set (Settings)".into()),
                (false, _) => under(ctx.root, &format!("assets/{kind}/{}", v.key)).display().to_string(),
            }
        }
        // The game's states program, which the editor runs to see how a level starts its mobys
        // (docs/port/MOBY_STATES.md): in the build folder, as a carried copy has it too.
        "states" => {
            let v = version()?;
            let exe = if cfg!(windows) { ".exe" } else { "" };
            under(ctx.root, &format!("port/build/release/openrac-{}-{}-states{exe}", v.game, v.name))
                .display()
                .to_string()
        }
        "docker" => match &ctx.config.docker {
            Some(p) => p.display().to_string(),
            None => "docker".to_string(),
        },
        "dir" => under(ctx.root, &version()?.dir).display().to_string(),
        "serial" => version()?.serial.clone(),
        "key" => version()?.key.clone(),
        "disc" => {
            let status = ctx.status.ok_or("no disc status")?;
            status.disc.path.as_ref().map(|p| p.display().to_string()).ok_or("the disc image was not found")?
        }
        "boot" => {
            let boot = ctx.status.and_then(|s| s.boot.as_ref()).ok_or("this version places no boot executable")?;
            under(ctx.root, &boot.path).display().to_string()
        }
        // The folder setting the game up from the disc wrote (install.rs), which the port reads.
        "data" => {
            let install = ctx.config.install_dir.as_ref().ok_or("the install folder is not set (Settings)")?;
            crate::install::data_dir(install, &version()?.game).display().to_string()
        }
        "level" => format!("{:02}", ctx.level.unwrap_or(0)),
        // A chosen file or folder: absolute and there, so a relative one cannot reach into the
        // working folder.
        "path" => {
            let path = ctx.path.ok_or("choose a file or folder first")?;
            if !Path::new(path).is_absolute() || !Path::new(path).exists() {
                return Err(format!("{path} is not there"));
            }
            path.to_string()
        }
        "option" => ctx.option.ok_or("{option} needs a choice")?.to_string(),
        other => return Err(format!("unknown placeholder {{{other}}}")),
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testing::checkout;

    /// Going Commando plays (prebuilt, like rac1): none of its actions call it early access or
    /// say the game is not playable. It plays its edited levels with its mods; packing them back
    /// is OpenRAC Editor's action (editor_install.rs), not the checkout's.
    #[test]
    fn going_commando_is_not_early_access() {
        let file = load_own(&checkout()).unwrap();
        for key in ["rac2/ntsc", "rac2/pal", "rac2/ntsc2"] {
            let list = &file.versions[key];
            let play = list.iter().find(|a| a.id == "play").unwrap_or_else(|| panic!("{key} has no play"));
            assert_ne!(play.state, State::Planned, "{key} play");
            assert!(list.iter().any(|a| a.id == "play-edited"), "{key} has no play-edited");
            let stack = list.iter().find(|a| a.id == "overrides-stack").expect("overrides-stack");
            assert!(stack.args.iter().any(|a| a == "--packed"), "{key}: the stack leaves the packed levels out");
            for a in list {
                let text = a.description.to_lowercase();
                assert!(!text.contains("early access"), "{key} {}: {}", a.id, a.description);
                assert!(!text.contains("not playable"), "{key} {}", a.id);
            }
        }
    }

    #[test]
    fn structured_options_stay_one_argument_and_require_opt_in() {
        let config = Config::default();
        let payload = r#"{"name":"Music +4%","speed":1.04}"#;
        let ctx = Context {
            root: Path::new("."),
            config: &config,
            version: None,
            status: None,
            toolchains: false,
            platform: Platform::Linux,
            level: None,
            path: None,
            option: Some(payload),
        };
        let mut action: Action = serde_json::from_str(
            r#"{"id":"recipe","label":"Recipe","kind":"edit","state":"connected","program":"python",
            "args":["--settings","{option}"],"freeOption":true}"#,
        )
        .unwrap();
        assert_eq!(action.plan(&ctx).unwrap().args, ["--settings", payload]);
        action.free_option = false;
        assert!(action.plan(&ctx).unwrap_err().contains("not one of"));
    }

    #[test]
    fn the_checkouts_actions_json_is_valid() {
        let root = checkout();
        let catalog = crate::catalog::load(&root).unwrap();
        let file = load(&root).expect("launcher/actions.json parses");
        assert_eq!(file.problems(&catalog), Vec::<String>::new());
        // Every version has an entry, even if all its actions are planned.
        for key in catalog.version_keys() {
            assert!(file.versions.contains_key(&key), "launcher/actions.json has no entry for {key}");
        }
        // Every document an action points to exists.
        let docs = file.repository.iter().chain(file.versions.values().flatten()).filter_map(|a| a.docs.as_ref());
        for doc in docs {
            let path = doc.split('#').next().unwrap();
            assert!(under(&root, path).exists(), "{doc} does not exist");
        }
    }

    /// A file an action needs is made by a step that runs on the same platform: else Play waits
    /// for a step the platform never offers (rac1 on Android waited for the disc's files).
    #[test]
    fn every_need_is_made_on_the_platforms_that_need_it() {
        let file = load_own(&checkout()).unwrap();
        let platforms = [Platform::Windows, Platform::Linux, Platform::Macos, Platform::Android];
        let mut missing = Vec::new();
        for (key, list) in &file.versions {
            for action in list.iter().filter(|a| a.state != State::Planned) {
                for platform in platforms.into_iter().filter(|p| action.runs_on(*p)) {
                    for need in &action.needs {
                        let made = list.iter().any(|a| {
                            a.runs_on(platform)
                                && [&a.makes, &a.artifact].iter().any(|m| m.as_ref() == Some(&need.path))
                        });
                        if !made {
                            missing.push(format!(
                                "{key} {} on {platform:?}: nothing there makes {}",
                                action.id, need.path
                            ));
                        }
                    }
                }
            }
        }
        assert_eq!(missing, Vec::<String>::new());
    }

    #[test]
    fn only_a_versions_play_action_plays() {
        let file = parse(
            r#"{"format": 1,
                "repository": [{"id": "play", "label": "P", "kind": "play"}],
                "versions": {"rac1/pal": [{"id": "play", "label": "Play", "kind": "play"},
                                          {"id": "build", "label": "Build", "kind": "build"}]}}"#,
        )
        .unwrap();
        let pal = Scope::Version("rac1/pal".into());
        assert!(file.is_play(&pal, "play"));
        assert!(!file.is_play(&pal, "build"));
        assert!(!file.is_play(&pal, "gone"));
        assert!(!file.is_play(&Scope::Version("rac9/pal".into()), "play"));
        assert!(!file.is_play(&Scope::Repository, "play"), "a repository action never plays");
    }

    #[test]
    fn rejects_mistakes() {
        let catalog = crate::catalog::load(&checkout()).unwrap();
        let file = parse(
            r#"{"format": 1,
                "repository": [{"id": "a", "label": "A", "kind": "setup", "state": "connected",
                                "program": "{python}", "args": ["{disc}"]}],
                "versions": {"rac9/pal": [],
                             "rac1/pal": [{"id": "b", "label": "B", "kind": "build", "state": "unverified"},
                                          {"id": "b", "label": "B", "kind": "build", "todo": "x",
                                           "args": ["{nope}"]},
                                          {"id": "c", "label": "C", "kind": "play", "todo": "x",
                                           "warning": " "}]}}"#,
        )
        .unwrap();
        let problems = file.problems(&catalog);
        let expect = [
            "repository: a: {disc} needs a version",
            "rac9/pal: no such version",
            "rac1/pal: b: Unverified but no program",
            "rac1/pal: b: duplicate id",
            "rac1/pal: b: unknown placeholder {nope}",
            "rac1/pal: c: an empty warning",
        ];
        for want in expect {
            assert!(problems.iter().any(|p| p.starts_with(want)), "missing {want:?} in {problems:?}");
        }
        assert!(parse(r#"{"format": 2}"#).is_err());
        assert!(parse(r#"{"format": 1, "extra": true}"#).is_err());
    }

    /// A bake using a different checkout still reports this launcher's actual compiled version.
    #[test]
    fn bake_plan_passes_running_launcher_version() {
        let root = checkout();
        let config = Config::default();
        let ctx = Context {
            root: &root,
            config: &config,
            version: None,
            status: None,
            toolchains: false,
            platform: Platform::current(),
            level: None,
            path: None,
            option: None,
        };
        let action: Action = serde_json::from_str(
            r#"{"id": "probe-bake", "label": "Bake", "kind": "build", "state": "unverified", "program": "python"}"#,
        )
        .unwrap();
        let plan = action.plan(&ctx).unwrap();
        assert!(plan.env.contains(&("OPENRAC_LAUNCHER_VERSION".to_string(), env!("CARGO_PKG_VERSION").to_string())));
    }

    #[test]
    fn a_developers_action_runs_only_with_developer_tools_on() {
        let root = checkout();
        let catalog = crate::catalog::load(&root).unwrap();
        let version = catalog.version("rac1/pal").unwrap();
        let status = crate::status::version_status(&root, version);
        let action: Action = serde_json::from_str(
            r#"{"id": "p", "label": "Play", "kind": "play", "state": "unverified", "program": "make",
                "developer": true, "warning": "Expect crashes."}"#,
        )
        .unwrap();
        let player = Config::default();
        let developer = Config { developer: true, ..Config::default() };
        let ctx = |config| Context {
            root: &root,
            config,
            version: Some(version),
            status: Some(&status),
            toolchains: false,
            platform: Platform::Linux,
            level: None,
            path: None,
            option: None,
        };

        // A player is not offered it, and cannot start it by its name either.
        assert!(!action.shown(&player));
        let view = action.view(&ctx(&player));
        assert!(!view.runnable);
        assert_eq!(view.blockers, ["for developers only: turn on Developer tools in Settings"]);
        let refused = action.plan(&ctx(&player)).unwrap_err();
        assert!(refused.contains("for developers only"), "{refused}");

        // A developer is, with its warning to confirm.
        assert!(action.shown(&developer));
        let view = action.view(&ctx(&developer));
        assert!(view.runnable && view.developer, "{:?}", view.blockers);
        assert_eq!(view.warning.as_deref(), Some("Expect crashes."));
        assert!(action.plan(&ctx(&developer)).is_ok());

        // Without the field an action is everyone's, and warns of nothing.
        let everyone: Action = serde_json::from_str(
            r#"{"id": "b", "label": "B", "kind": "build", "state": "unverified", "program": "make"}"#,
        )
        .unwrap();
        assert!(everyone.shown(&player));
        let view = everyone.view(&ctx(&player));
        assert!(view.runnable && !view.developer && view.warning.is_none());
    }

    /// Up Your Arsenal's actions (rac3/pal and rac3/ntsc) run with the launcher's default settings,
    /// as the other games' do: no switch stands before them.
    #[test]
    fn rac3_actions_need_no_switch() {
        let action: Action = serde_json::from_str(
            r#"{"id": "p", "label": "Play", "kind": "play", "state": "unverified", "program": "make"}"#,
        )
        .unwrap();
        let root = checkout();
        let catalog = crate::catalog::load(&root).unwrap();
        let base = catalog.version("rac1/pal").unwrap();
        let status = crate::status::version_status(&root, base);
        let config = Config::default();
        let home = tempfile::tempdir().unwrap();
        for (key, game) in [
            ("rac3/pal", "rac3"),
            ("rac3/ntsc", "rac3"),
            ("rac1/pal", "rac1"),
            ("rac2/pal", "rac2"),
            ("rac4/pal", "rac4"),
        ] {
            let version = Version { key: key.into(), game: game.into(), ..base.clone() };
            let ctx = Context {
                root: &root,
                config: &config,
                version: Some(&version),
                status: Some(&status),
                toolchains: false,
                platform: Platform::Linux,
                level: None,
                path: None,
                option: None,
            };
            let view = action.view(&ctx);
            assert!(view.runnable, "{key}: {:?}", view.blockers);
            assert!(view.blockers.is_empty(), "{key}");
            crate::saves::with_data_home(home.path(), || {
                let plan = action.plan(&ctx).unwrap();
                let catalog = plan.env.iter().find(|(name, _)| name == "OPENRAC_SERVER_CATALOG");
                assert_eq!(catalog.map(|(_, value)| value.as_str()), (game == "rac3").then_some("1\t0"), "{key}");
                let status = plan.env.iter().find(|(name, _)| name == "OPENRAC_SERVER_STATUS");
                assert_eq!(status.map(|(_, value)| value.as_str()), (game == "rac3").then_some("1"), "{key}");
            });
        }
    }

    /// A tool path with Windows' `\\?\` prefix (Tauri's resource folder adds it to the bundled
    /// Python) is filled in without it: Going Commando's build on Windows started hostgen through
    /// `cmd /C "\\?\D:\...\python.exe"`, which cmd cannot find.
    #[test]
    fn a_tool_path_is_filled_in_without_the_verbatim_prefix() {
        let config = Config {
            python: Some(PathBuf::from(r"\\?\D:\claude code\openrac\python\python.exe")),
            ..Config::default()
        };
        let ctx = Context {
            root: Path::new("."),
            config: &config,
            version: None,
            status: None,
            toolchains: false,
            platform: Platform::Windows,
            level: None,
            path: None,
            option: None,
        };
        assert_eq!(value("python", &ctx).unwrap(), r"D:\claude code\openrac\python\python.exe");
    }

    /// A Play whose program is not there says so (`missing_artifact`), so that the launcher offers
    /// a build for it and never reading the levels again, which cannot make the program: Going
    /// Commando in launcher 1.0.0, which carried neither its program nor a way to build it, sent
    /// the player round "Rebuild" (the levels again) forever.
    #[test]
    fn a_play_without_its_program_says_its_artifact_is_missing() {
        let dir = tempfile::tempdir().unwrap();
        let program = dir.path().join("openrac-rac2-ntsc");
        let play: Action = serde_json::from_str(&format!(
            r#"{{"id": "play", "label": "Play", "kind": "play", "state": "unverified", "program": "{{artifact}}",
                "requires": ["artifact"], "artifact": {}}}"#,
            serde_json::to_string(&program.to_string_lossy()).unwrap()
        ))
        .unwrap();
        let config = Config::default();
        let ctx = Context {
            root: dir.path(),
            config: &config,
            version: None,
            status: None,
            toolchains: false,
            platform: Platform::Linux,
            level: None,
            path: None,
            option: None,
        };
        // Android plays the game its APK carries: its Play never misses a program, so Rebuild
        // there stays the levels read again.
        let on_android = Context { platform: Platform::Android, ..ctx };
        assert!(!play.view(&on_android).missing_artifact);
        let view = play.view(&ctx);
        assert!(view.missing_artifact && !view.runnable && !view.done, "{view:?}");
        std::fs::write(&program, "").unwrap();
        let view = play.view(&ctx);
        assert!(!view.missing_artifact && view.runnable && view.done, "{view:?}");

        // An action that does not need its artifact to run (an export, which makes it) is never
        // missing it.
        let export: Action = serde_json::from_str(
            r#"{"id": "port-levels", "label": "Levels", "kind": "build", "state": "unverified",
                "program": "make", "artifact": "/nowhere/levels-20.json"}"#,
        )
        .unwrap();
        assert!(!export.view(&ctx).missing_artifact);
    }

    #[test]
    fn plans_fill_placeholders_and_report_blockers() {
        // Play reads the version's settings file (Enhanced graphics): an empty data folder, not
        // the settings of whoever runs the tests.
        let home = std::env::temp_dir().join(format!("openrac-plans-{}", std::process::id()));
        crate::saves::with_data_home(&home, plans_fill_placeholders_and_report_blockers_in_home);
    }

    fn plans_fill_placeholders_and_report_blockers_in_home() {
        let root = checkout();
        let catalog = crate::catalog::load(&root).unwrap();
        let version = catalog.version("rac1/pal").unwrap();
        let status = crate::status::version_status(&root, version);
        let action: Action = serde_json::from_str(
            r#"{"id": "x", "label": "Extract", "kind": "edit", "state": "connected", "program": "{python}",
                "args": ["extractor/extract.py", "{serial}", "{dir}/out"], "cwd": "{root}", "requires": ["python"]}"#,
        )
        .unwrap();

        let blocked = Config::default();
        let ready = Config { python: Some("/usr/bin/python3".into()), ..Config::default() };
        let ctx = |config| Context {
            root: &root,
            config,
            version: Some(version),
            status: Some(&status),
            toolchains: false,
            platform: Platform::Linux,
            level: None,
            path: None,
            option: None,
        };
        let view = action.view(&ctx(&blocked));
        assert!(!view.runnable && view.this_platform);
        assert_eq!(view.blockers, ["needs Python (Settings)"]);
        assert!(action.plan(&ctx(&blocked)).is_err());

        let plan = action.plan(&ctx(&ready)).unwrap();
        assert_eq!(plan.program, PathBuf::from("/usr/bin/python3"));
        assert_eq!(plan.args[1], "SCES_509.16");
        assert!(plan.args[2].ends_with("out") && plan.args[2].contains("rac1"), "{:?}", plan.args);
        assert_eq!(plan.cwd, root);
        assert!(plan.title.starts_with("Extract · Ratchet & Clank"), "{}", plan.title);

        let windows_only: Action = serde_json::from_str(
            r#"{"id": "w", "label": "W", "kind": "build", "state": "unverified", "program": "make",
                "platforms": ["windows"]}"#,
        )
        .unwrap();
        let view = windows_only.view(&ctx(&ready));
        assert!(!view.this_platform);
        assert_eq!(view.blockers, ["runs on Windows only"]);

        // Android runs a play action and nothing else that lists no platforms (no shell, no Python).
        let android = Context { platform: Platform::Android, ..ctx(&ready) };
        let view = action.view(&android);
        assert!(!view.this_platform && !view.runnable);
        assert!(view.blockers.contains(&"runs on a computer only".to_string()), "{:?}", view.blockers);
        let play_here: Action = serde_json::from_str(
            r#"{"id": "p", "label": "Play", "kind": "play", "state": "unverified", "program": "{artifact}"}"#,
        )
        .unwrap();
        assert!(play_here.view(&android).this_platform);

        // {data}: the folder the game was set up in, which the port reads.
        let play: Action = serde_json::from_str(
            r#"{"id": "p", "label": "Play", "kind": "play", "state": "unverified", "program": "{python}",
                "args": ["--data", "{data}"]}"#,
        )
        .unwrap();
        assert!(play.plan(&ctx(&ready)).is_err(), "no install folder");
        let installed = Config { install_dir: Some("/games".into()), ..ready.clone() };
        let plan = play.plan(&ctx(&installed)).unwrap();
        let data = Path::new("/games").join("active").join("rac1").join("data");
        assert_eq!(plan.args[1], data.display().to_string());
        // Only an explicitly selected PCSX2 pack is passed to the game, including spaces.
        let pack = tempfile::tempdir().unwrap();
        let folder = pack.path().join("HD pack/SCES-50916/replacements");
        std::fs::create_dir_all(&folder).unwrap();
        std::fs::write(folder.join("abc-def-00001153.png"), b"PNG").unwrap();
        let home = crate::saves::data_home();
        use crate::texture_packs::pcsx2;
        assert!(!plan.env.iter().any(|(name, _)| name == pcsx2::ENV));
        pcsx2::select(&home, "rac1", "pal", "SCES_509.16", folder.to_str().unwrap()).unwrap();
        let selected_plan = play.plan(&ctx(&installed)).unwrap();
        assert!(selected_plan.env.contains(&(pcsx2::ENV.to_string(), folder.display().to_string())));
        pcsx2::select(&home, "rac1", "pal", "SCES_509.16", "").unwrap();
        assert!(!play.plan(&ctx(&installed)).unwrap().env.iter().any(|(name, _)| name == pcsx2::ENV));
        assert!(!plan.env.iter().any(|(k, _)| k == "OPENRAC_LOG"));
        // The Mods switch off, the default: no native mods.
        assert_eq!(plan.args.last().map(String::as_str), Some("--no-mods"), "{:?}", plan.args);
        assert!(!plan.args.iter().any(|a| a == "--plugins"), "{:?}", plan.args);
        // On: the list the launcher writes, named explicitly: <data>/plugins/plugins.json.
        let with_mods = Config { play_with_mods: true, ..installed.clone() };
        let plan = play.plan(&ctx(&with_mods)).unwrap();
        assert!(!plan.args.iter().any(|a| a == "--no-mods"), "{:?}", plan.args);
        let list = data.join("plugins").join("plugins.json").display().to_string();
        assert_eq!(plan.args[plan.args.len() - 2..], ["--plugins".to_string(), list], "{:?}", plan.args);
        // A selected map requires an executable that understands map sessions. With no map,
        // ordinary packs keep their existing command line; Purist mode never requests a map.
        let map_folder = tempfile::tempdir().unwrap();
        let mut map_play = play.clone();
        map_play.args.extend(["--mods".to_string(), map_folder.path().display().to_string()]);
        assert!(!map_play.plan(&ctx(&with_mods)).unwrap().args.iter().any(|a| a == "--map"));
        std::fs::write(map_folder.path().join("map.json"), "{}").unwrap();
        assert!(map_play.plan(&ctx(&with_mods)).unwrap().args.iter().any(|a| a == "--map"));
        assert!(!map_play.plan(&ctx(&installed)).unwrap().args.iter().any(|a| a == "--map"));
        std::fs::remove_file(map_folder.path().join("map.json")).unwrap();
        std::fs::write(map_folder.path().join("destinations.json"), "{}").unwrap();
        let added = map_play.plan(&ctx(&with_mods)).unwrap();
        assert!(added.args.iter().any(|a| a == "--destinations"));
        assert!(!added.args.iter().any(|a| a == "--map"));
        assert!(!map_play.plan(&ctx(&installed)).unwrap().args.iter().any(|a| a == "--destinations"));
        let mut online_play = map_play.clone();
        online_play.id = "play".into();
        online_play
            .args
            .extend(["--plugins", "external.json", "--destinations", "--ship-map", "--map"].map(String::from));
        for config in [&with_mods, &installed] {
            let online = Context { option: Some("online"), ..ctx(config) };
            let args = online_play.plan(&online).unwrap().args;
            assert_eq!(args, ["--data", data.to_str().unwrap(), "--no-mods"]);
            assert!(map_play.plan(&online).is_err());
        }
        assert_eq!(map_play.plan(&ctx(&with_mods)).unwrap().args, added.args);
        // Settings, "Save folder": unset, the game's own default card; set, its card in that folder.
        assert!(!plan.args.iter().any(|a| a == "--cards"), "{:?}", plan.args);
        let synced = Config { save_dir: Some("/sync/openrac".into()), ..installed.clone() };
        let plan = play.plan(&ctx(&synced)).unwrap();
        let serial = ctx(&synced).version.unwrap().serial.clone();
        let card = Path::new("/sync/openrac").join(&serial).display().to_string();
        let at = plan.args.iter().position(|a| a == "--cards").expect("--cards");
        assert_eq!(plan.args[at + 1], card, "{:?}", plan.args);
        // Not on Android, and not twice over an action's own.
        assert!(!play.plan(&Context { platform: Platform::Android, ..ctx(&synced) }).unwrap().args.contains(&card));
        let mut own = play.clone();
        own.args.extend(["--cards".to_string(), "/elsewhere".to_string()]);
        assert_eq!(own.plan(&ctx(&synced)).unwrap().args.iter().filter(|a| *a == "--cards").count(), 1);
        // Settings, "Detailed game logs": the game's verbose log.
        let detailed = Config { detailed_game_log: true, ..installed.clone() };
        let plan = play.plan(&ctx(&detailed)).unwrap();
        assert!(plan.env.contains(&("OPENRAC_LOG".to_string(), "verbose".to_string())), "{:?}", plan.env);
        // Settings, "Multiplayer name": given to the game when valid, left out when not.
        assert!(!plan.env.iter().any(|(k, _)| k == "OPENRAC_PLAYER_NAME"));
        let named = Config { multiplayer_name: "Brave_Lombax42".into(), ..installed.clone() };
        let plan = play.plan(&ctx(&named)).unwrap();
        assert!(
            plan.env.contains(&("OPENRAC_PLAYER_NAME".to_string(), "Brave_Lombax42".to_string())),
            "{:?}",
            plan.env
        );
        let unnamed = Config { multiplayer_name: "no spaces".into(), ..installed.clone() };
        assert!(!play.plan(&ctx(&unnamed)).unwrap().env.iter().any(|(k, _)| k == "OPENRAC_PLAYER_NAME"));
        let key = "0123456789abcdef0123456789abcdef".to_string();
        let keyed = Config { multiplayer_key: key.clone(), ..installed.clone() };
        assert!(play.plan(&ctx(&keyed)).unwrap().env.contains(&("OPENRAC_IDENTITY_KEY".to_string(), key)));
        assert!(!play.plan(&ctx(&installed)).unwrap().env.iter().any(|(k, _)| k == "OPENRAC_IDENTITY_KEY"));
        // Settings, "Multiplayer server": the official hub by default, the player's own when set.
        let server =
            |env: Vec<(String, String)>| env.into_iter().filter(|(k, _)| k == "OPENRAC_SERVER").collect::<Vec<_>>();
        assert_eq!(
            server(play.plan(&ctx(&installed)).unwrap().env),
            [("OPENRAC_SERVER".to_string(), "hub.openrac.dev:7177".to_string())]
        );
        let own_server = Config {
            multiplayer_server_host: "mp.example.org".into(),
            multiplayer_server_port: 7000,
            ..installed.clone()
        };
        assert_eq!(
            server(play.plan(&ctx(&own_server)).unwrap().env),
            [("OPENRAC_SERVER".to_string(), "mp.example.org:7000".to_string())]
        );
        // HDR is the game's own setting: the launcher never overrides it.
        assert!(!plan.env.iter().any(|(k, _)| k == "OPENRAC_HDR"), "{:?}", plan.env);
        // Settings, "Renderer": Vulkan, the default, on the desktops; OpenGL sets nothing.
        let opengl = Config { renderer: "opengl".into(), ..installed.clone() };
        assert!(!play.plan(&ctx(&opengl)).unwrap().env.iter().any(|(k, _)| k == "OPENRAC_GL_API"));
        let vulkan = installed.clone();
        let plan = play.plan(&ctx(&vulkan)).unwrap();
        assert!(plan.env.contains(&("OPENRAC_GL_API".to_string(), "vulkan".to_string())), "{:?}", plan.env);
        // macOS as well: the game's bundle carries MoltenVK.
        let on_mac = Context { platform: Platform::Macos, ..ctx(&vulkan) };
        let plan = play.plan(&on_mac).unwrap();
        assert!(plan.env.contains(&("OPENRAC_GL_API".to_string(), "vulkan".to_string())), "{:?}", plan.env);
        // The legacy Metal value launches through Vulkan on macOS and other desktops.
        let metal = Config { renderer: "metal".into(), ..installed.clone() };
        for platform in [Platform::Macos, Platform::Windows, Platform::Linux] {
            let plan = play.plan(&Context { platform, ..ctx(&metal) }).unwrap();
            assert!(plan.env.contains(&("OPENRAC_GL_API".to_string(), "vulkan".to_string())), "{:?}", plan.env);
        }
        let on_android = Context { platform: Platform::Android, ..ctx(&metal) };
        assert!(!play.plan(&on_android).unwrap().env.iter().any(|(k, _)| k == "OPENRAC_GL_API"));
        // A game's own pick on its page wins over the default, on the desktops and on Android.
        let api = |plan: Plan| {
            plan.env.into_iter().filter(|(k, _)| k == "OPENRAC_GL_API").map(|(_, v)| v).collect::<Vec<_>>()
        };
        let mut own = installed.clone();
        own.set_game_renderer("rac1", Some("opengl"));
        assert!(api(play.plan(&ctx(&own)).unwrap()).is_empty());
        assert_eq!(api(play.plan(&Context { platform: Platform::Android, ..ctx(&own) }).unwrap()), ["es"]);
        let mut own = opengl.clone();
        own.set_game_renderer("rac1", Some("vulkan"));
        assert_eq!(api(play.plan(&ctx(&own)).unwrap()), ["vulkan"]);
        assert_eq!(api(play.plan(&Context { platform: Platform::Android, ..ctx(&own) }).unwrap()), ["vulkan"]);
        // Android: the game's GPU driver goes to the launcher's Kotlin side; desktops ignore it.
        let mut own = installed.clone();
        own.game_gpu_drivers.insert("rac1".into(), "turnip".into());
        let plan = play.plan(&Context { platform: Platform::Android, ..ctx(&own) }).unwrap();
        assert!(plan.env.contains(&(GPU_DRIVER_ENV.to_string(), "turnip".to_string())), "{:?}", plan.env);
        assert!(!play.plan(&ctx(&own)).unwrap().env.iter().any(|(k, _)| k == GPU_DRIVER_ENV));
        // Another game's pick changes nothing for this one.
        let mut other = opengl.clone();
        other.set_game_renderer("rac2", Some("vulkan"));
        assert!(api(play.plan(&ctx(&other)).unwrap()).is_empty());
        // Android keeps its own renderer, unless Enhanced graphics is on: then Vulkan and the
        // probe bakes, as on the desktops.
        let on_android = Context { platform: Platform::Android, ..ctx(&vulkan) };
        assert!(!play.plan(&on_android).unwrap().env.iter().any(|(k, _)| k == "OPENRAC_GL_API"));
        let file = crate::differences::settings_file(&crate::saves::data_home(), "rac1", "pal");
        std::fs::create_dir_all(file.parent().unwrap()).unwrap();
        std::fs::write(&file, format!("{} = 1\n", crate::enhanced::SWITCH)).unwrap();
        let plan = play.plan(&Context { platform: Platform::Android, ..ctx(&installed) }).unwrap();
        assert!(plan.env.contains(&("OPENRAC_GL_API".to_string(), "vulkan".to_string())), "{:?}", plan.env);
        let probes = crate::enhanced::probes_dir(&data, "pal").display().to_string();
        assert!(plan.args.ends_with(&["--probes".to_string(), probes]), "{:?}", plan.args);
        let plan = play.plan(&Context { platform: Platform::Macos, ..ctx(&opengl) }).unwrap();
        let apis: Vec<_> = plan.env.iter().filter(|(k, _)| k == "OPENRAC_GL_API").collect();
        assert_eq!(apis, [&("OPENRAC_GL_API".to_string(), "vulkan".to_string())], "{:?}", plan.env);
        std::fs::remove_file(&file).unwrap();
    }

    /// `{path}` is a chosen file or folder that is there; `{option}` one of the action's options.
    #[test]
    fn path_and_option_are_checked() {
        let root = checkout();
        let catalog = crate::catalog::load(&root).unwrap();
        let version = catalog.version("rac1/pal").unwrap();
        let status = crate::status::version_status(&root, version);
        let config = Config { python: Some("/usr/bin/python3".into()), ..Config::default() };
        let action: Action = serde_json::from_str(
            r#"{"id": "x", "label": "Export", "kind": "edit", "state": "unverified", "program": "{python}",
                "args": ["{path}", "--what", "{option}"], "options": ["mobys", "textures"]}"#,
        )
        .unwrap();
        let here = root.canonicalize().unwrap().display().to_string();
        let ctx = |path, option| Context {
            root: &root,
            config: &config,
            version: Some(version),
            status: Some(&status),
            toolchains: false,
            platform: Platform::Linux,
            level: None,
            path,
            option,
        };
        let plan = action.plan(&ctx(Some(&here), Some("textures"))).unwrap();
        assert_eq!(plan.args, [here.as_str(), "--what", "textures"]);
        assert!(action.plan(&ctx(Some(&here), Some("--evil"))).is_err());
        assert!(action.plan(&ctx(None, Some("mobys"))).is_err());
        assert!(action.plan(&ctx(Some("relative/path"), Some("mobys"))).is_err());
        assert!(action.plan(&ctx(Some("/no/such/folder"), Some("mobys"))).is_err());
        let catalog = crate::catalog::load(&root).unwrap();
        let file = parse(
            r#"{"format": 1, "versions": {"rac1/pal": [{"id": "y", "label": "Y", "kind": "edit", "state": "unverified",
                "program": "{python}", "args": ["{option}"]}]}}"#,
        )
        .unwrap();
        assert!(file.problems(&catalog).iter().any(|p| p.contains("lists no options")));
    }

    /// An action starts in a folder that is there. 0.4.0 started the game in the version's own
    /// folder, which the copy an installer carries does not have: Windows refused it ("the
    /// directory name is invalid", error 267) and Play did nothing.
    #[test]
    fn an_action_never_starts_in_a_folder_that_is_missing() {
        let tmp = std::env::temp_dir().join(format!("openrac-cwd-{}", std::process::id()));
        std::fs::create_dir_all(&tmp).unwrap();
        let catalog = crate::catalog::load(&checkout()).unwrap();
        let version = catalog.version("rac1/pal").unwrap();
        let status = crate::status::version_status(&tmp, version);
        let config = Config { python: Some("/usr/bin/python3".into()), ..Config::default() };
        let ctx = Context {
            root: &tmp, // a root without games/rac1, as the carried copy is
            config: &config,
            version: Some(version),
            status: Some(&status),
            toolchains: false,
            platform: Platform::current(),
            level: None,
            path: None,
            option: None,
        };
        let play: Action = serde_json::from_str(
            r#"{"id": "p", "label": "Play", "kind": "play", "state": "unverified", "program": "{python}"}"#,
        )
        .unwrap();
        assert_eq!(play.plan(&ctx).unwrap().cwd, tmp);
        let elsewhere: Action = serde_json::from_str(
            r#"{"id": "q", "label": "Q", "kind": "play", "state": "unverified", "program": "{python}", "cwd": "no/such"}"#,
        )
        .unwrap();
        assert_eq!(elsewhere.plan(&ctx).unwrap().cwd, tmp);
        std::fs::remove_dir_all(&tmp).unwrap();
    }
}

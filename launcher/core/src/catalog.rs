//! The games and their versions, read from the checkout: every
//! `games/<game>/game.json` (the same manifests `tools/openrac.py` reads) and
//! the consolidated `progress/summary.json` that `openrac.py progress` writes.
//!
//! Only the fields the launcher shows are parsed; everything else in
//! game.json is ignored, so the manifests can grow without launcher changes.

use std::collections::BTreeMap;
use std::path::Path;

use serde::{Deserialize, Serialize};

/// Every game in the checkout, in game order (rac1, rac2, ...).
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Catalog {
    pub games: Vec<Game>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Game {
    /// `rac1`, `rac2`, ...: the directory under `games/`.
    pub id: String,
    pub title: String,
    /// The game's short name in texts ("GC"): `short` in game.json, else the id.
    pub short: String,
    pub year: Option<u32>,
    /// Names other regions released the game under (`"pal": "Ratchet: Gladiator"`).
    pub titles: BTreeMap<String, String>,
    /// The disc's video standard of each version whose game.json names one
    /// (`versions.<v>.disc.video`, `"pal": "PAL"`), which the game's name carries on the desktop
    /// (`desktop::game_title`). Kept beside `titles`, keyed the same way; not sent to the UI.
    #[serde(skip)]
    pub videos: BTreeMap<String, String>,
    pub versions: Vec<Version>,
}

#[derive(Debug, Clone, Serialize, ts_rs::TS)]
#[ts(rename = "CatalogVersion")]
#[serde(rename_all = "camelCase")]
pub struct Version {
    /// `rac1/pal`: the key used everywhere (progress, actions, commit scopes).
    pub key: String,
    pub game: String,
    /// `pal`, `ntsc`: the directory under `games/<game>/`.
    pub name: String,
    /// The game's title in this region.
    pub title: String,
    pub region: String,
    pub serial: String,
    /// The project's directory, relative to the checkout (`games/rac1`).
    pub dir: String,
    pub disc: Option<FileSpec>,
    pub boot: Option<FileSpec>,
    /// What `openrac.py setup` places for this version.
    pub inputs: Vec<Input>,
    /// What the version's build reproduces, in one sentence.
    pub target: Option<String>,
    /// The manifest's own next steps after `openrac.py setup`, as prose.
    pub setup: Option<String>,
    /// Which machines the build runs on, as prose.
    pub build_host: Option<String>,
    /// The version's README, relative to the checkout.
    pub readme: Option<String>,
    pub source: Option<Source>,
    pub progress: Option<Progress>,
}

/// A file game.json describes by name and checksums (the disc image, the boot executable).
#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct FileSpec {
    pub file: String,
    #[serde(default)]
    pub size: Option<u64>,
    #[serde(default)]
    pub sha1: Option<String>,
    /// The disc's version, as its `SYSTEM.CNF` says it (`VER = 2.00`): what tells two releases of
    /// one serial apart (Going Commando's v1.01 and v2.00 both boot `SCUS_972.68`).
    #[serde(default)]
    pub version: Option<String>,
}

/// One input `openrac.py setup` places: `from` is `disc`, `boot`,
/// `toolchains` or `link` (then `target` names what it links to).
#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename = "VersionInput")]
#[serde(rename_all = "camelCase")]
pub struct Input {
    pub from: String,
    pub path: String,
    #[serde(default)]
    pub target: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename = "VersionSource")]
#[serde(rename_all = "camelCase")]
pub struct Source {
    pub name: String,
    pub repo: String,
    #[serde(default)]
    pub license: Option<String>,
    #[serde(default)]
    pub commit: Option<String>,
    #[serde(default)]
    pub date: Option<String>,
}

/// One row of progress/summary.json (snake_case on disk, camelCase to the UI).
#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename_all = "camelCase")]
#[serde(rename_all(serialize = "camelCase", deserialize = "snake_case"))]
pub struct Progress {
    pub matched_code: u64,
    pub total_code: u64,
    pub matched_functions: Option<u64>,
    pub total_functions: Option<u64>,
    pub fuzzy_percent: Option<f64>,
    pub percent: f64,
    pub date: Option<String>,
    /// What the project counts, from game.json's progress note.
    #[serde(default)]
    pub note: Option<String>,
    /// Functional C: functions that do what retail's do without matching its bytes (ByteMatch's
    /// figure from the project's functional list). Never part of the matched numbers.
    #[serde(default)]
    pub functional: Option<FunctionalProgress>,
}

/// How much of the code has functional C (not matched; ByteMatch shows it under the Code bar).
#[derive(Debug, Clone, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename_all = "camelCase")]
#[serde(rename_all(serialize = "camelCase", deserialize = "snake_case"))]
pub struct FunctionalProgress {
    pub functions: u64,
    pub code: u64,
    pub percent: f64,
}

// --- game.json as it is on disk -------------------------------------------------

#[derive(Deserialize)]
struct RawGame {
    id: String,
    title: String,
    #[serde(default)]
    short: Option<String>,
    #[serde(default)]
    year: Option<u32>,
    #[serde(default)]
    titles: BTreeMap<String, String>,
    /// In the manifest's order (serde_json's preserve_order), so a game's
    /// first version stays first: rac1's PAL, the project OpenRAC began with.
    #[serde(default)]
    versions: serde_json::Map<String, serde_json::Value>,
}

#[derive(Deserialize)]
struct RawVersion {
    /// Where the version's tree lives, when not games/<game>/<version> (rac1's PAL v1.00 and Japanese
    /// releases are built from games/rac1/decomp).
    #[serde(default)]
    dir: Option<String>,
    #[serde(default)]
    region: String,
    #[serde(default)]
    serial: String,
    #[serde(default)]
    disc: Option<FileSpec>,
    #[serde(default)]
    boot: Option<FileSpec>,
    #[serde(default)]
    inputs: Vec<Input>,
    #[serde(default)]
    target: Option<String>,
    #[serde(default)]
    setup: Option<String>,
    #[serde(default)]
    build: Option<RawBuild>,
    #[serde(default)]
    source: Option<Source>,
}

#[derive(Deserialize)]
struct RawBuild {
    #[serde(default)]
    host: Option<String>,
    #[serde(default)]
    readme: Option<String>,
}

#[derive(Deserialize, Debug)]
struct RawSummaryRow {
    /// None for a version with no report yet: one such row must not make the whole file unread.
    #[serde(default)]
    progress: Option<Progress>,
    #[serde(default)]
    note: Option<String>,
}

/// Reads the catalogue from the checkout at `root`. A game.json that does
/// not parse is an error (CI keeps them valid); a missing or unreadable
/// progress/summary.json only leaves the progress out.
pub fn load(root: &Path) -> Result<Catalog, String> {
    load_with(root, None)
}

/// The catalogue from the checkout at `root`, with the launcher's own copy of the figures
/// from the OpenRAC site in `cache` (the file the launcher keeps them in, so that it can show
/// them without a network; none when it keeps no copy).
pub fn load_with(root: &Path, cache: Option<&Path>) -> Result<Catalog, String> {
    let games_dir = root.join("games");
    let mut manifests: Vec<_> = std::fs::read_dir(&games_dir)
        .map_err(|e| format!("cannot read {}: {e}", games_dir.display()))?
        .filter_map(|entry| entry.ok())
        .map(|entry| entry.path().join("game.json"))
        .filter(|path| path.is_file())
        .collect();
    manifests.sort();

    let summary = read_summary(root, cache);
    let mut games = Vec::new();
    for path in manifests {
        let text = std::fs::read_to_string(&path).map_err(|e| format!("cannot read {}: {e}", path.display()))?;
        let raw: RawGame = serde_json::from_str(&text).map_err(|e| format!("{}: {e}", path.display()))?;
        games.push(game(raw, &summary).map_err(|e| format!("{}: {e}", path.display()))?);
    }
    Ok(Catalog { games })
}

/// Game `game`'s short name for texts ("GC" for rac2), read from its game.json alone; the id
/// when the manifest has none or cannot be read.
pub fn short_name(root: &Path, game: &str) -> String {
    #[derive(Deserialize)]
    struct Short {
        short: Option<String>,
    }
    std::fs::read_to_string(root.join("games").join(game).join("game.json"))
        .ok()
        .and_then(|text| serde_json::from_str::<Short>(&text).ok())
        .and_then(|m| m.short)
        .unwrap_or_else(|| game.to_string())
}

/// The rows of a progress file: the ones that can be read. A row that is malformed (a figure
/// of the wrong kind) is left out, not the whole file: one bad row must not take every game's
/// figures away.
fn read_rows(path: &Path) -> BTreeMap<String, RawSummaryRow> {
    let Some(text) = std::fs::read_to_string(path).ok() else { return BTreeMap::new() };
    let Some(json) = serde_json::from_str::<serde_json::Value>(&text).ok() else { return BTreeMap::new() };
    let Some(rows) = json.as_object() else { return BTreeMap::new() };
    rows.iter()
        .filter_map(|(key, value)| {
            serde_json::from_value::<RawSummaryRow>(value.clone()).ok().map(|row| (key.clone(), row))
        })
        .collect()
}

/// The checkout's own figures, with the OpenRAC site's in their place wherever the site has a
/// version: the site is what every project's CI last reported, so it is the current figure.
fn read_summary(root: &Path, cache: Option<&Path>) -> BTreeMap<String, RawSummaryRow> {
    let mut rows = read_rows(&root.join("progress").join("summary.json"));
    let Some(cache) = cache else { return rows };
    for (key, site) in read_rows(cache) {
        match rows.get_mut(&key) {
            Some(own) => {
                if site.progress.is_some() {
                    own.progress = site.progress;
                }
            }
            None => {
                rows.insert(key, site);
            }
        }
    }
    rows
}

fn game(raw: RawGame, summary: &BTreeMap<String, RawSummaryRow>) -> Result<Game, String> {
    let mut versions = Vec::new();
    let mut videos = BTreeMap::new();
    for (name, value) in raw.versions {
        if let Some(video) = value.pointer("/disc/video").and_then(serde_json::Value::as_str) {
            videos.insert(name.clone(), video.to_string());
        }
        let v: RawVersion = serde_json::from_value(value).map_err(|e| format!("version {name}: {e}"))?;
        versions.push({
            let key = format!("{}/{}", raw.id, name);
            let progress = summary
                .get(&key)
                .and_then(|row| row.progress.clone().map(|p| Progress { note: row.note.clone(), ..p }));
            Version {
                title: raw.titles.get(&name).cloned().unwrap_or_else(|| raw.title.clone()),
                dir: v.dir.clone().unwrap_or_else(|| format!("games/{}/{}", raw.id, name)),
                game: raw.id.clone(),
                region: v.region,
                serial: v.serial,
                disc: v.disc,
                boot: v.boot,
                inputs: v.inputs,
                target: v.target,
                setup: v.setup,
                build_host: v.build.as_ref().and_then(|b| b.host.clone()),
                readme: v.build.and_then(|b| b.readme),
                source: v.source,
                progress,
                key,
                name,
            }
        });
    }
    let short = raw.short.unwrap_or_else(|| raw.id.clone());
    Ok(Game { id: raw.id, title: raw.title, short, year: raw.year, titles: raw.titles, videos, versions })
}

/// openrac.dev/progress.json: the progress the OpenRAC site shows, which it reads from each
/// project's own report (progress/report.json on its progress branch).
#[derive(Deserialize)]
struct SiteFeed {
    #[serde(default)]
    projects: Vec<SiteProject>,
}

/// One project of the site's feed: where its repository is and what it has matched.
#[derive(Deserialize)]
struct SiteProject {
    repository: String,
    #[serde(default)]
    progress: Option<SiteProgress>,
}

#[derive(Deserialize)]
struct SiteProgress {
    #[serde(default)]
    code: Option<SiteCount>,
    #[serde(default)]
    functions: Option<SiteCount>,
}

#[derive(Deserialize)]
struct SiteCount {
    done: u64,
    total: u64,
}

/// Where the OpenRAC site publishes every project's progress.
pub const OPENRAC_PROGRESS: &str = "https://openrac.dev/progress.json";

/// "owner/repo" from a repository's address (https://git.openrac.dev/OpenRAC/rac1-decomp).
fn repository_slug(repository: &str) -> Option<String> {
    let path = repository.trim_end_matches('/').trim_end_matches(".git");
    let mut parts = path.rsplit('/');
    let repo = parts.next().filter(|p| !p.is_empty())?;
    let owner = parts.next().filter(|p| !p.is_empty() && !p.contains(':'))?;
    Some(format!("{owner}/{repo}"))
}

/// The site's projects in FEED_JSON, by their "owner/repo".
fn site_projects(feed_json: &str) -> Result<BTreeMap<String, SiteProject>, String> {
    let feed: SiteFeed =
        serde_json::from_str(feed_json).map_err(|e| format!("invalid progress from openrac.dev: {e}"))?;
    Ok(feed
        .projects
        .into_iter()
        .filter_map(|p| repository_slug(&p.repository).map(|slug| (slug.to_ascii_lowercase(), p)))
        .collect())
}

/// The game versions of the checkout `root` and the project of the site's feed each takes: the
/// one its game.json names ("bytematch": "owner/repo", the project's repository). [(version
/// key, "owner/repo")].
pub fn site_projects_for(root: &Path, feed_json: &str) -> Result<Vec<(String, String)>, String> {
    let projects = site_projects(feed_json)?;
    let mut out = Vec::new();
    let games_dir = root.join("games");
    let manifests = std::fs::read_dir(&games_dir).map_err(|e| format!("cannot read {}: {e}", games_dir.display()))?;
    for entry in manifests.filter_map(|e| e.ok()) {
        let Ok(text) = std::fs::read_to_string(entry.path().join("game.json")) else { continue };
        let Ok(raw) = serde_json::from_str::<serde_json::Value>(&text) else { continue };
        let (Some(id), Some(versions)) = (raw["id"].as_str(), raw["versions"].as_object()) else { continue };
        for (name, version) in versions {
            let Some(slug) = version["bytematch"].as_str() else { continue };
            if projects.contains_key(&slug.to_ascii_lowercase()) {
                out.push((format!("{id}/{name}"), slug.to_string()));
            }
        }
    }
    Ok(out)
}

/// Keeps the latest figures from the site's feed (FEED_JSON, openrac.dev/progress.json) in
/// `cache` (the file the launcher keeps them in, for the next start without a network), and
/// returns the reloaded Catalog. A version takes the project site_projects_for gives it; one
/// whose project has no figures keeps the checkout's. The checkout's progress/summary.json is
/// read, never written.
pub fn update_progress_from_site(root: &Path, cache: &Path, feed_json: &str) -> Result<Catalog, String> {
    let projects = site_projects(feed_json)?;
    let mut rows = serde_json::Map::new();
    for (key, slug) in site_projects_for(root, feed_json)? {
        let Some(progress) = projects.get(&slug.to_ascii_lowercase()).and_then(|p| p.progress.as_ref()) else {
            continue;
        };
        let Some(code) = progress.code.as_ref().filter(|c| c.total > 0) else { continue };
        // From the counts: the feed's codePercent is rounded to two decimals.
        let percent = code.done as f64 * 100.0 / code.total as f64;
        rows.insert(
            key,
            serde_json::json!({
                "progress": {
                    "matched_code": code.done,
                    "total_code": code.total,
                    "matched_functions": progress.functions.as_ref().map(|f| f.done),
                    "total_functions": progress.functions.as_ref().map(|f| f.total),
                    "fuzzy_percent": null,
                    "percent": percent,
                    "date": null,
                    "functional": null,
                },
                "source": format!("openrac.dev/progress.json ({slug})"),
            }),
        );
    }
    if let Some(dir) = cache.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    let formatted = serde_json::to_string_pretty(&rows).map_err(|e| e.to_string())?;
    std::fs::write(cache, formatted).map_err(|e| format!("cannot write {}: {e}", cache.display()))?;
    load_with(root, Some(cache))
}

impl Catalog {
    pub fn version(&self, key: &str) -> Option<&Version> {
        self.games.iter().flat_map(|g| &g.versions).find(|v| v.key == key)
    }

    /// The version a disc is, by the serial its `SYSTEM.CNF` boots and, where releases share one
    /// (Going Commando's v1.01 and v2.00: `SCUS_972.68`), the disc version it states (`VER`).
    /// `game` limits it to one game. None for a disc of no version here, and for a shared serial
    /// whose `VER` names none of them.
    pub fn version_of_disc(&self, game: Option<&str>, serial: &str, disc_version: Option<&str>) -> Option<&Version> {
        let mut candidates = self
            .games
            .iter()
            .flat_map(|g| &g.versions)
            .filter(|v| v.serial == serial && game.is_none_or(|g| v.game == g));
        let first = candidates.next()?;
        let rest: Vec<&Version> = candidates.collect();
        if rest.is_empty() {
            return Some(first);
        }
        let stated =
            |v: &&Version| v.disc.as_ref().and_then(|d| d.version.as_deref()).is_some_and(|d| Some(d) == disc_version);
        std::iter::once(first).chain(rest).find(stated)
    }

    pub fn version_keys(&self) -> Vec<String> {
        self.games.iter().flat_map(|g| &g.versions).map(|v| v.key.clone()).collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testing::checkout;

    #[test]
    fn reads_every_game_in_the_checkout() {
        let catalog = load(&checkout()).expect("the checkout's game.json files parse");
        let ids: Vec<_> = catalog.games.iter().map(|g| g.id.as_str()).collect();
        assert_eq!(ids, ["rac1", "rac2", "rac3", "rac4", "rac5", "rac6"]);
        let shorts: Vec<_> = catalog.games.iter().map(|g| g.short.as_str()).collect();
        assert_eq!(shorts, ["RAC", "GC", "UYA", "DL", "SM", "SAC"]);
        assert_eq!(short_name(&checkout(), "rac2"), "GC");
        assert_eq!(short_name(&checkout(), "rac9"), "rac9", "the id when there is no game.json");
        // In game.json's order: rac1's PAL first.
        assert_eq!(
            catalog.version_keys(),
            [
                "rac1/pal",
                "rac1/ntsc",
                "rac1/pal1",
                "rac1/jp",
                "rac2/ntsc",
                "rac2/pal",
                "rac2/ntsc2",
                "rac3/ntsc",
                "rac3/pal",
                "rac4/ntsc",
                "rac4/pal",
                "rac5/ntsc",
                "rac5/pal",
                "rac6/ntsc"
            ]
        );
        // Going Commando's v1.01 and v2.00 boot the same serial; the disc's VER tells them apart.
        let v1 = catalog.version_of_disc(None, "SCUS_972.68", Some("1.01")).map(|v| v.key.as_str());
        let v2 = catalog.version_of_disc(Some("rac2"), "SCUS_972.68", Some("2.00")).map(|v| v.key.as_str());
        assert_eq!((v1, v2), (Some("rac2/ntsc"), Some("rac2/ntsc2")));
        assert!(catalog.version_of_disc(None, "SCUS_972.68", Some("3.00")).is_none());
        let pal = catalog.version_of_disc(None, "SCES_516.07", None).map(|v| v.key.as_str());
        assert_eq!(pal, Some("rac2/pal"));
        assert!(catalog.version_of_disc(Some("rac1"), "SCES_516.07", None).is_none());
        let uya_pal = catalog.version_of_disc(None, "SCES_524.56", Some("1.00")).map(|v| v.key.as_str());
        assert_eq!(uya_pal, Some("rac3/pal"));
        // Ratchet: Gladiator is Deadlocked's PAL disc: the same game, another serial.
        let gladiator = catalog.version_of_disc(None, "SCES_532.85", Some("1.00")).map(|v| v.key.as_str());
        assert_eq!(gladiator, Some("rac4/pal"));
        assert!(catalog.version_of_disc(Some("rac3"), "SCES_532.85", Some("1.00")).is_none());
        // Deadlocked's public online beta (SCUS_974.87) is not a disc the tools read.
        assert!(catalog.version_of_disc(None, "SCUS_974.87", Some("1.00")).is_none());
        // Size Matters' European disc is its own version of rac5.
        let sm_pal = catalog.version_of_disc(None, "SCES_550.19", Some("1.00")).map(|v| v.key.as_str());
        assert_eq!(sm_pal, Some("rac5/pal"));
        // Ratchet & Clank's PAL v1.00 and v2.00 boot the same serial; the disc's VER tells them apart.
        let rac1 =
            |disc_version| catalog.version_of_disc(Some("rac1"), "SCES_509.16", disc_version).map(|v| v.key.as_str());
        assert_eq!((rac1(Some("2.00")), rac1(Some("1.00"))), (Some("rac1/pal"), Some("rac1/pal1")));
        assert_eq!(rac1(Some("3.00")), None);
        let jp = catalog.version_of_disc(None, "SCPS_150.37", Some("1.02")).map(|v| v.key.as_str());
        assert_eq!(jp, Some("rac1/jp"));
        let ntsc = catalog.version_of_disc(None, "SCUS_971.99", Some("1.00")).map(|v| v.key.as_str());
        assert_eq!(ntsc, Some("rac1/ntsc"));
        let pal = catalog.version("rac1/pal").unwrap();
        assert_eq!(pal.serial, "SCES_509.16");
        assert_eq!(pal.dir, "games/rac1/decomp");
        assert!(pal.disc.as_ref().is_some_and(|d| d.size.is_some() && d.sha1.is_some()));
    }

    #[test]
    fn regional_titles_and_progress_are_attached() {
        let dir = tempfile::tempdir().unwrap();
        let game = dir.path().join("games").join("rac9");
        std::fs::create_dir_all(&game).unwrap();
        std::fs::write(
            game.join("game.json"),
            r#"{"id": "rac9", "title": "Nine", "year": 2009, "titles": {"pal": "Nine (EU)"},
                "versions": {"pal": {"region": "PAL", "serial": "SCES_000.00", "extra": [1, 2]},
                             "ntsc": {"region": "NTSC-U", "serial": "SCUS_000.00"}}}"#,
        )
        .unwrap();
        std::fs::create_dir_all(dir.path().join("progress")).unwrap();
        std::fs::write(
            dir.path().join("progress").join("summary.json"),
            r#"{"rac9/pal": {"title": "Nine", "progress": {"matched_code": 5, "total_code": 10,
                "matched_functions": null, "total_functions": null, "fuzzy_percent": null,
                "date": "2026-10-08", "percent": 50.0}, "note": "all of it"},
                "rac9/ntsc": {"title": "Nine", "progress": null, "note": "no report yet"}}"#,
        )
        .unwrap();
        let catalog = load(dir.path()).unwrap();
        let pal = catalog.version("rac9/pal").unwrap();
        assert_eq!(pal.title, "Nine (EU)");
        assert_eq!(pal.progress.as_ref().unwrap().percent, 50.0);
        assert_eq!(pal.progress.as_ref().unwrap().note.as_deref(), Some("all of it"));
        let ntsc = catalog.version("rac9/ntsc").unwrap();
        assert_eq!(ntsc.title, "Nine");
        assert!(ntsc.progress.is_none());
    }

    #[test]
    fn a_malformed_row_leaves_the_others_readable() {
        let dir = tempfile::tempdir().unwrap();
        let summary = dir.path().join("summary.json");
        // One row with a figure of the wrong kind, and one that is right.
        std::fs::write(
            &summary,
            r#"{"rac1/pal": {"progress": {"matched_code": 5, "total_code": 10, "percent": 50.0}},
                "rac1/ntsc": {"progress": {"percent": "86%"}}}"#,
        )
        .unwrap();
        let rows = read_rows(&summary);
        assert_eq!(rows.len(), 1, "the row that can be read is kept: {rows:?}");
        assert_eq!(rows["rac1/pal"].progress.as_ref().unwrap().percent, 50.0);
    }

    #[test]
    fn updates_progress_from_the_site_and_caches_offline() {
        let dir = tempfile::tempdir().unwrap();
        let game = dir.path().join("games").join("rac1");
        std::fs::create_dir_all(&game).unwrap();
        std::fs::write(
            game.join("game.json"),
            r#"{"id": "rac1", "title": "Ratchet & Clank", "versions": {
                "pal": {"region": "PAL", "serial": "SCES_509.16", "bytematch": "OpenRAC/rac1-decomp"},
                "ntsc": {"region": "NTSC-U", "serial": "SCUS_971.99", "bytematch": "lombyte-project/Lombyte"},
                "jp": {"region": "NTSC-J", "serial": "SCPS_150.37", "bytematch": "OpenRAC/rac1-jp"},
                "pal1": {"region": "PAL", "serial": "SCES_509.16"}}}"#,
        )
        .unwrap();
        std::fs::create_dir_all(dir.path().join("progress")).unwrap();
        std::fs::write(
            dir.path().join("progress").join("summary.json"),
            r#"{"rac1/pal": {"progress": {"matched_code": 99, "total_code": 100, "percent": 99.0}},
                "rac1/jp": {"progress": {"matched_code": 1, "total_code": 4, "percent": 25.0}},
                "rac1/pal1": {"progress": {"matched_code": 3, "total_code": 4, "percent": 75.0}}}"#,
        )
        .unwrap();

        let site_json = r#"{"about": "...", "projects": [
            {"id": "rac1", "repository": "https://git.openrac.dev/OpenRAC/rac1-decomp",
             "progress": {"codePercent": 86.18, "code": {"done": 3199668, "total": 3712808},
                          "functions": {"done": 4595, "total": 5109}, "snapshot": false}},
            {"id": "rac1us", "repository": "https://github.com/lombyte-project/Lombyte/",
             "progress": {"codePercent": 89.75, "code": {"done": 3300000, "total": 3677000}, "functions": null}},
            {"id": "jp", "repository": "https://git.openrac.dev/OpenRAC/rac1-jp", "progress": null}
        ]}"#;

        // The launcher's own folder, beside its settings: where it can always write, unlike
        // a checkout it does not own (the copy an installed launcher carries).
        let mine = tempfile::tempdir().unwrap();
        let cache = mine.path().join("progress.json");
        let catalog = update_progress_from_site(dir.path(), &cache, site_json).unwrap();
        // The site's figure wins over the checkout's, its percent from the counts.
        let pal = catalog.version("rac1/pal").unwrap().progress.as_ref().unwrap();
        assert_eq!((pal.matched_code, pal.total_code), (3199668, 3712808));
        assert!((pal.percent - 86.179).abs() < 0.001, "{}", pal.percent);
        assert_eq!((pal.matched_functions, pal.total_functions), (Some(4595), Some(5109)));
        assert!(pal.functional.is_none());
        // By the repository game.json names, whatever its host and a trailing slash.
        let ntsc = catalog.version("rac1/ntsc").unwrap().progress.as_ref().unwrap();
        assert_eq!((ntsc.matched_code, ntsc.matched_functions), (3300000, None));
        // A project without figures, and a version naming none, keep the checkout's.
        assert_eq!(catalog.version("rac1/jp").unwrap().progress.as_ref().unwrap().percent, 25.0);
        assert_eq!(catalog.version("rac1/pal1").unwrap().progress.as_ref().unwrap().percent, 75.0);

        // The checkout's own file is not changed, and nothing is written in the checkout;
        // offline, the kept copy is read again.
        assert!(std::fs::read_to_string(dir.path().join("progress").join("summary.json")).unwrap().contains("99.0"));
        assert!(!dir.path().join("build").exists(), "the copy is not written in the checkout");
        let offline = load_with(dir.path(), Some(&cache)).unwrap();
        assert_eq!(offline.version("rac1/pal").unwrap().progress.as_ref().unwrap().matched_code, 3199668);
    }

    #[test]
    fn a_repository_address_gives_its_owner_and_name() {
        assert_eq!(
            repository_slug("https://git.openrac.dev/OpenRAC/rac5-sm-decomp").as_deref(),
            Some("OpenRAC/rac5-sm-decomp")
        );
        assert_eq!(
            repository_slug("https://github.com/lombyte-project/Lombyte.git/").as_deref(),
            Some("lombyte-project/Lombyte")
        );
        assert_eq!(repository_slug("https://example.org/"), None);
        assert_eq!(repository_slug(""), None);
    }
}

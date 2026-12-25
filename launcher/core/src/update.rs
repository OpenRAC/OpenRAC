//! The launcher's own updates where Tauri's updater does not run: Android, whose launcher is an APK;
//! and, for every system, where updates come from and the version they are compared with.
//! The release's manifest is the desktop's (`latest.json`, tools/updater_manifest.py), with the APK
//! under `android-aarch64`; the APK is signed with the same minisign key as the desktop's archives
//! and checked against the public key in tauri.conf.json before it is handed to Android's
//! installer, which also checks that it is signed as the installed launcher is.
use std::fs::File;
use std::io::Read;
use std::path::Path;
use std::sync::Arc;
use std::time::Duration;

use base64::Engine;
use minisign_verify::{PublicKey, Signature};
use serde::{Deserialize, Serialize};
use serde_json::Value;

use crate::remote::{Fetch, Hosts};

/// The platform key of the Android launcher in the manifest.
pub const ANDROID: &str = "android-aarch64";

/// On Windows, a mod tool can keep the bundled interpreter or its modules
/// mapped after the game exits. Probe existing files without changing them.
pub fn bundled_python_busy(root: &Path) -> bool {
    if !cfg!(windows) {
        return false;
    }
    let python = root.join("python");
    [python.join("DLLs"), python].into_iter().any(|dir| {
        let Ok(entries) = std::fs::read_dir(dir) else { return false };
        entries.flatten().any(|entry| {
            let path = entry.path();
            let ext = path.extension().and_then(|s| s.to_str()).unwrap_or_default();
            if !["exe", "dll", "pyd"].iter().any(|suffix| ext.eq_ignore_ascii_case(suffix)) {
                return false;
            }
            // Sharing and lock violations, or a mapped file. An access denial
            // alone does not mean that a tool is running (e.g. Program Files).
            File::options().write(true).open(path).is_err_and(|e| matches!(e.raw_os_error(), Some(32 | 33 | 1224)))
        })
    })
}

/// A newer launcher in the manifest, for one platform.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, ts_rs::TS)]
#[ts(rename = "AndroidRelease")]
#[serde(rename_all = "camelCase")]
pub struct Release {
    pub version: String,
    pub notes: String,
    pub date: String,
    pub url: String,
    /// The minisign signature of the file at `url`, base64 as the manifest carries it.
    pub signature: String,
    /// A build of a branch: its commit's short hash (the manifest's `commit`), shown in place of
    /// the build number. Empty when the manifest has none.
    pub commit: String,
    /// The bytes to download (`download_size`), or None when it is not known.
    #[ts(type = "number | null")]
    pub size: Option<u64>,
}

/// Whether `latest` is a later version than `current` (`major.minor.patch`, any prefix such as
/// `launcher-v` ignored; a pre-release is older than its release, and of two pre-releases of one
/// version the one whose last number is larger is newer: `0.8.0-dev.10` after `0.8.0-dev.9`, the
/// builds of a branch, as semver orders them).
pub fn is_newer(current: &str, latest: &str) -> bool {
    fn parse(v: &str) -> ([u64; 3], Option<u64>) {
        let v = v.trim_start_matches(|c: char| !c.is_ascii_digit());
        let (core, pre) = match v.split_once(['-', '+']) {
            Some((c, rest)) if !rest.is_empty() => {
                (c, Some(rest.rsplit('.').next().and_then(|n| n.parse().ok()).unwrap_or(0)))
            }
            Some((c, _)) => (c, None),
            None => (v, None),
        };
        let mut parts = [0u64; 3];
        for (part, text) in parts.iter_mut().zip(core.split('.')) {
            *part = text.parse().unwrap_or(0);
        }
        (parts, pre)
    }
    let (c, c_pre) = parse(current);
    let (l, l_pre) = parse(latest);
    if l != c {
        return l > c;
    }
    match (c_pre, l_pre) {
        (Some(_), None) => true,
        (Some(c), Some(l)) => l > c,
        _ => false,
    }
}

/// Where a launcher looks for its updates, read from its manifest's address (tauri.conf.json's
/// `plugins.updater.endpoints`, set by the build to the repository that built it: a fork's
/// launcher reads the fork's releases). Releases are on OpenRAC's Forgejo ([`FORGE`]); launchers
/// built before the move read GitHub's. Shown on the Settings page; a fork's launcher can pick
/// another branch for its development builds there ([`UpdateSource::chosen`]).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct UpdateSource {
    /// `owner/name` of the repository; the address itself when it is not one.
    pub repository: String,
    /// A repository other than [`UPSTREAM`].
    pub fork: bool,
    /// The release it reads: None for the Stable channel, else that release's tag (a branch's
    /// channel, `launcher-dev-<branch>`).
    pub channel: Option<String>,
    /// The manifest's address.
    pub manifest: String,
    /// The page of the release it reads (GitHub's), or of all of them.
    pub page: String,
}

/// OpenRAC's own repository; a launcher built anywhere else is a fork's.
pub const UPSTREAM: &str = "OpenRAC/OpenRAC";

/// OpenRAC's Forgejo, where the releases are.
pub const FORGE: &str = "https://git.openrac.dev";

/// GitHub, where launchers built before the move to Forgejo look.
const GITHUB: &str = "https://github.com";

/// The release that holds a Forgejo repository's Stable `latest.json` (on GitHub it is the
/// repository's latest release).
pub const STABLE_TAG: &str = "launcher-stable";

/// The server of a manifest's address, when it is one whose releases a launcher reads.
fn site_of(manifest: &str) -> Option<&'static str> {
    [FORGE, GITHUB].into_iter().find(|site| manifest.strip_prefix(site).is_some_and(|rest| rest.starts_with('/')))
}

/// The address of the Stable `latest.json` of REPOSITORY on SITE.
fn stable_manifest(site: &str, repository: &str) -> String {
    if site == GITHUB {
        format!("{site}/{repository}/releases/latest/download/latest.json")
    } else {
        format!("{site}/{repository}/releases/download/{STABLE_TAG}/latest.json")
    }
}

/// The tag of BRANCH's rolling development release, as CI names it (launcher.yml: every character
/// but a letter, a digit, `.`, `_` and `-` becomes `-`, so `feature/x` is `launcher-dev-feature-x`).
pub fn dev_tag(branch: &str) -> String {
    let name: String = branch
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '-') { c } else { '-' })
        .collect();
    format!("launcher-dev-{name}")
}

pub fn source(manifest: &str) -> UpdateSource {
    let unknown = || UpdateSource {
        repository: manifest.to_string(),
        fork: false,
        channel: None,
        manifest: manifest.to_string(),
        page: manifest.to_string(),
    };
    let Some(site) = site_of(manifest) else { return unknown() };
    let parts: Vec<&str> = manifest[site.len() + 1..].split('/').collect();
    let (owner, name) = match parts.as_slice() {
        [owner, name, "releases", ..] if !owner.is_empty() && !name.is_empty() => (*owner, *name),
        _ => return unknown(),
    };
    let repository = format!("{owner}/{name}");
    let channel = match parts.as_slice() {
        [_, _, "releases", "download", tag, _] if *tag != STABLE_TAG => Some((*tag).to_string()),
        _ => None,
    };
    // A Forgejo channel's release holds only latest.json: its page is the list of releases.
    let page = match &channel {
        Some(tag) if site == GITHUB => format!("{site}/{repository}/releases/tag/{tag}"),
        _ => format!("{site}/{repository}/releases"),
    };
    let fork = !repository.eq_ignore_ascii_case(UPSTREAM);
    UpdateSource { repository, fork, channel, manifest: manifest.to_string(), page }
}

/// The builds a launcher updates to, chosen on the Settings page: the repository's releases, or its
/// development builds (the rolling pre-release `launcher-dev-<branch>` CI keeps current). On its
/// own channel a launcher only takes a newer build; on the other one it takes that channel's build
/// whatever its version (`offered`), so a development build can go back to the older release.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[ts(rename = "UpdateChannel")]
#[serde(rename_all = "lowercase")]
pub enum Channel {
    Stable,
    Dev,
}

/// The branch whose builds the development channel follows: OpenRAC's own launcher always (master
/// is only updated by release PRs, so its builds are the releases'), a fork's when built from no
/// branch (a release's).
pub const DEV_BRANCH: &str = "develop";

impl UpdateSource {
    /// The channel this source is: a release's tag (a branch's rolling one) or the latest release.
    pub fn kind(&self) -> Channel {
        if self.channel.is_some() {
            Channel::Dev
        } else {
            Channel::Stable
        }
    }

    /// The same repository's `channel`: its Stable releases, or its development builds. OpenRAC's
    /// own launcher's are always DEV_BRANCH's, so one built from another branch (master's, before
    /// develop) moves over; a fork's are those of the branch it was built from (DEV_BRANCH when it
    /// was built from none). A source on no known server has no other channel and stays as it is.
    pub fn on(&self, channel: Channel) -> UpdateSource {
        let Some(site) = site_of(&self.manifest) else { return self.clone() };
        if channel == Channel::Dev && !self.fork && self.channel.as_deref() != Some(dev_tag(DEV_BRANCH).as_str()) {
            return self.on_branch(DEV_BRANCH);
        }
        if self.kind() == channel {
            return self.clone();
        }
        match channel {
            Channel::Stable => source(&stable_manifest(site, &self.repository)),
            Channel::Dev => self.on_branch(DEV_BRANCH),
        }
    }

    /// The development builds of BRANCH in the same repository.
    pub fn on_branch(&self, branch: &str) -> UpdateSource {
        let site = site_of(&self.manifest).unwrap_or(FORGE);
        let tag = dev_tag(branch);
        source(&format!("{site}/{}/releases/download/{tag}/latest.json", self.repository))
    }

    /// The source for the player's `channel`; on a fork's development channel, `branch` replaces
    /// the built branch when given. OpenRAC's own launcher ignores `branch`.
    pub fn chosen(&self, channel: Channel, branch: Option<&str>) -> UpdateSource {
        match branch.map(str::trim).filter(|b| !b.is_empty()) {
            Some(branch) if channel == Channel::Dev && self.fork => self.on_branch(branch),
            _ => self.on(channel),
        }
    }
}

/// Whether a launcher on `current` is offered `latest`: a newer build on its own channel, any other
/// build when the player chose the other channel (`switching`), so a development build goes back to
/// the release it came after.
pub fn offered(current: &str, latest: &str, switching: bool) -> bool {
    is_newer(current, latest) || (switching && is_newer(latest, current))
}

/// The version updates are compared with: the package's, or for a build of a branch, whose
/// package carries the release's plain version (Windows' MSI and RPM take no `-dev`), that version
/// with the build's own `dev.<run>` (`OPENRAC_LAUNCHER_BUILD` when it was compiled).
pub fn effective_version(version: &str, build: Option<&str>) -> String {
    match build.map(str::trim) {
        Some(build) if !build.is_empty() && !version.contains('-') => format!("{version}-{build}"),
        _ => version.to_string(),
    }
}

/// The release the manifest offers `platform`, when it is newer than `current` (or, `switching`
/// channel, any other version: [`offered`]); an error when the manifest cannot be read.
pub fn release_for(manifest: &str, platform: &str, current: &str, switching: bool) -> Result<Option<Release>, String> {
    let manifest: Value = serde_json::from_str(manifest).map_err(|e| format!("the update manifest: {e}"))?;
    let text = |v: &Value, key: &str| v.get(key).and_then(Value::as_str).unwrap_or_default().to_string();
    let version = text(&manifest, "version");
    if version.is_empty() {
        return Err("the update manifest names no version".into());
    }
    let Some(entry) = manifest.get("platforms").and_then(|p| p.get(platform)) else { return Ok(None) };
    if !offered(current, &version, switching) {
        return Ok(None);
    }
    let (url, signature) = (text(entry, "url"), text(entry, "signature"));
    if !url.starts_with("https://") || signature.is_empty() {
        return Err(format!("the update manifest's {platform} entry has no https address or no signature"));
    }
    Ok(Some(Release {
        version,
        notes: text(&manifest, "notes"),
        date: text(&manifest, "pub_date"),
        url,
        signature,
        commit: text(&manifest, "commit"),
        size: None,
    }))
}

/// A client for public HTTPS alone. It has the same roots on desktop and Android, and leaves the
/// process's TLS provider as it is.
fn https() -> Result<reqwest::blocking::Client, String> {
    let roots = rustls::RootCertStore::from_iter(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    let tls = rustls::ClientConfig::builder_with_provider(Arc::new(rustls::crypto::ring::default_provider()))
        .with_safe_default_protocol_versions()
        .map_err(|e| e.to_string())?
        .with_root_certificates(roots)
        .with_no_client_auth();

    reqwest::blocking::Client::builder()
        .tls_backend_preconfigured(tls)
        .https_only(true)
        .timeout(Duration::from_secs(4))
        .redirect(reqwest::redirect::Policy::limited(3))
        .build()
        .map_err(|e| e.to_string())
}

/// How many bytes the file at URL has, asked without downloading it. None when the server does not
/// say: an update is offered without it too.
pub fn download_size(url: &str) -> Option<u64> {
    let reply = https().ok()?.head(url).send().ok()?.error_for_status().ok()?;
    // Not reqwest's content_length(): that is the answer's own body, and a HEAD has none.
    let length = reply.headers().get(reqwest::header::CONTENT_LENGTH)?;
    length.to_str().ok()?.parse().ok().filter(|&n| n > 0)
}

/// One commit of an update, as the update screen lists it.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, ts_rs::TS)]
#[ts(rename = "UpdateCommit")]
pub struct Commit {
    /// Its short hash, as long as the manifest's `commit`.
    pub hash: String,
    /// The first line of its message.
    pub subject: String,
}

/// Forgejo answers this many commits at a time, and [`forge_commits`] asks this many times.
const COMMIT_PAGE: usize = 50;
const COMMIT_PAGES: usize = 2;

/// Whether S is only what a repository, a tag or a commit is made of: they come from the page and go
/// into an address.
fn plain(s: &str) -> bool {
    !s.is_empty() && s != "." && s != ".." && s.chars().all(|c| c.is_ascii_alphanumeric() || "-_.".contains(c))
}

fn is_repository(s: &str) -> bool {
    s.split_once('/').is_some_and(|(owner, name)| plain(owner) && plain(name))
}

/// The commits of REPOSITORY on Forgejo that TO has and FROM has not (tags or hashes), newest first.
/// At most the newest 100.
pub fn forge_commits(
    fetch: &dyn Fetch,
    hosts: &Hosts,
    repository: &str,
    from: &str,
    to: &str,
) -> Result<Vec<Commit>, String> {
    if !is_repository(repository) || !plain(from) || !plain(to) {
        return Err(format!("{repository} {from} {to} cannot be asked for"));
    }
    let mut commits = Vec::new();
    for page in 1..=COMMIT_PAGES {
        // Without each commit's files and signature the answer is quick and small.
        let url = format!(
            "{}/repos/{repository}/commits?sha={to}&not={from}&stat=false&files=false&verification=false&limit={COMMIT_PAGE}&page={page}",
            hosts.forge
        );
        let found: Vec<Value> = serde_json::from_slice(&fetch.get(&url, true)?).map_err(|e| format!("{url}: {e}"))?;
        commits.extend(found.iter().filter_map(|c| {
            Some(Commit {
                hash: c["sha"].as_str()?.chars().take(9).collect(),
                subject: c["commit"]["message"].as_str()?.lines().next()?.to_string(),
            })
        }));
        if found.len() < COMMIT_PAGE {
            break;
        }
    }
    Ok(commits)
}

/// REPOSITORY's release tagged `tag` on Forgejo (None: there is none), or without a tag its newest
/// releases, as the API answers.
pub fn forge_releases(
    fetch: &dyn Fetch,
    hosts: &Hosts,
    repository: &str,
    tag: Option<&str>,
) -> Result<Option<Value>, String> {
    if !is_repository(repository) {
        return Err(format!("{repository} is not a repository"));
    }
    let releases = format!("{}/repos/{repository}/releases", hosts.forge);
    let url = match tag {
        Some(tag) if plain(tag) => format!("{releases}/tags/{tag}"),
        Some(tag) => return Err(format!("{tag} is not a release's tag")),
        None => format!("{releases}?limit=50"),
    };
    match fetch.get(&url, true) {
        Ok(bytes) => serde_json::from_slice(&bytes).map(Some).map_err(|e| format!("{url}: {e}")),
        Err(e) if e.ends_with("not found") => Ok(None),
        Err(e) => Err(e),
    }
}

fn decoded(base64: &str, what: &str) -> Result<String, String> {
    let bytes = base64::engine::general_purpose::STANDARD
        .decode(base64.trim())
        .map_err(|e| format!("{what} is not base64: {e}"))?;
    String::from_utf8(bytes).map_err(|_| format!("{what} is not text"))
}

/// Checks `file` against `signature` (a .sig file's content, base64) made with the key whose public
/// half is `public_key` (tauri.conf.json's `plugins.updater.pubkey`, base64). Read in pieces: an APK
/// is hundreds of megabytes.
pub fn verify(file: &Path, signature: &str, public_key: &str) -> Result<(), String> {
    let key = PublicKey::decode(&decoded(public_key, "the update key")?)
        .map_err(|e| format!("the update key cannot be read: {e}"))?;
    let signature = Signature::decode(&decoded(signature, "the update's signature")?)
        .map_err(|e| format!("the update's signature cannot be read: {e}"))?;
    let mut verifier =
        key.verify_stream(&signature).map_err(|e| format!("the update's signature cannot be checked: {e}"))?;
    let mut input = File::open(file).map_err(|e| format!("{}: {e}", file.display()))?;
    let mut buffer = vec![0u8; 1 << 20];
    loop {
        let n = input.read(&mut buffer).map_err(|e| format!("{}: {e}", file.display()))?;
        if n == 0 {
            break;
        }
        verifier.update(&buffer[..n]);
    }
    verifier.finalize().map_err(|_| "the update is not signed with OpenRAC's key: it was not installed".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(windows)]
    #[test]
    fn only_busy_files_in_the_bundled_python_block_updates() {
        use std::os::windows::fs::OpenOptionsExt;

        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        assert!(!bundled_python_busy(root));
        std::fs::create_dir_all(root.join("python/DLLs")).unwrap();
        for name in ["python/python.exe", "python/python312.dll", "python/DLLs/_bz2.pyd"] {
            let path = root.join(name);
            std::fs::write(&path, b"unchanged").unwrap();
            let lock = File::options().read(true).share_mode(1).open(&path).unwrap();
            assert!(bundled_python_busy(root), "{name}");
            assert!(!bundled_python_busy(&root.join("other")));
            drop(lock);
            assert!(!bundled_python_busy(root));
            assert_eq!(std::fs::read(path).unwrap(), b"unchanged");
        }
    }

    // A key made for these tests only (`tauri signer generate`), its private half thrown away, and
    // its signature of DATA (`tauri signer sign`).
    const PUBLIC_KEY: &str = "dW50cnVzdGVkIGNvbW1lbnQ6IG1pbmlzaWduIHB1YmxpYyBrZXk6IEEzMzRGOTAwNkNDNzQ4REUKUldUZVNNZHNBUGswbzVDVk5MRCt6ZExLaHNIOWFaN1pFWGF4M3FYOGE4TjFERE83alY5TFplYmwK";
    const SIGNATURE: &str = "dW50cnVzdGVkIGNvbW1lbnQ6IHNpZ25hdHVyZSBmcm9tIHRhdXJpIHNlY3JldCBrZXkKUlVUZVNNZHNBUGswb3lNeGtLY0YvTm1aTm9DQlVkZlQrVWtWeS9tcW9pNVYvbE1Ndkh5bVd4V0E0L0luMDZ0WDRRam9PcHdTT2NoWFdydmN0SzdqTG5TanZKbllvMFpXYkFVPQp0cnVzdGVkIGNvbW1lbnQ6IHRpbWVzdGFtcDoxNzkyMzIzNTkwCWZpbGU6ZGF0YS5iaW4KUUJjTDRxT0FNVHBhK0Z1VVhoNlIxeUYxRGN5eFJsNkJSVXhJb2g4VW1Fd2JNZ3NUY2V6UEhEcEdvM2NWQkl3U1htMkhuNWJBWk1rNGJNejJReFFpQnc9PQo=";
    const DATA: &[u8] = b"OpenRAC update test data\n";

    struct Forge;

    impl Fetch for Forge {
        fn get(&self, url: &str, _api: bool) -> Result<Vec<u8>, String> {
            match url.strip_prefix("https://forge.test/repos/o/r/releases") {
                Some("/tags/launcher-stable") => Ok(br#"{"name":"v1.2.0"}"#.to_vec()),
                Some("?limit=50") => Ok(b"[]".to_vec()),
                Some("/tags/broken") => Err(format!("{url} could not be fetched (HTTP 502)")),
                _ => Err(format!("{url}: not found")),
            }
        }
    }

    #[test]
    fn reads_forgejo_releases() {
        let hosts = Hosts { forge: "https://forge.test".into(), ..Hosts::default() };
        let ask = |repository: &str, tag: Option<&str>| forge_releases(&Forge, &hosts, repository, tag);
        assert_eq!(ask("o/r", Some("launcher-stable")).unwrap().unwrap()["name"], "v1.2.0");
        assert_eq!(ask("o/r", None).unwrap(), Some(serde_json::json!([])));
        assert_eq!(ask("o/r", Some("launcher-dev-x")).unwrap(), None);
        assert!(ask("o/r", Some("broken")).unwrap_err().contains("HTTP 502"));
        for (repository, tag) in [("o", None), ("o/r/x", None), ("../r", None), ("o/r", Some("a/../b"))] {
            assert!(ask(repository, tag).is_err(), "{repository} {tag:?}");
        }
    }

    /// A Forgejo with COUNT commits between two builds.
    struct Commits(usize);

    impl Fetch for Commits {
        fn get(&self, url: &str, _api: bool) -> Result<Vec<u8>, String> {
            let page = url
                .strip_prefix("https://forge.test/repos/o/r/commits?sha=new&not=old&")
                .and_then(|rest| rest.rsplit_once("&page="))
                .and_then(|(_, page)| page.parse::<usize>().ok())
                .ok_or(format!("{url}: not found"))?;
            let found: Vec<Value> = (0..self.0)
                .skip((page - 1) * COMMIT_PAGE)
                .take(COMMIT_PAGE)
                .map(|n| serde_json::json!({"sha": format!("{n:040}"), "commit": {"message": format!("fix: {n}\n\nMore.")}}))
                .collect();
            Ok(serde_json::to_vec(&found).unwrap())
        }
    }

    #[test]
    fn lists_an_updates_commits() {
        let hosts = Hosts { forge: "https://forge.test".into(), ..Hosts::default() };
        let ask = |count: usize, from: &str| forge_commits(&Commits(count), &hosts, "o/r", from, "new");
        assert_eq!(ask(1, "old").unwrap(), [Commit { hash: "000000000".into(), subject: "fix: 0".into() }]);
        for (count, listed) in [(0, 0), (50, 50), (70, 70), (1000, 100)] {
            assert_eq!(ask(count, "old").unwrap().len(), listed);
        }
        assert!(ask(1, "gone").is_err());
        assert!(ask(1, "old&sha=x").is_err());
        assert!(forge_commits(&Commits(1), &hosts, "../r", "old", "new").is_err());
    }

    #[test]
    fn switches_channels() {
        let release = source("https://github.com/OpenRAC/OpenRAC/releases/latest/download/latest.json");
        let branch = source("https://github.com/someone/OpenRAC/releases/download/launcher-dev-feature-x/latest.json");
        assert_eq!((release.kind(), branch.kind()), (Channel::Stable, Channel::Dev));
        // Its own channel is itself; a release's development builds are develop's.
        assert_eq!(release.on(Channel::Stable), release);
        assert_eq!(
            release.on(Channel::Dev).manifest,
            "https://github.com/OpenRAC/OpenRAC/releases/download/launcher-dev-develop/latest.json"
        );
        // OpenRAC's own launcher built from master (before develop) moves to develop's builds, and
        // one built from develop stays.
        let master = source("https://github.com/OpenRAC/OpenRAC/releases/download/launcher-dev-master/latest.json");
        assert_eq!(master.on(Channel::Dev).channel.as_deref(), Some("launcher-dev-develop"));
        let develop = master.on(Channel::Dev);
        assert_eq!(develop.on(Channel::Dev), develop);
        assert_eq!(branch.on(Channel::Dev), branch);
        let stable = branch.on(Channel::Stable);
        assert_eq!(stable.manifest, "https://github.com/someone/OpenRAC/releases/latest/download/latest.json");
        assert_eq!((stable.channel, stable.page.as_str()), (None, "https://github.com/someone/OpenRAC/releases"));
        // An address that is not GitHub's has no other channel.
        let other = source("https://example.org/latest.json");
        assert_eq!(other.on(Channel::Dev), other);
        assert_eq!(serde_json::to_string(&Channel::Dev).unwrap(), "\"dev\"");
    }

    #[test]
    fn reads_forgejos_channels() {
        let stable = source("https://git.openrac.dev/OpenRAC/OpenRAC/releases/download/launcher-stable/latest.json");
        assert_eq!(
            (stable.kind(), stable.repository.as_str(), stable.fork),
            (Channel::Stable, "OpenRAC/OpenRAC", false)
        );
        assert_eq!(stable.page, "https://git.openrac.dev/OpenRAC/OpenRAC/releases");
        let dev = stable.on(Channel::Dev);
        assert_eq!(
            dev.manifest,
            "https://git.openrac.dev/OpenRAC/OpenRAC/releases/download/launcher-dev-develop/latest.json"
        );
        assert_eq!(dev.page, "https://git.openrac.dev/OpenRAC/OpenRAC/releases");
        assert_eq!(dev.on(Channel::Stable), stable);
        // OpenRAC's own launcher built from another branch moves to develop's.
        let branch = source("https://git.openrac.dev/OpenRAC/OpenRAC/releases/download/launcher-dev-ci-x/latest.json");
        assert_eq!(branch.on(Channel::Dev), dev);
        let fork = source("https://git.openrac.dev/someone/OpenRAC/releases/download/launcher-stable/latest.json");
        assert_eq!(
            fork.chosen(Channel::Dev, Some("feature/x")).manifest,
            "https://git.openrac.dev/someone/OpenRAC/releases/download/launcher-dev-feature-x/latest.json"
        );
        // Another server with the same path is not Forgejo.
        let other =
            source("https://git.openrac.dev.example.org/OpenRAC/OpenRAC/releases/download/launcher-stable/latest.json");
        assert_eq!(other.on(Channel::Dev), other);
    }

    #[test]
    fn follows_a_forks_branch() {
        let fork = source("https://github.com/someone/OpenRAC/releases/latest/download/latest.json");
        let upstream = source("https://github.com/OpenRAC/OpenRAC/releases/latest/download/latest.json");
        assert!(fork.fork && !upstream.fork && !source("https://example.org/latest.json").fork);
        assert_eq!(dev_tag("feature/x y"), "launcher-dev-feature-x-y");
        assert_eq!(dev_tag("fix-1.2_a"), "launcher-dev-fix-1.2_a");
        let branch = fork.chosen(Channel::Dev, Some(" feature/x "));
        assert_eq!(
            branch.manifest,
            "https://github.com/someone/OpenRAC/releases/download/launcher-dev-feature-x/latest.json"
        );
        assert_eq!(branch.channel.as_deref(), Some("launcher-dev-feature-x"));
        // No branch named: the one it was built from; the releases take no branch.
        assert_eq!(fork.chosen(Channel::Dev, Some("")), fork.on(Channel::Dev));
        assert_eq!(fork.chosen(Channel::Stable, Some("feature/x")), fork);
        // OpenRAC's own launcher follows its own branch whatever is named.
        assert_eq!(upstream.chosen(Channel::Dev, Some("feature/x")), upstream.on(Channel::Dev));
    }

    #[test]
    fn compares_versions() {
        assert!(is_newer("0.7.4", "0.8.0"));
        assert!(is_newer("0.7.4", "launcher-v0.7.10"));
        assert!(is_newer("0.8.0-rc.1", "0.8.0"));
        assert!(!is_newer("0.8.0", "0.8.0"));
        assert!(!is_newer("0.8.0", "0.7.9"));
        assert!(!is_newer("0.8.0", "0.8.0-rc.1"));
        assert!(!is_newer("1.0.0", "0.99.99"));
        assert!(is_newer("0.8.0-dev.9", "0.8.0-dev.10"));
        assert!(!is_newer("0.8.0-dev.10", "0.8.0-dev.10"));
        assert!(!is_newer("0.8.0-dev.10", "0.8.0-dev.9"));
        assert!(is_newer("0.8.0-dev.10", "0.8.0"));
    }

    #[test]
    fn switches_back_to_an_older_release() {
        // On its own channel only a newer build; on the other one any other build.
        assert!(!offered("0.10.1-dev.40", "0.10.0", false));
        assert!(offered("0.10.1-dev.40", "0.10.0", true));
        assert!(offered("0.10.1-dev.40", "0.10.1", false));
        assert!(!offered("0.10.0", "0.10.0", true));
    }

    #[test]
    fn names_the_source() {
        let latest = source("https://github.com/someone/OpenRAC/releases/latest/download/latest.json");
        assert_eq!(latest.repository, "someone/OpenRAC");
        assert_eq!(latest.channel, None);
        assert_eq!(latest.page, "https://github.com/someone/OpenRAC/releases");
        let branch = source("https://github.com/someone/OpenRAC/releases/download/launcher-dev-feature-x/latest.json");
        assert_eq!(branch.repository, "someone/OpenRAC");
        assert_eq!(branch.channel.as_deref(), Some("launcher-dev-feature-x"));
        assert_eq!(branch.page, "https://github.com/someone/OpenRAC/releases/tag/launcher-dev-feature-x");
        assert_eq!(source("https://example.com/latest.json").repository, "https://example.com/latest.json");
    }

    #[test]
    fn versions_a_branch_build() {
        assert_eq!(effective_version("0.8.0", Some("dev.12")), "0.8.0-dev.12");
        assert_eq!(effective_version("0.8.0", Some("")), "0.8.0");
        assert_eq!(effective_version("0.8.0", None), "0.8.0");
        assert_eq!(effective_version("0.8.0-dev.12", Some("dev.12")), "0.8.0-dev.12");
        assert!(is_newer(&effective_version("0.8.0", Some("dev.12")), "0.8.0-dev.13"));
    }

    #[test]
    fn reads_the_manifest() {
        let manifest = r#"{"version":"0.8.0","notes":"n","pub_date":"2026-10-18T00:00:00Z","platforms":{
            "linux-x86_64":{"signature":"s","url":"https://x/a.AppImage"},
            "android-aarch64":{"signature":"sig","url":"https://x/a.apk"}}}"#;
        let release = release_for(manifest, ANDROID, "0.7.4", false).unwrap().unwrap();
        assert_eq!(release.url, "https://x/a.apk");
        assert_eq!(release.signature, "sig");
        assert_eq!(release.date, "2026-10-18T00:00:00Z");
        assert_eq!(release_for(manifest, ANDROID, "0.8.0", false).unwrap(), None);
        assert_eq!(release_for(manifest, ANDROID, "0.8.1-dev.3", false).unwrap(), None);
        assert_eq!(release_for(manifest, ANDROID, "0.8.1-dev.3", true).unwrap().unwrap().version, "0.8.0");
        assert_eq!(release_for(manifest, "windows-x86_64", "0.1.0", false).unwrap(), None);
        assert!(release_for(r#"{"platforms":{}}"#, ANDROID, "0.1.0", false).is_err());
        let plain = r#"{"version":"0.8.0","platforms":{"android-aarch64":{"signature":"s","url":"http://x/a.apk"}}}"#;
        assert!(release_for(plain, ANDROID, "0.1.0", false).is_err());
    }

    #[test]
    fn checks_the_signature() {
        let dir = tempfile::tempdir().unwrap();
        let file = dir.path().join("update.apk");
        std::fs::write(&file, DATA).unwrap();
        verify(&file, SIGNATURE, PUBLIC_KEY).unwrap();
        let mut changed = DATA.to_vec();
        changed[0] ^= 1;
        std::fs::write(&file, changed).unwrap();
        assert!(verify(&file, SIGNATURE, PUBLIC_KEY).is_err());
        assert!(verify(&file, "not base64!", PUBLIC_KEY).is_err());
    }
}

//! Launcher discovery. Addresses are hints. Only a TLS-authenticated public key can become
//! a city, and only after the player accepts the exact policy for that key.

mod dns;
mod signed;
mod wire;

use std::collections::BTreeMap;
use std::fs;
use std::net::{IpAddr, Ipv6Addr};
use std::sync::Mutex;

use serde::{Deserialize, Serialize};

use crate::multiplayer::{address, is_valid_host};
pub(crate) use signed::https;
use signed::{Cache, Source};
use wire::Status;

type Result<T> = std::result::Result<T, String>;
const CITIES: usize = 32;
const MAX_ROWS: usize = 1024;
const BAD: &str = "Enter a hostname or IP address, optionally with a port. Use [IPv6]:port for IPv6.";

pub(crate) fn endpoint(input: &str) -> Result<(String, u16)> {
    let text = input.trim();
    let (host, port) = if let Some(v6) = text.strip_prefix('[') {
        let (ip, tail) = v6.split_once(']').ok_or(BAD)?;
        ip.parse::<Ipv6Addr>().map_err(|_| BAD)?;
        (ip, if tail.is_empty() { None } else { Some(tail.strip_prefix(':').ok_or(BAD)?) })
    } else if text.parse::<Ipv6Addr>().is_ok() {
        (text, None)
    } else {
        text.split_once(':').map_or((text, None), |(h, p)| (h, Some(p)))
    };
    let port = port.unwrap_or("7770");
    if !is_valid_host(host) || port.len() > 5 || !port.bytes().all(|c| c.is_ascii_digit()) {
        return Err(BAD.into());
    }
    let port = port.parse::<u16>().map_err(|_| BAD)?;
    if port == 0 {
        return Err(BAD.into());
    }
    let host = host
        .parse::<IpAddr>()
        .map(|v| v.to_string())
        .unwrap_or_else(|_| host.trim_end_matches('.').to_ascii_lowercase());
    Ok((host, port))
}

pub(crate) fn normalize(text: &str) -> Result<String> {
    let (host, port) = endpoint(text)?;
    Ok(address(&host, port))
}

fn valid_key(key: &str) -> bool {
    key.len() == 64 && key.bytes().all(|c| c.is_ascii_hexdigit() && !c.is_ascii_uppercase())
}

#[derive(Clone, Serialize, Deserialize)]
struct City {
    slot: u8,
    address: String,
    name: String,
    region: String,
    key: String,
    policy: String,
    #[serde(default)]
    origins: Vec<String>,
    /// The lock state the player reviewed. A locked city asks for its password in the game,
    /// over TLS (CHANNEL2), so a change either way needs review again.
    #[serde(default)]
    locked: bool,
    #[serde(default)]
    ms: Option<u32>,
}

#[derive(Default, Serialize, Deserialize)]
struct Saved {
    typed: Vec<String>,
    domains: Vec<String>,
    lists: Vec<Source>,
    caches: BTreeMap<String, Cache>,
    cities: Vec<City>,
    selected: Option<u8>,
}

fn path() -> std::path::PathBuf {
    crate::saves::data_home().join("server-list.json")
}

impl Saved {
    fn load() -> Result<Self> {
        let path = path();
        match fs::read(path) {
            Ok(bytes) if bytes.len() <= 4 * 1024 * 1024 => {
                let saved: Self = serde_json::from_slice(&bytes).map_err(|_| "Unreadable server-list.json.")?;
                // A hand-edited file must not turn the next refresh into unbounded parallel work.
                if saved.domains.len() > 4
                    || saved.lists.len() > 4
                    || saved.caches.len() > 16
                    || saved.typed.len() > 32
                    || saved.cities.len() > CITIES
                {
                    return Err("Too many entries in server-list.json.".into());
                }
                Ok(saved)
            }
            Ok(_) => Err("Oversized server-list.json.".into()),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Self::default()),
            Err(e) => Err(e.to_string()),
        }
    }
    fn save(&self) -> Result<()> {
        let path = path();
        let parent = path.parent().unwrap();
        fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        let mut file = tempfile::NamedTempFile::new_in(parent).map_err(|e| e.to_string())?;
        serde_json::to_writer(&mut file, self).map_err(|e| e.to_string())?;
        file.persist(&path).map_err(|e| e.to_string())?;
        Ok(())
    }

    // Slot numbers survive reorder, disappearance and relaunch. Changing the first connection
    // never moves a city in the game's 32-bit channel filter. A locked city is accepted like any
    // other: the game negotiates room policy over TLS and asks for its password (CHANNEL2).
    fn accept(&mut self, addr: &str, status: &Status, origins: &[String]) -> Result<()> {
        let slot = self
            .cities
            .iter()
            .find(|c| c.key == status.key)
            .map(|c| c.slot)
            .or_else(|| (0..CITIES as u8).find(|i| !self.cities.iter().any(|c| c.slot == *i)))
            .ok_or("Remove a city before adding another. The game has 32 slots.")?;
        // Keep the original attribution as history, even when the listing or the
        // recommending server disappears. It never grants trust or another hop.
        let origins = self
            .cities
            .iter()
            .find(|c| c.key == status.key)
            .map(|c| c.origins.clone())
            .unwrap_or_else(|| origins.iter().take(32).cloned().collect());
        self.cities.retain(|c| c.key != status.key);
        self.cities.push(City {
            slot,
            address: addr.into(),
            name: status.name.clone(),
            region: status.region.clone(),
            key: status.key.clone(),
            policy: status.policy.clone(),
            origins,
            locked: status.locked,
            ms: Some(status.ms.min(65535)),
        });
        self.cities.sort_by_key(|c| c.slot);
        self.selected = Some(slot);
        Ok(())
    }

    fn catalog(&self) -> Result<String> {
        if self.cities.len() > CITIES || self.selected.is_some_and(|s| !self.cities.iter().any(|c| c.slot == s)) {
            return Err("Invalid city selection.".into());
        }
        let mut value = format!("1\t{}", self.selected.map_or(0, |s| u16::from(s) + 1));
        for c in &self.cities {
            let (host, port) = endpoint(&c.address)?;
            if c.slot >= 32
                || !valid_key(&c.key)
                || !valid_key(&c.policy)
                || c.name.len() > 32
                || !c.name.bytes().all(|b| (32..=126).contains(&b))
                || !(1..=5).contains(&c.region.len())
                || !c.region.bytes().all(|b| b.is_ascii_uppercase())
            {
                return Err("Invalid city data.".into());
            }
            value.push_str(&format!(
                "\n{}\t{}\t{}\t{}\t{}\t{}\t{}",
                c.slot, host, port, c.key, c.policy, c.region, c.name
            ));
        }
        Ok(value)
    }
}

/// A separate optional column set keeps older games on the v1 catalogue.
pub(crate) fn city_status() -> Result<String> {
    let saved = Saved::load()?;
    let mut rows = vec!["1".to_owned()];
    for c in saved.cities {
        if !valid_key(&c.key) || c.slot >= 32 {
            return Err("Invalid city data.".into());
        }
        rows.push(format!("{}\t{}\t{}\t{}", c.slot, c.key, u8::from(c.locked), c.ms.unwrap_or(0).min(65535)));
    }
    Ok(rows.join("\n"))
}

pub(crate) fn catalog() -> Result<String> {
    Saved::load()?.catalog()
}

/// Selects the reviewed city at exactly this endpoint (a friend's game invitation). An address
/// the player has not reviewed is never added here: its key and policy need the Servers review.
pub(crate) fn select(address: &str) -> Result<()> {
    let wanted = endpoint(address)?;
    let mut saved = Saved::load()?;
    let slot = saved
        .cities
        .iter()
        .find(|c| endpoint(&c.address).is_ok_and(|e| e == wanted))
        .map(|c| c.slot)
        .ok_or("Review this game server in Servers first, then open the invitation again.")?;
    saved.selected = Some(slot);
    saved.save()
}

#[derive(Default, Clone, Serialize)]
struct Row {
    address: String,
    label: String,
    origins: Vec<String>,
    expected: Option<String>,
    error: Option<String>,
    live: Option<Status>,
    city: Option<u8>,
    accepted: bool,
    #[serde(skip)]
    direct: bool,
    #[serde(skip)]
    conflict: bool,
}

#[derive(Default)]
struct Browser {
    roots: Vec<Row>,
    probes: BTreeMap<String, Result<Status>>,
    warnings: Vec<String>,
    lan: Vec<String>,
    hub: String,
    checked: u64,
    next: u64,
}

#[derive(Serialize)]
pub struct View {
    rows: Vec<Row>,
    #[serde(rename = "refreshIn")]
    refresh_in: u64,
    warnings: Vec<String>,
    selected: Option<u8>,
    lists: Vec<Source>,
    domains: Vec<String>,
    typed: Vec<String>,
    cities: Vec<City>,
}

fn add(rows: &mut Vec<Row>, addr: &str, label: &str, origin: String, key: Option<&str>, direct: bool) {
    let Ok(address) = normalize(addr) else {
        return;
    };
    let row = if let Some(i) = rows.iter().position(|r| r.address == address) {
        &mut rows[i]
    } else {
        if rows.len() >= MAX_ROWS {
            return;
        }
        rows.push(Row { address, ..Row::default() });
        rows.last_mut().unwrap()
    };
    if let Some(pin) = key {
        if row.expected.as_ref().is_some_and(|p| p != pin) {
            row.conflict = true;
            row.error = Some("Conflicting TLS keys for this address. Check with the operator.".into());
        }
        row.expected = Some(pin.to_string());
    }
    if !row.origins.contains(&origin) {
        row.origins.push(origin);
    }
    if row.label.is_empty() {
        row.label = label.to_string();
    }
    row.direct |= direct;
}

impl Browser {
    // One slow publisher or a dead hub should cost one timeout, not a timeout per
    // domain and publisher. The settings cap these groups at four domains and five lists.
    fn refresh(&mut self, saved: &mut Saved, hub: &str, now: u64, force: bool) -> Result<()> {
        self.checked = now;
        self.next = now.saturating_add(600);
        self.hub = hub.to_string();
        self.warnings.clear();
        self.roots.clear();
        self.probes.clear();
        let official = signed::official();
        let client = signed::https();
        std::thread::scope(|scope| {
            let regions = scope.spawn(|| wire::regions(hub));
            let domains = saved
                .domains
                .iter()
                .map(|domain| (domain, scope.spawn(move || dns::lookup(domain))))
                .collect::<Vec<_>>();
            let mut publishers = Vec::new();
            for source in std::iter::once(&official).chain(&saved.lists) {
                let mut cache = saved.caches.remove(&source.key).unwrap_or_default();
                let http = &client;
                publishers.push((
                    source,
                    scope.spawn(move || {
                        let result = cache.read(source, now, force, |url, tag| {
                            signed::fetch(http.as_ref().map_err(Clone::clone)?, url, tag)
                        });
                        (cache, result)
                    }),
                ));
            }
            for (domain, worker) in domains {
                match worker.join() {
                    Ok(Ok(found)) if !found.is_empty() => {
                        for addr in found {
                            add(&mut self.roots, &addr, "", format!("DNS · {domain}"), None, false);
                        }
                    }
                    _ => self.warnings.push(format!("No TXT or SRV reply for {domain}.")),
                }
            }
            match regions.join().unwrap_or_else(|_| Err("Lookup failed.".into())) {
                Ok(entries) => {
                    for (addr, name) in entries {
                        add(&mut self.roots, &addr, &name, format!("Hub · {hub}"), None, false);
                    }
                }
                Err(e) => self.warnings.push(format!("Hub unavailable. {e}")),
            }
            for (source, worker) in publishers {
                // A failed worker must never erase the publisher's serial history on disk.
                let (cache, entries) = worker.join().map_err(|_| "Publisher lookup failed.")?;
                self.next = self.next.min(cache.next_check());
                match entries {
                    Ok(entries) => {
                        if !cache.warning.is_empty() {
                            self.warnings.push(format!("{} · {}", source.name, cache.warning));
                        }
                        self.next = self.next.min(cache.expires);
                        let from = if source.key == official.key {
                            "Signed list · OpenRAC".to_string()
                        } else {
                            format!("Community list · {} · {}", source.name, &source.key[4..12])
                        };
                        for entry in entries {
                            let origin = if source.key == official.key {
                                format!("{from} · Deletion policy {}", entry.deletion_policy)
                            } else {
                                from.clone()
                            };
                            add(&mut self.roots, &entry.address, &entry.name, origin, Some(&entry.key), false);
                        }
                    }
                    Err(e) => self.warnings.push(format!("{} · {e}", source.name)),
                }
                saved.caches.insert(source.key.clone(), cache);
            }
            Ok(())
        })
    }

    fn rows(&self, saved: &Saved) -> Vec<Row> {
        let mut rows = self.roots.clone();
        for addr in &self.lan {
            add(&mut rows, addr, "", "Local network (mDNS)".into(), None, false);
        }
        for addr in &saved.typed {
            add(&mut rows, addr, "", "Typed address".into(), None, true);
        }
        // A city saved from a recommendation is still not an independent source.
        let roots = rows.len();
        for city in &saved.cities {
            add(&mut rows, &city.address, &city.name, "My cities".into(), Some(&city.key), true);
        }
        for i in 0..roots {
            let root = &rows[i];
            if let Some(Ok(live)) = self.probes.get(&root.address) {
                if live.hidden || root.conflict || root.expected.as_ref().is_some_and(|k| *k != live.key) {
                    continue;
                }
                let by = if live.name.is_empty() { &root.address } else { &live.name };
                let from = format!("Recommended by {by} · {}", &live.key[..8]);
                for addr in &live.peers {
                    add(&mut rows, addr, "", from.clone(), None, false);
                }
            }
        }
        // Show a freshly typed address on the first page, even with a full hub listing.
        rows.sort_by_key(|r| {
            (
                saved.typed.iter().position(|v| v == &r.address).unwrap_or(usize::MAX),
                !self.lan.contains(&r.address),
                !r.direct,
            )
        });
        let mut merged: Vec<Row> = Vec::new();
        for mut row in rows {
            if !row.conflict {
                match self.probes.get(&row.address) {
                    Some(Ok(status)) if row.expected.as_ref().is_some_and(|k| *k != status.key) => {
                        row.error = Some("TLS public key differs from the listed key.".into());
                    }
                    Some(Ok(status)) => {
                        if status.hidden && !row.direct {
                            continue;
                        }
                        if let Some(city) = saved.cities.iter().find(|c| c.key == status.key) {
                            row.city = Some(city.slot);
                            row.accepted = city.policy == status.policy && city.locked == status.locked;
                        }
                        if let Some(other) =
                            merged.iter_mut().find(|v| v.live.as_ref().is_some_and(|s| s.key == status.key))
                        {
                            for from in row.origins {
                                if !other.origins.contains(&from) {
                                    other.origins.push(from);
                                }
                            }
                            if other
                                .live
                                .as_ref()
                                .is_some_and(|s| s.policy != status.policy || s.locked != status.locked)
                            {
                                other.error = Some("Conflicting status for the same TLS key.".into());
                            }
                            continue;
                        }
                        row.live = Some(status.clone());
                    }
                    Some(Err(e)) => row.error = Some(e.clone()),
                    None => {}
                }
            }
            merged.push(row);
        }
        merged
    }

    fn visible(&mut self, rows: &[Row], addresses: &[String]) -> Result<()> {
        // Discard peers that disappeared from a recommendation. Keep confirmed aliases
        // and hidden endpoints out of the next page while the source still lists them.
        if self.probes.len() + addresses.len() > MAX_ROWS {
            self.probes.retain(|address, _| rows.iter().any(|row| row.address == *address));
        }
        if addresses.len() > 6 {
            return Err("At most six visible servers.".into());
        }
        std::thread::scope(|scope| {
            let mut workers = Vec::new();
            for addr in addresses {
                if let Some(row) = rows.iter().find(|r| r.address == *addr && !r.conflict) {
                    workers.push((addr, scope.spawn(move || wire::probe(addr, row.expected.as_deref()))));
                }
            }
            for (addr, worker) in workers {
                let result = worker.join().unwrap_or_else(|_| Err("Status unavailable.".into()));
                self.probes.insert(addr.clone(), result);
            }
        });
        Ok(())
    }
}

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "camelCase")]
pub enum Request {
    State,
    Open,
    Refresh,
    Lan,
    Hub,
    Add { address: String },
    Remove { address: String },
    Dns { domain: String },
    DropDns { domain: String },
    Follow { name: String, key: String, url: String, mirror: String },
    Unfollow { key: String },
    Probe { addresses: Vec<String> },
    Accept { address: String, key: String, policy: String },
    Forget { slot: u8 },
}

fn insert(values: &mut Vec<String>, value: String, limit: usize) -> Result<()> {
    if !values.contains(&value) && values.len() >= limit {
        return Err(format!("Remove an entry first. Limit {limit}."));
    }
    values.retain(|v| v != &value);
    values.insert(0, value);
    Ok(())
}

/// Called on the launcher's blocking pool. Keep authenticated status and the policy the player
/// saw in Rust. No endpoint, name or policy supplied by the WebView is trusted as an observation.
pub fn run(hub: &str, request: Request) -> Result<View> {
    static BROWSER: Mutex<Option<Browser>> = Mutex::new(None);
    let mut state = BROWSER.lock().map_err(|_| "Restart the launcher to browse servers.")?;
    let browser = state.get_or_insert_with(Browser::default);
    let mut saved = Saved::load()?;
    let now = crate::index::now();
    let mut refresh = false;
    let mut save = true;
    let force = matches!(request, Request::Refresh);
    // Even if review spanned an expiry, never accept a stale advertisement. Locally
    // saved addresses stay available and keep their own key and consent checks.
    if now < browser.checked || now >= browser.next {
        browser.roots.clear();
    }
    match request {
        Request::State => save = false,
        Request::Probe { addresses } => {
            browser.visible(&browser.rows(&saved), &addresses)?;
            save = false;
            for c in &mut saved.cities {
                if let Some(Ok(live)) = browser.probes.get(&c.address) {
                    if live.key == c.key && live.locked == c.locked && live.policy == c.policy {
                        c.ms = Some(live.ms.min(65535));
                        c.region.clone_from(&live.region);
                        save = true;
                    }
                }
            }
        }
        Request::Open => {
            refresh = browser.hub != hub || now < browser.checked || now >= browser.next;
            save = refresh;
        }
        Request::Refresh => refresh = true,
        Request::Lan => {
            browser.lan = dns::lan()?;
        }
        Request::Add { address } => insert(&mut saved.typed, normalize(&address)?, 32)?,
        Request::Remove { address } => saved.typed.retain(|v| *v != address),
        Request::Dns { domain } => {
            let d = domain.trim().trim_end_matches('.').to_ascii_lowercase();
            if !is_valid_host(&d) || d.len() > 239 || d.parse::<IpAddr>().is_ok() {
                return Err("Enter a DNS domain.".into());
            }
            insert(&mut saved.domains, d, 4)?;
            refresh = true;
        }
        Request::DropDns { domain } => {
            saved.domains.retain(|v| *v != domain);
            refresh = true;
        }
        Request::Follow { name, key, url, mirror } => {
            let source = Source { name, key, url, mirror };
            source.validate()?;
            if saved.lists.len() >= 4
                || saved.caches.len() >= 16 && !saved.caches.contains_key(&source.key)
                || source.key == signed::official().key
                || saved.lists.iter().any(|f| f.key == source.key)
            {
                return Err("Already following this publisher or list limit reached.".into());
            }
            saved.lists.push(source);
            refresh = true;
        }
        Request::Unfollow { key } => {
            saved.lists.retain(|f| f.key != key);
            refresh = true;
        }
        Request::Accept { address, key, policy } => {
            let row = browser
                .rows(&saved)
                .into_iter()
                .find(|r| r.address == address && r.error.is_none())
                .ok_or("Status changed. Refresh and review this server again.")?;
            let live = row
                .live
                .filter(|s| s.key == key && s.policy == policy)
                .ok_or("Status changed. Refresh and review this server again.")?;
            saved.accept(&address, &live, &row.origins)?;
        }
        Request::Hub => saved.selected = None,
        Request::Forget { slot } => {
            saved.cities.retain(|c| c.slot != slot);
            if saved.selected == Some(slot) {
                saved.selected = None;
            }
        }
    }
    if refresh {
        browser.refresh(&mut saved, hub, now, force)?;
    }
    if save {
        saved.save()?;
    }
    Ok(View {
        refresh_in: browser.next.saturating_sub(crate::index::now()).min(600),
        rows: browser.rows(&saved),
        warnings: browser.warnings.clone(),
        selected: saved.selected,
        lists: saved.lists,
        domains: saved.domains,
        typed: saved.typed,
        cities: saved.cities,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn normalizes_ipv6_and_accepts_full_dns_names() {
        assert_eq!(normalize("[::1]:9999").unwrap(), "[::1]:9999");
        assert_eq!(normalize("::1").unwrap(), "[::1]:7770");
        let host = format!("{}.{}.{}.{}", "a".repeat(63), "b".repeat(63), "c".repeat(63), "d".repeat(61));
        assert_eq!(host.len(), 253);
        assert_eq!(normalize(&host).unwrap(), format!("{host}:7770"));
        for bad in
            ["[host]:500", "::bad::", ":7770", "name:0", "example:65536", "example:", "[::1]foo", &format!("{host}x")]
        {
            assert!(normalize(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn manual_edits_and_hub_fallback_are_offline() {
        let temp = tempfile::tempdir().unwrap();
        crate::saves::with_data_home(temp.path(), || {
            let request = Request::Add { address: "[::1]:7770".into() };
            let view = run("offline.test:7177", request).unwrap();
            assert_eq!(view.rows.len(), 1);
            assert_eq!(view.rows[0].origins, ["Typed address"]);
            let status = wire::example(0);
            let accept =
                Request::Accept { address: view.rows[0].address.clone(), key: status.key, policy: status.policy };
            assert!(run("offline.test:7177", accept).is_err());
            assert!(run("offline.test:7177", Request::Hub).unwrap().selected.is_none());
            assert_eq!(catalog().unwrap(), "1\t0");
        });
    }

    #[test]
    fn hidden_and_untrusted_recommendation_chains() {
        let mut browser = Browser::default();
        let saved = Saved::default();
        add(&mut browser.roots, "one", "One", "Hub".into(), None, false);
        browser.probes.insert("one:7770".into(), Ok(wire::example(1)));
        assert!(browser.rows(&saved).is_empty());
        browser.probes.insert("one:7770".into(), Ok(wire::example(0)));
        let mut peer = wire::example(0);
        peer.key = "b".repeat(64);
        peer.peers = vec!["three.test:7770".into()];
        let mut approved = Saved::default();
        approved.accept("[::1]:7770", &peer, &["Recommended by Game".into()]).unwrap();
        browser.probes.insert("[::1]:7770".into(), Ok(peer));
        assert!(browser.rows(&approved).iter().all(|r| !r.address.starts_with("three")));
        let rows = browser.rows(&saved);
        assert_eq!(rows.len(), 2);
        assert!(rows[1].origins[0].starts_with("Recommended by Game"));
        assert!(rows.iter().all(|r| !r.address.starts_with("three")));
        browser.probes.insert("[::1]:7770".into(), Ok(wire::example(0)));
        let rows = browser.rows(&saved);
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].origins.len(), 2);
        add(&mut browser.roots, "one", "One", "Signed".into(), Some(&"b".repeat(64)), false);
        assert!(browser.rows(&saved)[0].error.is_some());
        assert_eq!(browser.rows(&saved).len(), 1);
        add(&mut browser.roots, "one", "One", "Typed".into(), Some(&"a".repeat(64)), true);
        assert!(browser.rows(&saved)[0].conflict);
    }

    #[test]
    fn an_invitation_selects_only_a_reviewed_city_at_its_exact_endpoint() {
        let temp = tempfile::tempdir().unwrap();
        crate::saves::with_data_home(temp.path(), || {
            let mut saved = Saved::default();
            saved.accept("one.test:7770", &wire::example(0), &[]).unwrap();
            let mut other = wire::example(2);
            other.key = "b".repeat(64);
            saved.accept("[::1]:7780", &other, &[]).unwrap();
            saved.selected = None;
            saved.save().unwrap();
            assert!(select("one.test:7771").is_err());
            assert!(select("two.test:7770").is_err());
            assert_eq!(Saved::load().unwrap().selected, None);
            select("[0::1]:7780").unwrap();
            assert_eq!(Saved::load().unwrap().selected, Some(1));
            select("ONE.test").unwrap();
            assert_eq!(Saved::load().unwrap().selected, Some(0));
        });
    }

    #[test]
    fn approval_is_bound_to_key_and_policy_and_relaunch_preserves_slots() {
        let temp = tempfile::tempdir().unwrap();
        crate::saves::with_data_home(temp.path(), || {
            let mut saved = Saved::default();
            assert_eq!(catalog().unwrap(), "1\t0");
            // A locked city is reviewed like any other; its password is asked for in the game.
            saved.accept("locked:7770", &wire::example(2), &[]).unwrap();
            assert!(saved.cities[0].locked);
            saved.cities[0].ms = Some(83);
            saved.save().unwrap();
            assert!(city_status().unwrap().ends_with("\t1\t83"));
            saved.cities.clear();
            saved.selected = None;
            for i in 0..32 {
                let mut status = wire::example(0);
                status.key = format!("{i:064x}");
                saved.accept(&format!("host{i}:7770"), &status, &["Recommended by Game".into()]).unwrap();
            }
            assert!(saved.accept("extra:7770", &wire::example(0), &[]).is_err());
            saved.save().unwrap();
            let text = catalog().unwrap();
            assert!(text.starts_with("1\t32\n0\thost0\t7770\t"));
            assert_eq!(text.lines().count(), 33);
            let mut saved = Saved::load().unwrap();
            assert_eq!(saved.cities[31].origins, ["Recommended by Game"]);
            saved.cities.remove(0);
            saved.accept("new:7770", &wire::example(0), &[]).unwrap();
            assert!(saved.catalog().unwrap().contains("\n31\thost31\t7770\t"));
            let mut browser = Browser::default();
            add(&mut browser.roots, "new", "", "Typed".into(), None, true);
            let mut status = wire::example(0);
            status.policy = "f".repeat(64);
            browser.probes.insert("new:7770".into(), Ok(status));
            assert!(!browser.rows(&saved)[0].accepted);
            // Locking (or unlocking) an accepted city needs review again.
            browser.probes.insert("new:7770".into(), Ok(wire::example(0)));
            assert!(browser.rows(&saved)[0].accepted);
            browser.probes.insert("new:7770".into(), Ok(wire::example(2)));
            assert!(!browser.rows(&saved)[0].accepted);
        });
    }
}

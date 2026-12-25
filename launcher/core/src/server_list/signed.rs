//! One serial history per trusted minisign publisher. A mirror is another delivery path
//! for the same bytes. A cached signature is checked again, including after a 304.

use std::collections::BTreeMap;
use std::io::Read;
use std::time::Duration;

use base64::{engine::general_purpose::STANDARD, Engine};
use minisign_verify::{PublicKey, Signature};
use reqwest::blocking::Client;
use serde::{Deserialize, Serialize};

use super::{normalize, valid_key, Result};

const LIMIT: u64 = 64 * 1024;
const REFRESH: u64 = 600;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub(super) struct Source {
    pub name: String,
    pub key: String,
    pub url: String,
    pub mirror: String,
}

pub(super) fn official() -> Source {
    let key = STANDARD.decode(crate::index::INDEX_PUBLIC_KEY).unwrap();
    Source {
        name: "OpenRAC".into(),
        key: std::str::from_utf8(&key).unwrap().lines().nth(1).unwrap().into(),
        url: "https://git.openrac.dev/OpenRAC/servers/raw/branch/main/servers.json".into(),
        mirror: "https://raw.githubusercontent.com/OpenRAC/servers/main/servers.json".into(),
    }
}

impl Source {
    pub fn validate(&self) -> Result<()> {
        if self.name.trim().is_empty()
            || self.name.len() > 48
            || self.name.chars().any(char::is_control)
            || self.key.len() != 56
            || PublicKey::from_base64(&self.key).is_err()
        {
            return Err("Enter a list name and the public key line from minisign.pub.".into());
        }
        for target in self.urls() {
            let url = reqwest::Url::parse(target).map_err(|_| "Invalid server list URL.")?;
            if target.len() > 512
                || url.scheme() != "https"
                || !url.username().is_empty()
                || url.password().is_some()
                || url.query().is_some()
                || url.fragment().is_some()
            {
                return Err("Use a direct HTTPS JSON URL without credentials, query or fragment.".into());
            }
        }
        Ok(())
    }
    fn urls(&self) -> impl Iterator<Item = &str> {
        std::iter::once(self.url.as_str()).chain((!self.mirror.is_empty()).then_some(self.mirror.as_str()))
    }
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Entry {
    pub address: String,
    pub name: String,
    pub key: String,
    #[serde(default, rename = "banList")]
    ban_list: String,
    #[serde(default, rename = "followedUntil")]
    followed_until: u64,
    #[serde(default, rename = "deletionPolicy")]
    pub deletion_policy: String,
}

impl Entry {
    // The publisher signs these fields together with the TLS key and address.
    fn eligible(&self, now: u64, approved: &[String]) -> bool {
        approved.contains(&self.ban_list)
            && self.followed_until > now
            && self.deletion_policy.len() <= 512
            && reqwest::Url::parse(&self.deletion_policy).is_ok_and(|url| {
                url.scheme() == "https"
                    && url.host_str().is_some()
                    && url.username().is_empty()
                    && url.password().is_none()
            })
    }
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
struct List {
    format: String,
    serial: u64,
    expires: u64,
    servers: Vec<Entry>,
    #[serde(skip)]
    approved: Vec<String>,
}

// Minisign authenticates the trusted comment with the body. Keep the v1 JSON readable by older clients.
fn approvals(comment: &str) -> Vec<String> {
    let Some(keys) = comment.strip_prefix("openrac-ban-lists-v1=") else { return Vec::new() };
    let mut approved = Vec::new();
    for key in keys.split(',') {
        if approved.len() >= 32 || !valid_key(key) || key.bytes().all(|b| b == b'0') {
            return Vec::new();
        }
        approved.push(key.to_owned());
    }
    approved
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub(super) struct Signed {
    body: String,
    signature: String,
}

impl Signed {
    fn verify(&self, key: &str) -> Result<List> {
        let bad = "Invalid list signature.";
        let public = PublicKey::from_base64(key).map_err(|_| bad)?;
        let sig = Signature::decode(&self.signature).map_err(|_| bad)?;
        public.verify(self.body.as_bytes(), &sig, false).map_err(|_| bad)?;
        let mut list: List = serde_json::from_str(&self.body).map_err(|_| "Invalid signed list.")?;
        list.approved = approvals(sig.trusted_comment());
        if list.format != "openrac-servers-1" || list.serial == 0 || list.servers.len() > 128 {
            return Err("Unsupported or oversized list.".into());
        }
        for server in &mut list.servers {
            server.address = normalize(&server.address)?;
            if !valid_key(&server.key) || server.name.len() > 32 || server.name.chars().any(char::is_control) {
                return Err("Invalid listing.".into());
            }
        }
        Ok(list)
    }
}

pub(crate) fn https() -> Result<Client> {
    // Use the same public roots on desktop and mobile, without replacing the process
    // provider or relaxing HTTPS for the game's self-signed endpoint exception.
    let roots = rustls::RootCertStore::from_iter(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    let tls =
        rustls::ClientConfig::builder_with_provider(std::sync::Arc::new(rustls::crypto::ring::default_provider()))
            .with_safe_default_protocol_versions()
            .map_err(|e| e.to_string())?
            .with_root_certificates(roots)
            .with_no_client_auth();
    Client::builder()
        .tls_backend_preconfigured(tls)
        .https_only(true)
        .timeout(Duration::from_secs(4))
        .redirect(reqwest::redirect::Policy::limited(3))
        .build()
        .map_err(|e| e.to_string())
}

fn text(response: reqwest::blocking::Response, limit: u64) -> Result<String> {
    let mut body = String::new();
    response
        .error_for_status()
        .map_err(|e| e.to_string())?
        .take(limit + 1)
        .read_to_string(&mut body)
        .map_err(|e| e.to_string())?;
    if body.len() as u64 > limit {
        return Err("Oversized list response.".into());
    }
    Ok(body)
}

type Download = Result<Option<(Signed, String)>>;

pub(super) fn fetch(client: &Client, url: &str, tag: Option<&str>) -> Download {
    let mut request = client.get(url);
    if let Some(etag) = tag {
        request = request.header(reqwest::header::IF_NONE_MATCH, etag);
    }
    let reply = request.send().map_err(|e| e.to_string())?;
    if reply.status() == 304 && tag.is_some() {
        return Ok(None);
    }
    let etag = reply
        .headers()
        .get(reqwest::header::ETAG)
        .and_then(|v| v.to_str().ok())
        .filter(|s| s.len() <= 256)
        .unwrap_or_default()
        .to_owned();
    let body = text(reply, LIMIT)?;
    let signature = text(client.get(format!("{url}.minisig")).send().map_err(|e| e.to_string())?, 4096)?;
    Ok(Some((Signed { body, signature }, etag)))
}

#[derive(Default, Debug, Serialize, Deserialize)]
pub(super) struct Cache {
    copy: Option<Signed>,
    checked: u64,
    tags: BTreeMap<String, String>,
    pub warning: String,
    #[serde(skip)]
    pub expires: u64,
}

impl Cache {
    pub fn next_check(&self) -> u64 {
        self.checked.saturating_add(REFRESH)
    }
    pub fn read(
        &mut self,
        source: &Source,
        now: u64,
        force: bool,
        download: impl Fn(&str, Option<&str>) -> Download,
    ) -> Result<Vec<Entry>> {
        source.validate()?;
        let mut best = self.copy.clone();
        let mut list = best.as_ref().map(|c| c.verify(&source.key)).transpose()?;
        if force
            || list.as_ref().is_some_and(|l| l.expires <= now)
            || self.checked == 0
            || now < self.checked
            || now - self.checked >= REFRESH
        {
            let mut tags = BTreeMap::new();
            let mut errors = Vec::new();
            let mut fresh = false;
            let mut fork = false;
            for url in source.urls() {
                let tag = self.tags.get(url).map(String::as_str);
                let result = download(url, tag)
                    .and_then(|got| match got {
                        Some(pair) => Ok(pair),
                        None => {
                            Ok((self.copy.clone().ok_or("Uncached response.")?, tag.unwrap_or_default().to_owned()))
                        }
                    })
                    .and_then(|(copy, etag)| Ok((copy.verify(&source.key)?, copy, etag)));
                let (candidate, copy, etag) = match result {
                    Ok(v) => v,
                    Err(e) => {
                        errors.push(e);
                        continue;
                    }
                };
                let serial = list.as_ref().map_or(0, |v| v.serial);
                if candidate.serial < serial {
                    errors.push("Older serial ignored.".into());
                    continue;
                }
                if candidate.serial == serial
                    && (best.as_ref().is_some_and(|c| c.body != copy.body)
                        || (source.key == official().key
                            && list.as_ref().is_some_and(|l| l.approved != candidate.approved)))
                {
                    fork = true;
                    continue;
                }
                if candidate.expires <= now {
                    errors.push("Expired list ignored.".into());
                    continue;
                }
                if candidate.serial > serial {
                    // Never validate a new document with an old mirror's ETag.
                    if fresh {
                        errors.push("Mirrors differ. Using the newer serial.".into());
                    }
                    tags.clear();
                    list = Some(candidate);
                    best = Some(copy);
                }
                fresh = true;
                if !etag.is_empty() {
                    tags.insert(url.to_owned(), etag);
                }
            }
            if fork {
                list = self.copy.as_ref().map(|c| c.verify(&source.key)).transpose()?;
                errors.push("Conflicting copies at the same serial. Refresh rejected.".into());
            } else if fresh {
                self.tags = tags;
                self.copy = best;
            }
            if (!fresh || fork) && list.is_some() {
                errors.push("Using the last verified copy.".into());
            }
            self.warning = errors.join(" ");
            self.checked = now;
        }
        let mut list = list.ok_or_else(|| self.warning.clone())?;
        if now >= list.expires {
            return Err("Cached server list expired.".into());
        }
        self.expires = list.expires;
        if source.key == official().key {
            let total = list.servers.len();
            list.servers.retain(|entry| entry.eligible(now, &list.approved));
            if list.servers.len() != total && !self.warning.contains("deletion policy") {
                self.warning.push_str(" Some servers lack an approved ban list or a public deletion policy.");
            }
            for entry in &list.servers {
                self.expires = self.expires.min(entry.followed_until);
            }
        }
        Ok(list.servers)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn official_rows_require_both_current_enforcement_and_a_public_deletion_policy() {
        let approved = approvals(&format!("openrac-ban-lists-v1={},{}", "a1".repeat(32), "aa".repeat(32)));
        let mut row: Entry =
            serde_json::from_value(serde_json::json!({"key":"11".repeat(32),"name":"N","address":"a:1"})).unwrap();
        assert!(!row.eligible(1, &approved));
        row.ban_list = "aa".repeat(32);
        row.followed_until = 3;
        assert!(!row.eligible(1, &approved));
        row.deletion_policy = "https://user:pass@host/delete".into();
        assert!(!row.eligible(1, &approved));
        row.deletion_policy = "https://host/delete".into();
        assert!(!row.eligible(2, &[]));
        assert!(!row.eligible(2, &["bb".repeat(32)]));
        assert!(row.eligible(2, &approved));
        assert!(!row.eligible(3, &approved));
    }

    #[test]
    fn only_the_publishers_authenticated_approval_list_counts() {
        let key = "aa".repeat(32);
        let prefix = "openrac-ban-lists-v1=";
        let mut copy = fixture(1);
        copy.signature =
            copy.signature.replace("untrusted comment: test", &format!("untrusted comment: {prefix}{key}"));
        assert!(copy.verify(&source().key).unwrap().approved.is_empty());
        copy.signature = copy.signature.replace("trusted comment: fixture", &format!("trusted comment: {prefix}{key}"));
        assert!(copy.verify(&source().key).is_err());
        for invalid in [format!("{key},bad"), "0".repeat(64), key.to_uppercase(), vec![key; 33].join(",")] {
            assert!(approvals(&format!("{prefix}{invalid}")).is_empty());
        }
    }

    fn source() -> Source {
        Source {
            name: "Test".into(),
            key: "RWRmaXh0dXJlMdUJFJsivLjJtd1ZuOal/dQzPWzpAVUZ7RtaLhNTyiNO".into(),
            url: "https://a.test/list".into(),
            mirror: "https://b.test/list".into(),
        }
    }
    fn fixture(i: usize) -> Signed {
        serde_json::from_str::<Vec<Signed>>(include_str!("fixtures.json")).unwrap().remove(i)
    }
    #[test]
    fn checks_again_after_restart_and_rejects_rollback_and_expiry() {
        official().validate().unwrap();
        let mut c = Cache::default();
        c.read(&source(), 1, false, |_, _| Ok(Some((fixture(1), "v2".into())))).unwrap();
        let mut c: Cache = serde_json::from_str(&serde_json::to_string(&c).unwrap()).unwrap();
        c.read(&source(), 600, false, |_, _| panic!()).unwrap();
        c.read(&source(), 601, false, |_, tag| {
            assert_eq!(tag, Some("v2"));
            Ok(None)
        })
        .unwrap();
        let rows = c.read(&source(), 1201, false, |_, _| Ok(Some((fixture(0), "v1".into())))).unwrap();
        assert_eq!(rows[0].address, "two.test:7770");
        assert!(c.warning.contains("Older"));
        assert!(c.read(&source(), 2000, false, |_, _| Err("offline".into())).is_err());
        c.copy.as_mut().unwrap().body.push(' ');
        assert!(c.read(&source(), 2001, false, |_, _| panic!()).is_err());
    }
    #[test]
    fn a_newer_mirror_invalidates_older_etags_and_expiry_can_precede_the_interval() {
        let mut c = Cache::default();
        let rows = c
            .read(&source(), 1810, false, |url, _| {
                let first = url.contains("a.test");
                Ok(Some((fixture(if first { 0 } else { 1 }), url.to_owned())))
            })
            .unwrap();
        assert_eq!(rows[0].address, "two.test:7770");
        assert!(c.tags.contains_key(&source().mirror));
        assert!(!c.tags.contains_key(&source().url));
        assert!(c.warning.contains("differ"));
        assert_eq!(c.expires, 2000);
        assert!(c.read(&source(), 2000, false, |_, _| Err("offline".into())).is_err());
    }

    #[test]
    fn forks_fail_closed_and_one_good_mirror_survives() {
        let mut c = Cache::default();
        assert!(c
            .read(&source(), 10, true, |url, _| Ok(Some((
                fixture(if url.contains("a.test") { 1 } else { 2 }),
                String::new()
            ))))
            .is_err());
        assert!(c.warning.contains("Conflicting"));
        let mut bad = fixture(1);
        bad.body.push(' ');
        let rows = c
            .read(&source(), 20, true, |url, _| {
                Ok(Some((if url.contains("a.test") { bad.clone() } else { fixture(0) }, String::new())))
            })
            .unwrap();
        assert_eq!(rows[0].address, "one.test:7770");
        assert!(c.warning.contains("signature"));
    }
}

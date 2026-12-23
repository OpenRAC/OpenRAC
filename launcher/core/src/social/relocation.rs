//! Moving does not open a connection to the source. The paper key redirects
//! contacts. Each contact still chooses which addresses the launcher may call.
use base64::{engine::general_purpose::STANDARD, Engine};
use serde::Deserialize;
use std::{collections::BTreeMap, path::Path};

use super::{
    decode, details, homes, lookup, profile, read, write, Device, Hub, Info, Local, Request, Result, Roster, INVALID,
};
use crate::{
    player::{checked, key_bytes},
    server_list::{endpoint, normalize},
};

fn route<'a>(text: &'a str, key: &str) -> Result<(u64, &'a str, &'a str)> {
    let (body, sig) = text.rsplit_once('|').ok_or(INVALID)?;
    let fields = body.split('|').collect::<Vec<_>>();
    let ["openrac-route-v1", root, version, hub, device, address] = fields[..] else { return Err(INVALID.into()) };
    key_bytes(hub)?;
    key_bytes(device)?;
    let revision = version.parse::<u64>().map_err(|_| INVALID)?;
    if root != key
        || !(1..100_000_000_000_000_000).contains(&revision)
        || normalize(address)? != address
        || !checked(root, body, sig)
    {
        return Err(INVALID.into());
    }
    Ok((revision, hub, address))
}

pub(crate) fn features(hub: &Hub<'_>) -> Result<(String, u64)> {
    let text = hub.ask("home:features", "")?;
    let fields = text.split(',').collect::<Vec<_>>();
    let ["4", key, time] = fields[..] else { return Err("This home doesn't support moves.".into()) };
    key_bytes(key)?;
    Ok((key.to_owned(), time.parse().map_err(|_| INVALID)?))
}

fn publish(address: &str, d: &Device, record: &str) -> Result<()> {
    let (host, port) = endpoint(address)?;
    let hub = Hub { host: &host, port };
    features(&hub)?;
    if hub.ask(&format!("home:publish:{}~{record}", d.start_record()), "")? != "ok" {
        return Err(INVALID.into());
    }
    Ok(())
}

pub(super) fn transfer(hub: &Hub<'_>, d: &Device, file: &Path, address: &str, req: &Request) -> Result<String> {
    let previous = normalize(&req.value)?;
    let old = homes::path(file, d, &previous);
    if previous == address || !old.is_file() {
        return Err("Choose a different home with a saved copy on this device.".into());
    }
    let mut local = Local::load(&old, d)?;
    key_bytes(&local.origin)?;
    if local.homes.first() != Some(&previous) || local.profile == 0 {
        return Err(INVALID.into());
    }
    let (target, _) = features(hub)?;
    if local.origin == target {
        return Err("That address points at the same home.".into());
    }
    let missing = hub.ask(&format!("status:{}", d.root), "")? == "missing";
    let current = if missing { 0 } else { lookup(hub, &d.root)?.revision };
    let version = local.revision.max(current) + 1;
    let (record, start) = d.route(&req.password, &req.extra, version, &target, address, missing)?;
    route(&record, &d.root)?;
    if missing {
        hub.ask(&format!("apply:{start}"), "")?;
    }
    let info = lookup(hub, &d.root)?;
    if info.hub != target || info.features & 4 == 0 || info.revision != current || !info.candidate.is_empty() {
        return Err("Refresh your player on the new home and finish any pending recovery.".into());
    }
    // The first refresh at a new home may already have imported local matches and career.
    let existing = read(hub, d, "read", info.now)?;
    if existing.blob != 0 {
        let to = Local::load(&homes::path(file, d, &target), d)?;
        if to.blob != existing.blob
            || !to.lists.favourites.is_empty()
            || !to.lists.recent.is_empty()
            || !to.lists.voices.is_empty()
            || !to.route.is_empty()
        {
            return Err("Choose a replacement without other saved lists.".into());
        }
        if to.lists.through > local.lists.through && local.lists.through > 0 {
            return Err("This home already has newer match history.".into());
        }
    }
    let moved: Info = decode(&hub.ask(&format!("home:move:{record}"), "")?)?;
    if moved.root != d.root || moved.hub != target || moved.revision != version {
        return Err(INVALID.into());
    }
    let mut roster = write(hub, d, "profile", version + 1, &format!("{};{address}", hex::encode(info.name)))?;
    local.profile = roster.revision;
    for key in &local.lists.blocks {
        if !roster.blocks.iter().any(|p| &p.root == key) {
            roster = write(hub, d, "block", roster.revision + 1, key)?;
        }
    }
    for (key, p) in &local.proofs {
        if roster.friends.iter().chain(&roster.blocks).any(|person| &person.root == key) {
            continue;
        }
        let authority = local.sources.get(key).unwrap_or(&local.origin);
        p.verify(&d.root, key, authority, &crate::sha256_hex(p.invite.as_bytes()))?;
        let value = STANDARD
            .encode(format!("{authority}\n{}\n{}\n{}\n{}\n{}", p.since, p.invite, p.accept, p.inviter, p.recipient));
        roster = write(hub, d, "pair", roster.revision + 1, &value)?;
    }
    let path = homes::path(file, d, &target);
    let relays = local.homes.iter().skip(1).filter(|a| a.as_str() != address).cloned().collect::<Vec<_>>();
    local.homes = vec![address.into()];
    local.origin = target;
    local.route = record.clone();
    local.revision = roster.revision;
    local.blob = 0;
    local.lists.sync(&roster);
    let encrypted = local.encrypted(&d.root, roster.revision + 1)?;
    local.save(&path, d)?;
    let saved = write(hub, d, "blob", roster.revision + 1, &encrypted)?;
    local.blob = saved.blob;
    local.revision = saved.revision;
    local.save(&path, d)?;
    local.save(&homes::path(file, d, address), d)?;
    let failures =
        std::iter::once(&address.to_owned()).chain(&relays).filter(|a| publish(a, d, &record).is_err()).count();
    Ok(if failures > 0 {
        format!("Your lists moved. {failures} homes missed the new address. Share it again from Servers.")
    } else {
        "Your lists moved. Your friends can check the new address. Set up recovery again here.".into()
    })
}

#[derive(Deserialize)]
struct Visit {
    routes: BTreeMap<String, String>,
    activity: BTreeMap<String, details::Activity>,
}

fn visit(address: &str, d: &Device, keys: &[String], local: &mut Local, roster: &mut Roster) -> Result<()> {
    let (host, port) = endpoint(address)?;
    let hub = Hub { host: &host, port };
    let (authority, time) = features(&hub)?;
    if time > 999_999_999_999 {
        return Err(INVALID.into());
    }
    let signed = profile::command(d, "visit", time, &keys.join(","))?;
    let mut reply: Visit = decode(&hub.ask(&format!("home:{signed}"), "")?)?;
    for person in &mut roster.friends {
        let key = &person.root;
        if !keys.contains(key) {
            continue;
        }
        if let Some(record) = reply.routes.remove(key) {
            let (version, _, _) = route(&record, key)?;
            if local.routes.get(key).is_none_or(|old| route(old, key).is_ok_and(|(v, _, _)| version > v)) {
                local.routes.insert(key.clone(), record);
            }
        }
        if let Some(record) = local.routes.get(key) {
            let (_, target, home) = route(record, key)?;
            if home == address && target == authority {
                if let Some(activity) = reply.activity.remove(key) {
                    details::apply_activity(person, activity, time)?;
                }
            }
        }
    }
    Ok(())
}

pub(super) fn discover(
    d: &Device,
    info: &Info,
    local: &mut Local,
    roster: &mut Roster,
    due: bool,
    req: &Request,
) -> Result<BTreeMap<String, String>> {
    let keys = roster.friends.iter().filter(|p| p.verified).map(|p| p.root.clone()).collect::<Vec<_>>();
    local.routes.retain(|k, _| keys.contains(k));
    if req.action == "announce" {
        route(&local.route, &d.root)?;
        publish(&normalize(&req.value)?, d, &local.route)?;
    }
    if !keys.is_empty() && info.features & 4 != 0 {
        if req.action == "discover" {
            let address = normalize(&req.value)?;
            for group in keys.chunks(20) {
                visit(&address, d, group, local, roster)?;
            }
        } else if due {
            for address in local.homes.clone() {
                for group in keys.chunks(20) {
                    let _ = visit(&address, d, group, local, roster);
                }
            }
        }
    }
    let mut locations = BTreeMap::new();
    for (key, text) in &local.routes {
        locations.insert(key.clone(), route(text, key)?.2.to_owned());
    }
    Ok(locations)
}

#[test]
fn redirect_binds_revision_owner_authority_and_address() {
    let paper = Device::new("11".repeat(32)).unwrap();
    let body = format!("openrac-route-v1|{}|42|{}|{}|new:88", paper.id(), "12".repeat(32), "13".repeat(32));
    let record = format!("{body}|{}", paper.social_sign(&body));
    assert_eq!(route(&record, &paper.id()).unwrap().0, 42);
    assert!(route(&record, &"77".repeat(32)).is_err());
    assert!(route(&record.replace("new:88", "other:88"), &paper.id()).is_err());
    assert!(route(&record.replace("|42|", "|43|"), &paper.id()).is_err());
}

#[test]
fn a_move_reissues_the_local_ciphertext_at_a_higher_version() {
    use crate::player::{hub::with_peer, public};
    use ed25519_dalek::SigningKey;
    let words = bip39::Mnemonic::from_entropy(&[17; 32]).unwrap();
    let seed = words.to_seed("extra");
    let root = public(&SigningKey::from_bytes(seed[..32].try_into().unwrap()));
    let d = Device::new(root.clone()).unwrap();
    let dir = tempfile::tempdir().unwrap();
    let file = dir.path().join("player.key");
    let before = homes::path(&file, &d, "old:1");
    let mut local = Local::load(&before, &d).unwrap();
    local.origin = "02".repeat(32);
    local.homes = vec!["old:1".into()];
    local.profile = 8;
    local.revision = 51;
    local.lists.update("favourite", "game:77").unwrap();
    local.lists.career = "af".repeat(256);
    local.save(&before, &d).unwrap();
    let lookup = root.clone();
    let mut revision = 0;
    let peer = move |request: &str| {
        assert!(!request.contains("extra"));
        let target = "03".repeat(32);
        if request == "home:features" {
            return Ok(format!("4,{target},100"));
        }
        if request == format!("status:{lookup}") {
            return Ok("active".into());
        }
        if let Some(record) = request.strip_prefix("home:move:") {
            let (version, hub, address) = route(record, &lookup)?;
            assert_eq!((version, hub, address), (52, target.as_str(), "new:2"));
            revision = version;
        } else if request.starts_with("home:publish:") {
            // An offline relay cannot roll back the primary commit.
            return Err("offline".into());
        } else if let Some(signed) = request.strip_prefix("home:openrac-social-v1") {
            let message = format!("openrac-social-v1{signed}");
            let (action, version, value) = profile::verify(&message, &lookup)?;
            match action {
                "read" => assert_eq!(version, 100),
                "profile" => {
                    assert_eq!(value, "4e69636b;new:2");
                    assert_eq!(version, 53);
                    revision = version;
                }
                "blob" => {
                    assert_eq!(version, 54);
                    assert!(!value.contains("game:77"));
                    revision = version;
                }
                _ => panic!("unexpected command"),
            }
            return Ok(serde_json::to_string(&Roster {
                revision,
                blob: if action == "blob" { 54 } else { 0 },
                ..Default::default()
            })
            .unwrap());
        } else {
            assert_eq!(request, format!("home:lookup:{lookup}"));
        }
        Ok(serde_json::json!({"root":lookup,"name":"Nick","id":1,"version":1,"revision":revision,"policy":0,
            "candidate":"","ready":0,"blocked":0,"recovered":0,"backup":"","hub":target,"now":100,"profile":"","features":5}).to_string())
    };
    with_peer(Box::new(peer), || {
        let mut req = Request::default();
        req.value = "old:1".into();
        req.password = words.to_string();
        let hub = Hub { host: "new", port: 2 };
        assert!(transfer(&hub, &d, &file, "new:2", &req).is_err());
        req.extra = "extra".into();
        assert!(transfer(&hub, &d, &file, "new:2", &req).unwrap().contains("missed"));
        let moved = Local::load(&homes::path(&file, &d, "new:2"), &d).unwrap();
        assert_eq!(moved.blob, 54);
        assert!(moved.lists == local.lists);
        assert_eq!(moved.export(), local.export());
    });
}

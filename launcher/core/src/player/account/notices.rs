//! Public membership is enough to warn a locked device. A watch never authorizes a signature.
use std::path::Path;

use super::{public_status, Hub, Player, View};
use crate::player::{checked, key_bytes, system};
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Default, Deserialize, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
pub(super) enum Reason {
    #[default]
    None,
    Words,
    Delayed,
    Recovery,
    Removed,
    Deleted,
}

#[derive(Deserialize, Serialize, PartialEq)]
struct Watch {
    slot: String,
    hub: String,
    root: String,
    device: String,
    recovered: u64,
    reason: Reason,
    revoked: bool,
}

fn read(file: &Path, hub: &str, slot: &str) -> Option<Watch> {
    let path = file.with_extension("watch");
    if std::fs::metadata(&path).ok()?.len() > 2048 {
        return None;
    }
    let watch: Watch = serde_json::from_slice(&std::fs::read(path).ok()?).ok()?;
    if watch.hub != hub || watch.slot != slot {
        return None;
    }
    key_bytes(&watch.root).ok()?;
    key_bytes(&watch.device).ok()?;
    Some(watch)
}

fn recovery(hub: &Hub, root: &str, view: &View) -> Reason {
    // Both routes advance lastRecovery. The first grant after start identifies the route.
    let Some(device) = view.devices.first() else { return Reason::Recovery };
    let Ok(path) = hub.ask(&format!("certificate:{device}"), "") else { return Reason::Recovery };
    let Some((body, signature)) = path.split('~').nth(1).and_then(|r| r.rsplit_once(':')) else {
        return Reason::Recovery;
    };
    let parts = body.split(':').collect::<Vec<_>>();
    if let ["openrac-id-v1", owner, _, action, author, _, "0"] = parts.as_slice() {
        if *owner == root && checked(author, body, signature) {
            if *action == "recover" && *author == root {
                return Reason::Words;
            }
            if *action == "replace" && crate::social::authority(hub, root).is_ok_and(|key| key == *author) {
                return Reason::Delayed;
            }
        }
    }
    Reason::Recovery
}

impl Player {
    pub(super) fn observe(&mut self, hub: &Hub, file: &Path, poll_locked: bool) {
        let Ok(slot) = system::slot(file) else { return };
        let old = read(file, &self.hub, &slot);
        let root = if let Some(device) = &self.active {
            device.root.clone()
        } else if let Some(previous) = &old {
            if self.view.state == "locked" {
                if !poll_locked {
                    return;
                }
                let Ok(reply) = hub.ask(&format!("status:{}", previous.root), "") else { return };
                if reply == "deleted" {
                    self.view.state = "revoked";
                    self.view.reason = Reason::Deleted;
                } else if let Ok(mut view) = public_status(&reply, &previous.root, previous.device.clone()) {
                    if view.state == "active" {
                        view.state = "locked";
                    }
                    self.view = view;
                } else {
                    return;
                }
            }
            previous.root.clone()
        } else {
            return;
        };
        let revoked = self.view.state == "revoked";
        if self.view.reason == Reason::Deleted {
            self.view.ready = 0;
        } else if let Some(previous) = old.as_ref().filter(|w| w.recovered == self.view.recovered) {
            self.view.reason = if revoked && !previous.revoked { Reason::Removed } else { previous.reason };
        }
        if self.view.recovered > 0 && matches!(self.view.reason, Reason::None | Reason::Recovery) {
            self.view.reason = recovery(hub, &root, &self.view);
        } else if revoked && self.view.reason == Reason::None {
            self.view.reason = Reason::Removed;
        }
        if revoked {
            crate::player::boot::forget(file);
            self.approval = None;
            self.active = None;
            self.view.queued = false;
        }
        let watch = Watch {
            slot,
            root,
            hub: self.hub.clone(),
            device: self.view.device.clone(),
            recovered: self.view.recovered,
            reason: self.view.reason,
            revoked,
        };
        if Some(&watch) != old.as_ref() && key_bytes(&watch.device).is_ok() {
            if let Ok(data) = serde_json::to_vec(&watch) {
                let _ = std::fs::write(file.with_extension("watch"), data);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::player::{event, hub::with_peer, public, Device};
    use ed25519_dalek::SigningKey;

    #[test]
    fn active_and_locked_devices_see_pending_then_paper_use_and_the_sign_out_reason() {
        for locked in [false, true] {
            let folder = tempfile::tempdir().unwrap();
            let file = folder.path().join("player.key");
            std::fs::write(&file, [9; 144]).unwrap();
            let root_key = SigningKey::from_bytes(&[1; 32]);
            let root = public(&root_key);
            let d = Device::new(root.clone()).unwrap();
            let id = d.id();
            let mut player = Player::default();
            player.local(d);
            let hub = Hub { host: "home", port: 1 };
            player.hub = "home:1".into();
            player.observe(&hub, &file, false);
            if locked {
                player = Player::default();
            }
            let next = "11".repeat(32);
            let grant = event(&root_key, &root, 3, "recover", &next);
            let mut first = true;
            with_peer(
                Box::new(move |request| {
                    if request == format!("certificate:{next}") {
                        return Ok(format!("start~{grant}"));
                    }
                    assert_eq!(request, format!("status:{root}"));
                    if std::mem::take(&mut first) {
                        return Ok(format!("ok:2:4e69636b:{id}:0:259300:0"));
                    }
                    Ok(format!("ok:3:4e69636b:{next}:155:0:600000"))
                }),
                || {
                    let mut poll = || {
                        player.run(&file, "home", 1, serde_json::from_str(r#"{"action":"watch"}"#).unwrap()).unwrap()
                    };
                    let pending = poll();
                    assert_eq!(pending.ready, 259300);
                    assert_eq!(pending.state, if locked { "locked" } else { "active" });
                    let signed_out = poll();
                    assert_eq!(signed_out.reason, Reason::Words);
                    assert_eq!(signed_out.state, "revoked");
                    assert!(!player.unlocked());
                },
            );
        }
    }
}

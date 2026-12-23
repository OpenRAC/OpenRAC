//! A queued claim is already signed. Never recreate it against another version or hub.
use std::io::Write;
use std::path::Path;

use super::{name_hex, status, Device, Hub, Player, Result, View, OFFLINE};
use crate::player::{checked, hub::BUSY};

const SAVE: &str = "Could not save your signed name request.";

struct Claim<'a> {
    record: &'a str,
    name: String,
    version: u64,
}

fn claim<'a>(text: &'a str, hub: &str, device: &Device) -> Option<Claim<'a>> {
    let (target, record) = text.split_once('\n')?;
    let (body, signature) = record.rsplit_once(':')?;
    let fields = body.split(':').collect::<Vec<_>>();
    let ["openrac-id-v1", root, version, "claim", author, value, work] = fields.as_slice() else {
        return None;
    };
    if target != hub || *root != device.root || *author != device.id() || !checked(author, body, signature) {
        return None;
    }
    work.parse::<u64>().ok()?;
    let name = String::from_utf8(hex::decode(value).ok()?).ok()?;
    name_hex(&name).ok()?;
    Some(Claim { record, name, version: version.parse().ok()? })
}

fn read(file: &Path) -> Option<String> {
    let path = file.with_extension("claim");
    if std::fs::metadata(&path).ok()?.len() > 1536 {
        return None;
    }
    std::fs::read_to_string(path).ok()
}

impl Player {
    pub(super) fn queue(&mut self, file: &Path, record: &str) -> Result<()> {
        let mut temp = tempfile::NamedTempFile::new_in(file.parent().ok_or(SAVE)?).map_err(|_| SAVE)?;
        write!(temp, "{}\n{record}", self.hub).map_err(|_| SAVE)?;
        temp.persist(file.with_extension("claim")).map_err(|_| SAVE)?;
        self.view.queued = true;
        self.view.claim_result.clear();
        self.view.message = "We'll keep trying for your name. You can play with your key tag.".into();
        Ok(())
    }

    pub(super) fn queued(&self, file: &Path) -> bool {
        self.active.as_ref().is_some_and(|d| read(file).is_some_and(|text| claim(&text, &self.hub, d).is_some()))
    }

    pub(super) fn retry(&self, hub: &Hub, file: &Path, current: &mut View) -> Result<()> {
        let device = self.device()?;
        let Some(text) = read(file) else { return Ok(()) };
        let Some(pending) = claim(&text, &self.hub, device) else { return Ok(()) };
        if pending.version == current.version + 1 {
            match hub.ask(&format!("apply:{}", pending.record), "") {
                Ok(reply) => *current = status(&reply, device)?,
                Err(error) if error == OFFLINE || error == BUSY => {
                    current.queued = true;
                    current.message = error;
                    return Ok(());
                }
                Err(error) => current.claim_result = error,
            }
        }
        // The hub may already have applied it before a lost reply.
        if current.name == pending.name && current.version >= pending.version {
            current.claim_result = format!("Your name is now {}.", current.name);
        } else if current.claim_result.is_empty() {
            current.claim_result = "Your account changed. Choose your name again in Profile.".into();
        }
        current.message.clone_from(&current.claim_result);
        let _ = std::fs::remove_file(file.with_extension("claim"));
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::player::{hub::with_peer, signed};

    #[test]
    fn only_the_matching_hub_retries_and_a_lost_reply_still_confirms_the_name() {
        for lost in [true, false] {
            let folder = tempfile::tempdir().unwrap();
            let file = folder.path().join("player.key");
            let d = Device::new("01".repeat(32)).unwrap();
            let id = d.id();
            let body = format!("openrac-id-v1:{}:2:claim:{id}:4e69636b:42", d.root);
            let record = format!("{body}:{}", signed(&d.key, &body));
            let mut player = Player::default();
            player.local(d);
            player.hub = "home:1".into();
            player.queue(&file, &record).unwrap();
            player.hub = "other:1".into();
            assert!(!player.queued(&file));
            player.hub = "home:1".into();
            assert!(player.queued(&file));
            let mut tries = 0;
            with_peer(
                Box::new(move |request| {
                    let claimed = format!("ok:2:4e69636b:{id}:0:0:0");
                    if request.starts_with("status:") {
                        if lost && tries == 2 {
                            return Ok(claimed);
                        }
                        return Ok(format!("ok:1::{id}:0:0:0"));
                    }
                    assert_eq!(request, format!("apply:{record}"));
                    tries += 1;
                    match tries {
                        1 => Err(BUSY.into()),
                        2 => Err(OFFLINE.into()),
                        3 if !lost => Ok(claimed),
                        _ => panic!("duplicate submission"),
                    }
                }),
                || {
                    let hub = Hub { host: "home", port: 1 };
                    for _ in 0..2 {
                        player.refresh(&hub, &file).unwrap();
                        assert!(player.view.queued);
                        assert!(file.with_extension("claim").is_file());
                    }
                    player.refresh(&hub, &file).unwrap();
                    assert_eq!(player.view.name, "Nick");
                    assert_eq!(player.view.claim_result, "Your name is now Nick.");
                    assert!(!player.view.queued);
                    assert!(!file.with_extension("claim").exists());
                },
            );
        }
    }
}

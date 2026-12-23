//! Run the launcher's normal recovery actions against a local hub transcript.
use super::*;
use crate::player::{checked, hub::with_peer};
use ed25519_dalek::SigningKey;

fn request(action: &str) -> Request {
    serde_json::from_value(serde_json::json!({
        "action":action, "passphrase":"a private replacement passphrase"
    }))
    .unwrap()
}

fn paper(accepted: bool) {
    // The public BIP39 test vector for 256 zero bits, with no extra passphrase.
    let start = include_str!("../../../tests/paper-start.txt").trim();
    let root = start.split(':').nth(1).unwrap();
    let old = start.split(':').nth(5).unwrap();
    let mut grant = String::new();
    let mut candidate = String::new();
    let peer = move |line: &str| {
        assert!(!line.contains("abandon"));
        if line == format!("status:{root}") {
            return Ok(format!("ok:2:4e69636b:{old}:0:0:0"));
        }
        if line == format!("certificate:{old}") {
            return Ok(start.to_owned());
        }
        if let Some(record) = line.strip_prefix("apply:") {
            let (body, sig) = record.rsplit_once(':').unwrap();
            candidate = body.split(':').nth(5).unwrap().to_string();
            assert_ne!(candidate, old);
            assert_eq!(body, format!("openrac-id-v1:{root}:3:recover:{root}:{candidate}:0"));
            assert!(checked(root, body, sig));
            grant = record.to_string();
            return Ok(if accepted {
                format!("ok:3:4e69636b:{candidate}:400:0:0")
            } else {
                format!("ok:2:4e69636b:{old}:0:0:0")
            });
        }
        assert_eq!(line, format!("certificate:{candidate}"));
        Ok(format!("{start}~{grant}"))
    };
    with_peer(Box::new(peer), || {
        let dir = tempfile::tempdir().unwrap();
        let file = dir.path().join("player.key");
        let mut player = Player::default();
        std::fs::write(&file, [7; 144]).unwrap();
        let mut req = request("recover");
        req.value = "abandon ".repeat(23) + "art";
        let result = player.run(&file, "home", 1, req);
        if accepted {
            let view = result.unwrap();
            assert_eq!(view.state, "active");
            assert_eq!(view.reason, notices::Reason::Words);
            assert_eq!(player.device().unwrap().root, root);
            assert!(player.signer("install").is_some());
            player.run(&file, "home", 1, request("lock")).unwrap();
        } else {
            assert!(result.is_err());
            assert!(player.signer("install").is_none());
            assert_eq!(std::fs::read(file).unwrap(), [7; 144]);
            assert_eq!(dir.path().read_dir().unwrap().count(), 1);
        }
    });
}

#[test]
fn paper_replaces_the_device_with_a_signed_grant() {
    paper(true);
}

#[test]
fn refused_paper_replacement_keeps_the_original_file() {
    paper(false);
}

fn pairing(authorized: bool) {
    let start = include_str!("../start.txt").trim();
    let root = start.split(':').nth(1).unwrap();
    let old = start.split(':').nth(5).unwrap();
    let mut id = String::new();
    let peer = move |line: &str| {
        if let Some(pair) = line.strip_prefix("pair:") {
            let (body, sig) = pair.rsplit_once(':').unwrap();
            id = body.split_once(':').unwrap().0.to_owned();
            assert!(checked(&id, &format!("openrac-pair-v1:{body}"), sig));
            return Ok(digest(&format!("openrac-pair-v1:{id}"))[..12].to_owned());
        }
        if line == format!("owner:{id}") {
            return Ok(root.to_owned());
        }
        if line == format!("certificate:{id}") {
            let author = SigningKey::from_bytes(&[if authorized { 11 } else { 12 }; 32]);
            let link = event(&author, root, 2, "link", &id);
            return Ok(format!("{start}~{link}"));
        }
        assert_eq!(line, format!("status:{root}"));
        Ok(format!("ok:2:4e69636b:{old},{id}:0:0:0"))
    };
    with_peer(Box::new(peer), || {
        let dir = tempfile::tempdir().unwrap();
        let file = dir.path().join("player.key");
        let mut player = Player::default();
        let view = player.run(&file, "home", 1, request("pair")).unwrap();
        assert_eq!(view.code.len(), 12);
        assert!(player.signer("install").is_none());
        let result = player.run(&file, "home", 1, request("finish"));
        if authorized {
            assert_eq!(result.unwrap().state, "active");
            assert_eq!(player.device().unwrap().root, root);
            assert!(player.signer("install").is_some());
            player.run(&file, "home", 1, request("lock")).unwrap();
        } else {
            assert!(result.is_err());
            assert!(player.signer("install").is_none());
            assert!(!file.exists());
        }
    });
}

#[test]
fn another_linked_device_can_approve_pairing() {
    pairing(true);
}

#[test]
fn an_unlinked_device_cannot_approve_pairing() {
    pairing(false);
}

//! Keep the exact hub challenge in the launcher until the player answers.
use super::{now, status, Device, Hub, Player, Result, Serialize, View};

const INVALID: &str = "That sign-in request didn't match. Start again on the website.";
const EXPIRED: &str = "That code expired. Get a new one on the website.";
const ACCOUNT: &str = "This link is for a different account. Check your player name.";

#[derive(Clone, Serialize)]
pub(super) struct Question {
    code: String,
    site: String,
    network: &'static str,
}

pub(super) struct Approval {
    text: String,
    code: String,
    until: u64,
    device: String,
    name: String,
}

fn trusted(site: &str) -> bool {
    site == "https://openrac.dev" || (cfg!(debug_assertions) && site == "http://localhost:3000")
}

fn valid_code(code: &str) -> bool {
    code.len() == 8 && code.bytes().all(|b| b.is_ascii_uppercase() || matches!(b, b'2'..=b'7'))
}

fn lower_hex(text: &str) -> bool {
    text.bytes().all(|b| b.is_ascii_digit() || matches!(b, b'a'..=b'f'))
}

fn challenge(text: &str, key: &str, code: &str, origin: &str, time: u64) -> Result<(Question, u64)> {
    let fields = text.split(':').collect::<Vec<_>>();
    let ["openrac-web-v1", hub, shown, site, nonce, tail @ ..] = fields.as_slice() else {
        return Err(INVALID.into());
    };
    let (network, deadline) = match tail {
        ["near", end] => ("near", end),
        ["far", end] => ("far", end),
        [end] => ("unknown", end),
        _ => return Err(INVALID.into()),
    };
    let until = deadline.parse::<u64>().map_err(|_| INVALID)?;
    if until.to_string() != *deadline || until <= time || until > time + 120 {
        return Err(EXPIRED.into());
    }
    let decoded = String::from_utf8(hex::decode(site).map_err(|_| INVALID)?).map_err(|_| INVALID)?;
    if *hub != key
        || hub.len() != 64
        || !lower_hex(hub)
        || *shown != code
        || !valid_code(code)
        || nonce.len() != 64
        || !lower_hex(nonce)
        || !lower_hex(site)
        || !trusted(&decoded)
        || (!origin.is_empty() && origin != decoded)
    {
        return Err(INVALID.into());
    }
    Ok((Question { code: code.into(), site: decoded, network }, until))
}

fn current(hub: &Hub, device: &Device) -> Result<View> {
    let view = status(&hub.ask(&format!("status:{}", device.root), "")?, device)?;
    if view.state != "active" || view.name.is_empty() {
        return Err("Sign in with a named player key on this device first.".into());
    }
    Ok(view)
}

impl Player {
    pub(super) fn website(&mut self, hub: &Hub, code: &str, origin: &str) -> Result<View> {
        self.approval = None;
        if !valid_code(code) || (!origin.is_empty() && !trusted(origin)) {
            return Err(INVALID.into());
        }
        let device = self.device()?;
        let mut view = current(hub, device)?;
        let (key, _) = crate::social::features(hub)?;
        let text = hub.ask(&format!("web:{code}"), "")?;
        let (question, until) = challenge(&text, &key, code, origin, now())?;
        self.approval = Some(Approval { text, code: code.into(), until, device: device.id(), name: view.name.clone() });
        view.website = Some(question);
        Ok(view)
    }

    pub(super) fn approve(&mut self, hub: &Hub, code: &str) -> Result<()> {
        let pending = self.approval.take().ok_or(EXPIRED)?;
        let device = self.device()?;
        if pending.code != code || pending.device != device.id() || pending.until <= now() {
            return Err(EXPIRED.into());
        }
        let view = current(hub, device)?;
        if view.name != pending.name || pending.until <= now() {
            return Err(INVALID.into());
        }
        let signature = device.social_sign(&format!("{}:{}:{}", pending.text, device.root, device.id()));
        if hub.ask(&format!("web:{code}:{}:{}:{signature}", device.root, device.id()), "")? != "ok" {
            return Err(INVALID.into());
        }
        self.view = view;
        self.view.message = "Signed in. Go back to the website.".into();
        Ok(())
    }

    pub(super) fn linked_account(&mut self, hub: &Hub, account: &str) -> Result<()> {
        let device = self.device()?;
        let view = current(hub, device)?;
        let id = crate::social::account_id(hub, &device.root)?;
        if id == 0 || (!account.is_empty() && id.to_string() != account) {
            return Err(ACCOUNT.into());
        }
        self.view = view;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::player::{checked, hub::with_peer};

    #[test]
    fn exact_origin_key_nonce_code_network_and_time() {
        let key = "ab".repeat(32);
        let site = "https://openrac.dev";
        let code = "ABCD2345";
        let text = format!("openrac-web-v1:{key}:{code}:{}:{}:far:1120", hex::encode(site), "01".repeat(32));
        let read = |input: &str| challenge(input, &key, code, site, 1000);
        assert_eq!(read(&text).unwrap().0.network, "far");
        assert_eq!(read(&text.replace(":far", ":near")).unwrap().0.network, "near");
        assert_eq!(read(&text.replace(":far", "")).unwrap().0.network, "unknown");
        for invalid in [
            text.replace("far", "same"),
            text.replace("1120", "1000"),
            text.replace("1120", "1121"),
            text.replace("1120", "01120"),
            text.replace("1120", "1120:x"),
            text.replace(&key, &"ef".repeat(32)),
            text.replace("ABCD", "ABCE"),
            text.replace(&"01".repeat(32), "00"),
            text.replace(&"01".repeat(32), &"AB".repeat(32)),
            text.replace(&hex::encode(site), "ff"),
            text.replace(&hex::encode(site), &hex::encode("https://openrac.dev.example")),
        ] {
            assert!(read(&invalid).is_err());
        }
        assert!(challenge(&text, &key, code, "http://localhost:3000", 1000).is_err());
        assert_eq!(trusted("http://localhost:3000"), cfg!(debug_assertions));
        assert!(!trusted("http://localhost:3001"));
        assert!(!valid_code("abcd1234"));
    }

    #[test]
    fn only_yes_can_sign_the_exact_reply_once() {
        let device = Device::new("ab".repeat(32)).unwrap();
        let id = device.id();
        let key = "ef".repeat(32);
        let text = format!(
            "openrac-web-v1:{key}:ABCD2345:{}:{}:near:{}",
            hex::encode("https://openrac.dev"),
            "01".repeat(32),
            now() + 120
        );
        let mut player = Player::default();
        player.local(device);
        let hub = Hub { host: "hub.openrac.dev", port: 1 };
        let calls = std::rc::Rc::new(std::cell::Cell::new(0));
        let signed = calls.clone();
        with_peer(
            Box::new(move |request| {
                if request.starts_with("status:") {
                    return Ok(format!("ok:2:4e69636b:{id}:0:0:0"));
                }
                if request == "home:features" {
                    return Ok(format!("4,{key},{}", now()));
                }
                if request == "web:ABCD2345" {
                    return Ok(text.clone());
                }
                let root = "ab".repeat(32);
                let signature = request.strip_prefix(&format!("web:ABCD2345:{root}:{id}:")).unwrap();
                assert!(checked(&id, &format!("{text}:{root}:{id}"), signature));
                signed.set(signed.get() + 1);
                Ok("ok".into())
            }),
            || {
                assert!(player.website(&hub, "ABCD2345", "https://example.com").is_err());
                let view = player.website(&hub, "ABCD2345", "").unwrap();
                assert_eq!(view.name, "Nick");
                assert_eq!(calls.get(), 0);
                assert!(player.approve(&hub, "ABCD2346").is_err());
                assert!(player.approve(&hub, "ABCD2345").is_err());
                player.website(&hub, "ABCD2345", "").unwrap();
                player.approve(&hub, "ABCD2345").unwrap();
                assert_eq!(calls.get(), 1);
                assert!(player.approve(&hub, "ABCD2345").is_err());
            },
        );
    }

    #[test]
    fn reserved_name_binds_the_exact_signed_spelling_only_once() {
        use crate::player::{digest, hub::with_password_peer};
        let start = include_str!("../start.txt").trim();
        let root = start.split(':').nth(1).unwrap();
        let mut device = Device::new(root.into()).unwrap();
        device.fixture_key(11);
        device.set_certificate(start.into()).unwrap();
        let id = device.id();
        let mut player = Player::default();
        player.local(device);
        let folder = tempfile::tempdir().unwrap();
        let file = folder.path().join("player.key");
        let mut step = 0;
        with_password_peer(
            Box::new(move |request, password| {
                step += 1;
                if step != 3 {
                    assert!(password.is_empty());
                }
                match step {
                    1 => {
                        assert_eq!(request, format!("status:{root}"));
                        Ok("missing".into())
                    }
                    2 => {
                        assert_eq!(request, format!("apply:{start}"));
                        Ok(format!("ok:1::{id}:0:0:0"))
                    }
                    3 => {
                        assert!(password == "test password");
                        let (body, signature) = request.strip_prefix("apply:").unwrap().rsplit_once(':').unwrap();
                        assert_eq!(body, format!("openrac-id-v1:{root}:2:migrate:{id}:52697665723432:88407"));
                        assert!(digest(body).starts_with("000000"));
                        assert!(checked(&id, body, signature));
                        Ok(format!("ok:2:52697665723432:{id}:0:0:0"))
                    }
                    4 => {
                        assert_eq!(request, format!("status:{root}"));
                        Ok(format!("ok:2:52697665723432:{id}:0:0:0"))
                    }
                    _ => panic!("Unexpected request"),
                }
            }),
            || {
                let req = || {
                    serde_json::from_str(r#"{"action":"migrate","value":"River42","password":"test password"}"#)
                        .unwrap()
                };
                let view = player.run(&file, "hub.openrac.dev", 7177, req()).unwrap();
                assert_eq!(view.name, "River42");
                assert!(!serde_json::to_string(&view).unwrap().contains("test password"));
                assert!(player.run(&file, "hub.openrac.dev", 7177, req()).is_err());
                assert!(!file.with_extension("claim").exists());
            },
        );
    }

    #[test]
    fn a_delete_link_must_match_the_live_account_number() {
        let root = "01".repeat(32);
        let device = Device::new(root.clone()).unwrap();
        let id = device.id();
        let mut player = Player::default();
        player.local(device);
        let hub = Hub { host: "hub.openrac.dev", port: 7177 };
        with_peer(
            Box::new(move |request| {
                if request == format!("status:{root}") {
                    return Ok(format!("ok:4:4e69636b:{id}:0:0:0"));
                }
                assert_eq!(request, format!("home:lookup:{root}"));
                Ok(serde_json::json!({"root":root,"name":"Nick","id":9,"version":4,"revision":1,
                "policy":1,"candidate":"","ready":0,"blocked":0,"recovered":0,"backup":"",
                "hub":"ef".repeat(32),"now":100,"profile":""})
                .to_string())
            }),
            || {
                assert!(player.linked_account(&hub, "7").is_err());
                player.linked_account(&hub, "9").unwrap();
                assert_eq!(player.view.name, "Nick");
            },
        );
    }
}

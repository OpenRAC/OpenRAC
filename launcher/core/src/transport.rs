//! TLS 1.3 for the game server, hub and mod-set store. The port and launcher share one pin per
//! normalized host and port. Nothing from the caller can be written before authentication.

use std::fs::{self, OpenOptions};
use std::io::{self, Read, Write};
use std::net::{TcpStream, ToSocketAddrs};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Duration;

use rustls::client::danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier};
use rustls::client::{verify_server_cert_signed_by_trust_anchor, WebPkiServerVerifier};
use rustls::crypto::ring;
use rustls::pki_types::{CertificateDer, ServerName, UnixTime};
use rustls::server::ParsedCertificate;
use rustls::{
    CertificateError, ClientConfig, ClientConnection, DigitallySignedStruct, Error, RootCertStore, SignatureScheme,
};

use crate::multiplayer::address;
use crate::sha256_hex;

/// A verified TLS connection or an explicitly configured legacy stream.
pub(crate) trait Connection: Read + Write {}
impl<T: Read + Write> Connection for T {}

/// The public verifier handles all signature proofs. Only private, self-signed leaves can use TOFU.
#[derive(Debug)]
struct Verifier {
    public: Arc<WebPkiServerVerifier>,
    private: bool,
    self_signed: AtomicBool,
}

impl ServerCertVerifier for Verifier {
    fn verify_server_cert(
        &self,
        leaf: &CertificateDer<'_>,
        chain: &[CertificateDer<'_>],
        name: &ServerName<'_>,
        ocsp: &[u8],
        now: UnixTime,
    ) -> Result<ServerCertVerified, Error> {
        match self.public.verify_server_cert(leaf, chain, name, ocsp, now) {
            Err(Error::InvalidCertificate(CertificateError::UnknownIssuer)) if self.private => {
                // Trust only this leaf as its own issuer. WebPKI checks its self-signature,
                // validity and server usage. The endpoint pin substitutes for a public DNS name.
                let mut roots = RootCertStore::empty();
                roots.add(leaf.clone())?;
                verify_server_cert_signed_by_trust_anchor(
                    &ParsedCertificate::try_from(leaf)?,
                    &roots,
                    &[],
                    now,
                    ring::default_provider().signature_verification_algorithms.all,
                )?;
                self.self_signed.store(true, Ordering::Relaxed);
                Ok(ServerCertVerified::assertion())
            }
            result => result,
        }
    }

    fn verify_tls12_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, Error> {
        self.public.verify_tls12_signature(message, cert, signature)
    }

    fn verify_tls13_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, Error> {
        self.public.verify_tls13_signature(message, cert, signature)
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.public.supported_verify_schemes()
    }
}

fn invalid(message: impl ToString) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.to_string())
}

/// Pins are committed only after CertificateVerify and Finished succeed. A first pin is written to
/// a file of its own and renamed into place (port/game/common/net/pins.cpp does the same), so a
/// simultaneous first visit in the game never reads one half written.
fn check_pin(endpoint: &str, leaf: &[u8], self_signed: bool) -> io::Result<()> {
    let dir = crate::saves::data_home().join("tls-pins");
    let name = format!("{}.sha256", sha256_hex(endpoint.as_bytes()));
    let path = dir.join(&name);
    let line = format!("{}\n", sha256_hex(leaf));
    let storage =
        |e: io::Error| invalid(format!("Cannot read or save the server certificate at {}: {e}", path.display()));
    if self_signed && !path.exists() {
        fs::create_dir_all(&dir).map_err(storage)?;
        let mut nonce = [0u8; 8];
        getrandom::fill(&mut nonce).map_err(|e| storage(io::Error::other(e)))?;
        let temp = dir.join(format!("{name}.{}-{}.tmp", std::process::id(), u64::from_le_bytes(nonce)));
        let written = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&temp)
            .and_then(|mut file| file.write_all(line.as_bytes()).and_then(|()| file.sync_all()));
        // Another attempt may have pinned the endpoint meanwhile: its pin stands. When two rename at
        // once the last is the pin, and the one that saw another certificate fails below.
        let committed = written.and_then(|()| if path.exists() { Ok(()) } else { fs::rename(&temp, &path) });
        let _ = fs::remove_file(&temp);
        if let Err(e) = committed {
            if !path.exists() {
                return Err(storage(e));
            }
        }
    }

    match fs::read(&path) {
        Ok(saved) if saved == line.as_bytes() => Ok(()),
        Ok(_) => Err(invalid(format!(
            "Server certificate changed for {endpoint}. Verify the fingerprint {} with the operator before removing {}.",
            line.trim(), path.display()
        ))),
        Err(e) if !self_signed && e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(storage(e)),
    }
}

/// Returns the first connected address. A TLS error ends the attempt without any clear-text retry.
pub(crate) fn connect(host: &str, port: u16, timeout: Duration) -> io::Result<Box<dyn Connection>> {
    let plain = std::env::var("OPENRAC_PLAIN_SERVER").ok();
    dial(host, port, timeout, plain.as_deref(), None).map(|pair| pair.0)
}

/// Player account operations always use TLS, even for a legacy play endpoint.
pub(crate) fn connect_tls(host: &str, port: u16, timeout: Duration) -> io::Result<Box<dyn Connection>> {
    dial(host, port, timeout, None, None).map(|pair| pair.0)
}

/// Compare signed discovery pins before a first visit can create an endpoint pin.
pub(crate) fn discovery(host: &str, port: u16, expected: Option<&str>) -> io::Result<(Box<dyn Connection>, String)> {
    dial(host, port, Duration::from_secs(2), None, expected)
}

fn dial(
    host: &str,
    port: u16,
    timeout: Duration,
    plain: Option<&str>,
    expected: Option<&str>,
) -> io::Result<(Box<dyn Connection>, String)> {
    let mut last = io::Error::new(io::ErrorKind::NotFound, format!("cannot find {host}"));
    for addr in (host, port).to_socket_addrs()? {
        match TcpStream::connect_timeout(&addr, timeout) {
            Ok(socket) => {
                socket.set_nodelay(true)?;
                socket.set_read_timeout(Some(timeout))?;
                socket.set_write_timeout(Some(timeout))?;
                return authenticate(socket, host, port, plain, expected);
            }
            Err(e) => last = e,
        }
    }
    Err(last)
}

/// Completes TLS even for a reachability check that has no application bytes to send.
fn authenticate(
    mut socket: TcpStream,
    host: &str,
    port: u16,
    plain: Option<&str>,
    expected: Option<&str>,
) -> io::Result<(Box<dyn Connection>, String)> {
    let host = host.strip_suffix('.').unwrap_or(host).to_ascii_lowercase();
    let endpoint = address(&host, port);
    let private = host != "openrac.dev" && !host.ends_with(".openrac.dev");
    if private && plain == Some(&endpoint) {
        return Ok((Box::new(socket), String::new()));
    }

    let name = ServerName::try_from(host).map_err(invalid)?;
    let provider = Arc::new(ring::default_provider());
    let roots = RootCertStore::from_iter(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    let verifier = Arc::new(Verifier {
        public: WebPkiServerVerifier::builder_with_provider(Arc::new(roots), provider.clone())
            .build()
            .map_err(invalid)?,
        private,
        self_signed: AtomicBool::new(false),
    });
    let config = ClientConfig::builder_with_provider(provider)
        .with_protocol_versions(&[&rustls::version::TLS13])
        .map_err(invalid)?
        .dangerous()
        .with_custom_certificate_verifier(verifier.clone())
        .with_no_client_auth();
    let mut client = ClientConnection::new(Arc::new(config), name).map_err(invalid)?;
    while client.is_handshaking() {
        client.complete_io(&mut socket)?;
    }
    let leaf =
        client.peer_certificates().and_then(|chain| chain.first()).ok_or_else(|| invalid("No TLS certificate"))?;
    let key = public_key(leaf, expected)?;
    check_pin(&endpoint, leaf.as_ref(), verifier.self_signed.load(Ordering::Relaxed))?;
    Ok((Box::new(rustls::StreamOwned::new(client, socket)), key))
}

fn public_key(leaf: &CertificateDer<'_>, expected: Option<&str>) -> io::Result<String> {
    let parsed = ParsedCertificate::try_from(leaf).map_err(invalid)?;
    let key = sha256_hex(parsed.subject_public_key_info().as_ref());
    if expected.is_some_and(|pin| pin != key) {
        return Err(invalid("TLS public key differs from the listed key. Check with the operator."));
    }
    Ok(key)
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use rustls::pki_types::PrivatePkcs8KeyDer;
    use rustls::{ServerConfig, ServerConnection, StreamOwned};
    use std::net::TcpListener;
    use std::thread::{self, JoinHandle};

    #[test]
    fn discovery_uses_the_public_key_across_certificate_renewals() {
        let key = rcgen::KeyPair::generate().unwrap();
        let issue = || rcgen::CertificateParams::new(vec!["private.test".into()]).unwrap().self_signed(&key).unwrap();
        let pin = sha256_hex(&rcgen::PublicKeyData::subject_public_key_info(&key));
        assert_eq!(public_key(issue().der(), None).unwrap(), pin);
        assert!(public_key(issue().der(), Some(&pin)).is_ok());
        assert!(public_key(issue().der(), Some(&"0".repeat(64))).is_err());
    }

    /// Each invocation creates a different self-signed leaf, as on a fresh private server.
    fn server_config(host: &str) -> Arc<ServerConfig> {
        let pair = rcgen::generate_simple_self_signed(vec![host.into()]).unwrap();
        let key = PrivatePkcs8KeyDer::from(pair.signing_key.serialize_der());
        Arc::new(
            ServerConfig::builder_with_provider(Arc::new(ring::default_provider()))
                .with_protocol_versions(&[&rustls::version::TLS13])
                .unwrap()
                .with_no_client_auth()
                .with_single_cert(vec![pair.cert.der().clone()], key.into())
                .unwrap(),
        )
    }

    /// Handles a fixed number of authenticated connections on loopback.
    pub(crate) fn serve<T: Send + 'static>(
        listener: TcpListener,
        count: usize,
        mut reply: impl FnMut(&mut StreamOwned<ServerConnection, TcpStream>) -> T + Send + 'static,
    ) -> JoinHandle<Vec<T>> {
        let config = server_config("private.test");
        thread::spawn(move || {
            let mut results = Vec::new();
            for _ in 0..count {
                let (mut tcp, _) = listener.accept().unwrap();
                tcp.set_read_timeout(Some(Duration::from_secs(3))).unwrap();
                let mut tls = ServerConnection::new(config.clone()).unwrap();
                tls.complete_io(&mut tcp).unwrap();
                let mut stream = StreamOwned::new(tls, tcp);
                results.push(reply(&mut stream));
                stream.conn.send_close_notify();
                let _ = stream.flush();
            }
            results
        })
    }

    #[test]
    fn official_host_requires_public_trust_even_when_listed_as_plain() {
        let home = tempfile::tempdir().unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let peer = thread::spawn(move || {
            let (mut tcp, _) = listener.accept().unwrap();
            tcp.set_read_timeout(Some(Duration::from_secs(3))).unwrap();
            let mut tls = ServerConnection::new(server_config("hub.openrac.dev")).unwrap();
            assert!(tls.complete_io(&mut tcp).is_err());
        });
        crate::saves::with_data_home(home.path(), || {
            let socket = TcpStream::connect(addr).unwrap();
            let plain = address("hub.openrac.dev", addr.port());
            let result = authenticate(socket, "Hub.OpenRAC.dev.", addr.port(), Some(&plain), None);
            assert_eq!(result.err().unwrap().kind(), io::ErrorKind::InvalidData);
            assert!(!home.path().join("tls-pins").exists());
        });
        peer.join().unwrap();
    }

    #[test]
    fn private_pin_is_shared_across_connections_and_cannot_be_replaced() {
        let home = tempfile::tempdir().unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let open = || connect("127.0.0.1", addr.port(), Duration::from_secs(2));
        crate::saves::with_data_home(home.path(), || {
            let original = serve(listener.try_clone().unwrap(), 2, |_| {});
            drop(open().unwrap());
            drop(open().unwrap());
            original.join().unwrap();
            let file = home.path().join("tls-pins").join(format!("{}.sha256", sha256_hex(addr.to_string().as_bytes())));
            let saved = fs::read(&file).unwrap();
            assert_eq!(saved.len(), 65);
            let replacement = serve(listener, 1, |_| {});
            assert!(open().err().unwrap().to_string().contains("certificate changed"));
            replacement.join().unwrap();
            assert_eq!(fs::read(file).unwrap(), saved);
        });
    }

    #[test]
    fn simultaneous_first_pins_each_read_a_whole_pin() {
        let home = tempfile::tempdir().unwrap();
        for round in 0..100 {
            let endpoint = format!("127.0.0.1:{}", 20_000 + round);
            let start = Arc::new(std::sync::Barrier::new(8));
            let attempts: Vec<_> = (0..8)
                .map(|_| {
                    let (home, endpoint, start) = (home.path().to_path_buf(), endpoint.clone(), start.clone());
                    thread::spawn(move || {
                        crate::saves::with_data_home(&home, || {
                            start.wait();
                            check_pin(&endpoint, b"leaf", true)
                        })
                    })
                })
                .collect();
            for attempt in attempts {
                attempt.join().unwrap().unwrap();
            }
        }
        crate::saves::with_data_home(home.path(), || {
            let changed = check_pin("127.0.0.1:20000", b"other", true).unwrap_err();
            assert!(changed.to_string().contains("certificate changed"));
        });
        for entry in fs::read_dir(home.path().join("tls-pins")).unwrap() {
            assert_eq!(entry.unwrap().path().extension().unwrap(), "sha256");
        }
    }

    #[test]
    fn a_clear_text_server_cannot_trigger_a_retry() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let peer = thread::spawn(move || {
            let (mut socket, _) = listener.accept().unwrap();
            let mut prefix = [0; 2];
            socket.read_exact(&mut prefix).unwrap();
            assert_eq!(prefix, [0x16, 0x03]);
            socket.write_all(b"plain server").unwrap();
        });
        assert!(connect("127.0.0.1", addr.port(), Duration::from_secs(2)).is_err());
        peer.join().unwrap();
    }

    #[test]
    fn legacy_exception_is_scoped_to_one_private_endpoint() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let tcp = TcpStream::connect(addr).unwrap();
        let (mut peer, _) = listener.accept().unwrap();
        let mut client = authenticate(tcp, "127.0.0.1", addr.port(), Some(&addr.to_string()), None).unwrap().0;
        client.write_all(b"hello").unwrap();
        let mut data = [0; 5];
        peer.read_exact(&mut data).unwrap();
        assert_eq!(&data, b"hello");
    }
}

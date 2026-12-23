//! Every connection from another machine is encrypted with the certificate the server made for
//! itself. Clients from before that, which knock without, learn which version to update to.

mod common;

use std::net::SocketAddr;
use std::sync::{Arc, Mutex};
use std::time::Duration;

use common::{Signaling, WAIT, start_server_config};
use futures_util::StreamExt;
use openspeak_protocol::{
    BOUND_CLIENT, ENCRYPTED_CLIENT, ErrorCode, SeenServer, ServerMessage, decode,
};
use openspeak_server::detect_ip;
use openspeak_server::tls::{Identity, Tls};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio::time::timeout;
use tokio_rustls::TlsConnector;
use tokio_rustls::rustls::client::danger::{
    HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier,
};
use tokio_rustls::rustls::crypto::{self, CryptoProvider};
use tokio_rustls::rustls::pki_types::{CertificateDer, ServerName, UnixTime};
use tokio_rustls::rustls::{ClientConfig, DigitallySignedStruct, Error, SignatureScheme};
use tokio_tungstenite::tungstenite::Message;

/// A server with a certificate, and where it is: on loopback and on this machine's network
/// address, if it has one.
async fn start() -> (Identity, SocketAddr, Option<SocketAddr>) {
    let identity = Identity::make(None).unwrap();
    let tls = Tls::new(&identity, false).await.unwrap();
    let local = start_server_config(None, None, |config| config.tls = Some(tls)).await;
    let ip = detect_ip().await;
    let remote =
        (!ip.is_loopback() && !ip.is_unspecified()).then(|| SocketAddr::new(ip, local.port()));
    if remote.is_none() {
        eprintln!("no network address here: only tests from this machine");
    }
    (identity, local, remote)
}

async fn first_message(url: String) -> Option<ServerMessage> {
    let (mut ws, _) = tokio_tungstenite::connect_async(url).await.unwrap();
    loop {
        match timeout(WAIT, ws.next()).await.expect("server went silent")?.ok()? {
            Message::Text(text) => return Some(decode(&text).unwrap()),
            Message::Close(_) => return None,
            _ => {}
        }
    }
}

fn pem(what: &str, der: &[u8]) -> String {
    use base64::Engine;
    let text = base64::engine::general_purpose::STANDARD.encode(der);
    format!("-----BEGIN {what}-----\n{text}\n-----END {what}-----\n")
}

/// As Certbot does while the server runs.
#[tokio::test]
async fn renewed_certificate_files_are_read() {
    let folder = std::env::temp_dir().join(format!("openspeak-tls-{}", std::process::id()));
    std::fs::create_dir_all(&folder).unwrap();
    let (certificate, key) = (folder.join("cert.pem"), folder.join("key.pem"));
    let write = |second: u64| {
        let made = rcgen::generate_simple_self_signed(["localhost".to_owned()]).unwrap();
        let when = std::time::UNIX_EPOCH + std::time::Duration::from_secs(1_700_000_000 + second);
        for (path, text) in [
            (&certificate, pem("CERTIFICATE", made.cert.der())),
            (&key, pem("PRIVATE KEY", &made.signing_key.serialize_der())),
        ] {
            std::fs::write(path, text).unwrap();
            std::fs::File::options().write(true).open(path).unwrap().set_modified(when).unwrap();
        }
    };
    write(0);
    let tls = Tls::from_files(&certificate, &key).await.unwrap();
    assert!(!tls.reload_files().await.unwrap());
    write(1);
    assert!(tls.reload_files().await.unwrap());
    assert!(!tls.reload_files().await.unwrap());
    // One of the two is still missing: the old ones stay, and later it works.
    let good = std::fs::read(&key).unwrap();
    std::fs::write(&key, "").unwrap();
    assert!(tls.reload_files().await.is_err());
    std::fs::write(&key, good).unwrap();
    assert!(tls.reload_files().await.unwrap());
    std::fs::remove_dir_all(folder).unwrap();
}

#[tokio::test]
async fn old_clients_from_elsewhere_learn_which_version_encrypts() {
    let (_, local, remote) = start().await;
    // Tests and tools on the same machine may go without.
    let here = first_message(format!("ws://{local}/ws")).await;
    assert!(matches!(here, Some(ServerMessage::Challenge { .. })), "{here:?}");

    let Some(remote) = remote else { return };
    let Some(ServerMessage::Error { code, client, .. }) =
        first_message(format!("ws://{remote}/ws")).await
    else {
        panic!("expected an error");
    };
    assert_eq!(code, ErrorCode::UnsupportedVersion);
    assert_eq!(client.as_deref(), Some(ENCRYPTED_CLIENT));
}

#[tokio::test]
async fn browsers_from_elsewhere_go_on_to_https() {
    let (_, _, remote) = start().await;
    let Some(remote) = remote else { return };
    let answer = get(TcpStream::connect(remote).await.unwrap(), "/admin/?x=1").await;
    assert!(answer.starts_with("http/1.1 308"), "{answer}");
    assert!(answer.contains("location: https://voice.example:9870/admin/?x=1"), "{answer}");
}

/// What a server answers over this connection, in lower case.
async fn get(mut stream: impl common::Io, path: &str) -> String {
    let request =
        format!("GET {path} HTTP/1.1\r\nHost: voice.example:9870\r\nConnection: close\r\n\r\n");
    stream.write_all(request.as_bytes()).await.unwrap();
    let mut answer = String::new();
    timeout(WAIT, stream.read_to_string(&mut answer)).await.unwrap().unwrap();
    answer.to_ascii_lowercase()
}

/// Sent on to https, they would work, and nobody would notice the password in the clear.
#[tokio::test]
async fn scripts_from_elsewhere_have_to_use_https_for_the_api() {
    let (_, local, remote) = start().await;
    // On the same machine, tests and tools may go without. This one is not logged in.
    let here = get(TcpStream::connect(local).await.unwrap(), "/api/v1/me").await;
    assert!(here.starts_with("http/1.1 401"), "{here}");

    let Some(remote) = remote else { return };
    let answer = get(TcpStream::connect(remote).await.unwrap(), "/api/v1/me").await;
    assert!(answer.starts_with("http/1.1 400"), "{answer}");
    assert!(answer.contains("invalid_request") && answer.contains("https"), "{answer}");
    assert!(!answer.contains("location:"), "{answer}");
}

#[tokio::test]
async fn browsers_only_learn_to_use_https_with_a_certificate_they_trust() {
    const HEADER: &str = "strict-transport-security: max-age=";
    let folder = std::env::temp_dir().join(format!("openspeak-hsts-{}", std::process::id()));
    std::fs::create_dir_all(&folder).unwrap();
    let (certificate, key) = (folder.join("cert.pem"), folder.join("key.pem"));
    let made = rcgen::generate_simple_self_signed(["localhost".to_owned()]).unwrap();
    std::fs::write(&certificate, pem("CERTIFICATE", made.cert.der())).unwrap();
    std::fs::write(&key, pem("PRIVATE KEY", &made.signing_key.serialize_der())).unwrap();
    let given = Tls::from_files(&certificate, &key).await.unwrap();
    std::fs::remove_dir_all(folder).unwrap();
    let own = Tls::new(&Identity::make(None).unwrap(), true).await.unwrap();

    for (tls, hsts, expected) in [(&given, true, true), (&given, false, false), (&own, true, false)]
    {
        let server = start_server_config(None, None, |config| {
            config.tls = Some(tls.clone());
            config.hsts = hsts;
        })
        .await;
        for path in ["/healthz", "/admin/"] {
            let answer = get(encrypted_stream(server).await, path).await;
            assert_eq!(answer.contains(HEADER), expected, "{hsts}: {answer}");
            // Browsers ignore it over http.
            let plain = get(TcpStream::connect(server).await.unwrap(), path).await;
            assert!(!plain.contains(HEADER), "{plain}");
        }
    }
}

#[tokio::test]
async fn connections_that_ask_for_nothing_are_closed() {
    let (_, local, _) = start().await;
    let (mut ws, _) = tokio_tungstenite::connect_async(format!("ws://{local}/ws")).await.unwrap();
    // One says nothing after the first byte, one begins a request and leaves it at that, and one
    // keeps most of the body to itself.
    let closed = async |begin: &str| {
        let mut stream = TcpStream::connect(local).await.unwrap();
        stream.write_all(begin.as_bytes()).await.unwrap();
        let mut answer = Vec::new();
        timeout(Duration::from_secs(20), stream.read_to_end(&mut answer)).await.is_ok()
    };
    let all = tokio::join!(
        closed("G"),
        closed("GET / HTTP/1.1\r\nHost: x\r\n"),
        closed(
            "POST /api/v1/login HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n\
             Content-Length: 30\r\n\r\n{\"name\":"
        ),
    );
    assert_eq!(all, (true, true, true), "still open");
    // An open WebSocket has its own rules: this one is told why it had to go.
    let mut last = None;
    while let Some(Ok(message)) = timeout(WAIT, ws.next()).await.unwrap() {
        last = Some(message);
    }
    assert!(last.is_some());
}

/// Takes any certificate and remembers it, as clients do before they compare its key.
#[derive(Debug)]
struct Remember {
    seen: Arc<Mutex<Option<Vec<u8>>>>,
    provider: Arc<CryptoProvider>,
}

impl ServerCertVerifier for Remember {
    fn verify_server_cert(
        &self,
        end_entity: &CertificateDer<'_>,
        _: &[CertificateDer<'_>],
        _: &ServerName<'_>,
        _: &[u8],
        _: UnixTime,
    ) -> Result<ServerCertVerified, Error> {
        *self.seen.lock().unwrap() = Some(end_entity.to_vec());
        Ok(ServerCertVerified::assertion())
    }

    fn verify_tls12_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        dss: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, Error> {
        let algorithms = &self.provider.signature_verification_algorithms;
        crypto::verify_tls12_signature(message, cert, dss, algorithms)
    }

    fn verify_tls13_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        dss: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, Error> {
        let algorithms = &self.provider.signature_verification_algorithms;
        crypto::verify_tls13_signature(message, cert, dss, algorithms)
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.provider.signature_verification_algorithms.supported_schemes()
    }
}

#[tokio::test]
async fn encrypted_clients_get_in_with_the_certificate_of_the_server() {
    let (identity, local, remote) = start().await;
    let provider = Arc::new(crypto::aws_lc_rs::default_provider());
    for address in [Some(local), remote].into_iter().flatten() {
        let seen = Arc::new(Mutex::new(None));
        let verifier = Remember { seen: seen.clone(), provider: provider.clone() };
        let config = ClientConfig::builder_with_provider(provider.clone())
            .with_safe_default_protocol_versions()
            .unwrap()
            .dangerous()
            .with_custom_certificate_verifier(Arc::new(verifier))
            .with_no_client_auth();
        let tcp = TcpStream::connect(address).await.unwrap();
        let name = ServerName::from(address.ip());
        let tls = TlsConnector::from(Arc::new(config)).connect(name, tcp).await.unwrap();
        let url = format!("wss://{address}/ws");
        let (mut ws, _) = tokio_tungstenite::client_async(url, tls).await.unwrap();
        let first = loop {
            if let Message::Text(text) = timeout(WAIT, ws.next()).await.unwrap().unwrap().unwrap() {
                break decode(&text).unwrap();
            }
        };
        assert!(matches!(first, Some(ServerMessage::Challenge { .. })), "{first:?}");
        assert_eq!(seen.lock().unwrap().as_deref(), Some(identity.certificate.as_slice()));
    }
}

/// An encrypted connection to this server, whatever its certificate.
async fn encrypted_stream(address: SocketAddr) -> Box<dyn common::Io> {
    let provider = Arc::new(crypto::aws_lc_rs::default_provider());
    let verifier = Remember { seen: Arc::default(), provider: provider.clone() };
    let config = ClientConfig::builder_with_provider(provider)
        .with_safe_default_protocol_versions()
        .unwrap()
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(verifier))
        .with_no_client_auth();
    let tcp = TcpStream::connect(address).await.unwrap();
    let name = ServerName::from(address.ip());
    Box::new(TlsConnector::from(Arc::new(config)).connect(name, tcp).await.unwrap())
}

async fn encrypted(address: SocketAddr) -> Signaling {
    let stream = encrypted_stream(address).await;
    let url = format!("wss://{address}/ws");
    Signaling::over(tokio_tungstenite::client_async(url, stream).await.unwrap().0).await
}

fn seen(key: &str, host: &str) -> Option<SeenServer> {
    Some(SeenServer { key: key.to_owned(), host: host.to_owned() })
}

async fn login(mut ws: Signaling, seen: Option<SeenServer>, name: &str) -> Result<(), ErrorCode> {
    ws.seen = seen;
    match ws.login(name, None).await {
        ServerMessage::Welcome { .. } => Ok(()),
        ServerMessage::Error { code, client, .. } => {
            let update = (code == ErrorCode::UnsupportedVersion).then_some(BOUND_CLIENT);
            assert_eq!(client.as_deref(), update);
            Err(code)
        }
        other => panic!("{other:?}"),
    }
}

#[tokio::test]
async fn logins_made_for_another_server_are_refused() {
    let (identity, local, _) = start().await;
    let ws = encrypted(local).await;
    assert!(ws.bound, "the server says that it checks");
    assert_eq!(login(ws, seen(&identity.fingerprint(), ""), "Anna").await, Ok(()));
    // Anna is at another server, which passes on our challenge to her, and her answer to us.
    let elsewhere = Identity::make(None).unwrap().fingerprint();
    for wrong in [seen(&elsewhere, ""), seen(&elsewhere, "evil.example.org"), seen("", "")] {
        let refused = login(encrypted(local).await, wrong, "Anna").await;
        assert_eq!(refused, Err(ErrorCode::WrongServer));
    }
    // It cannot say something else than she signed.
    let mut ws = encrypted(local).await;
    ws.seen = seen(&elsewhere, "");
    let mut identity_sent = ws.identity(&common::profile_key("Anna"));
    identity_sent.server = seen(&identity.fingerprint(), "");
    ws.send(&openspeak_protocol::ClientMessage::Hello {
        nickname: "Anna".into(),
        password: None,
        identity: Some(identity_sent),
        account_password: None,
        bot_key: None,
        h264: false,
    })
    .await;
    assert_eq!(ws.error().await, ErrorCode::AuthenticationFailed);
    // Clients from before that get in, without a database to remember who can do better.
    assert_eq!(login(encrypted(local).await, None, "Old").await, Ok(()));
}

#[tokio::test]
async fn old_logins_can_be_refused_for_all() {
    let identity = Identity::make(None).unwrap();
    let tls = Tls::new(&identity, false).await.unwrap();
    let server = start_server_config(None, None, |config| {
        config.tls = Some(tls);
        config.refuse_old_logins = true;
    })
    .await;
    let refused = login(encrypted(server).await, None, "Old").await;
    assert_eq!(refused, Err(ErrorCode::UnsupportedVersion));
    assert_eq!(
        login(encrypted(server).await, seen(&identity.fingerprint(), ""), "New").await,
        Ok(())
    );
}

#[tokio::test]
async fn behind_a_proxy_the_name_counts() {
    // Without the name of the proxy's certificate the server cannot tell, and does not ask.
    let unknown = start_server_config(None, None, |_| {}).await;
    assert!(!Signaling::open(unknown).await.bound);
    let tls = Tls::new(&Identity::make(None).unwrap(), false).await.unwrap();
    let encrypts_too = start_server_config(None, None, |config| {
        config.tls = Some(tls);
        config.trusted_proxies = vec![[127, 0, 0, 1].into()];
    })
    .await;
    assert!(!encrypted(encrypts_too).await.bound);

    let named = start_server_config(None, None, |config| {
        config.public_hosts = vec!["Voice.example.org".into()];
    })
    .await;
    let ws = Signaling::open(named).await;
    assert!(ws.bound);
    assert_eq!(login(ws, seen("whatever", "voice.example.org"), "Anna").await, Ok(()));
    for host in ["evil.example.org", "", "voice.example.org\n"] {
        let refused = login(Signaling::open(named).await, seen("whatever", host), "Ben").await;
        assert!(refused.is_err(), "{host:?}");
    }
}

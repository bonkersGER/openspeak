//! The certificate a server makes for itself, so that every connection is encrypted without
//! anyone having to set one up. Clients remember its key on the first connection, or take it
//! from a link, so it is the key that counts: renewals keep it.

use aws_lc_rs::digest::{SHA256, digest};
use axum::http::Request;
use axum_server::accept::Accept;
use axum_server::tls_rustls::RustlsConfig;
use base64::Engine;
use base64::engine::general_purpose::{STANDARD, URL_SAFE_NO_PAD};
use rcgen::{CertificateParams, DistinguishedName, DnType, KeyPair, PKCS_ECDSA_P256_SHA256};
use std::collections::{BTreeMap, HashMap};
use std::future::Future;
use std::io;
use std::net::IpAddr;
use std::path::PathBuf;
use std::pin::Pin;
use std::sync::{Arc, Mutex, RwLock};
use std::task::{Context, Poll};
use std::time::{Instant, SystemTime};
use time::{Duration, OffsetDateTime};
use tokio::net::TcpStream;
use tokio_rustls::TlsAcceptor;
use tokio_rustls::rustls::pki_types::CertificateDer;
use tokio_rustls::rustls::pki_types::pem::PemObject;
use tokio_rustls::server::TlsStream;
use tokio_util::either::Either;
use tower_service::Service;

use crate::access::ip_key;

/// Names of the settings it is kept in, and so also in backups.
pub const KEY: &str = "tls.key";
pub const CERTIFICATE: &str = "tls.certificate";
pub const UNTIL: &str = "tls.until";

/// How long a new connection may take until its first request is there.
const FIRST_REQUEST: std::time::Duration = std::time::Duration::from_secs(10);
/// How long a connection may wait for its next request. Browsers simply open another one.
const NEXT_REQUEST: std::time::Duration = std::time::Duration::from_secs(30);

/// Closes connections that ask for nothing, or somebody could use up all the server can have
/// without logging in. WebSockets are not affected once they are open.
pub fn close_silent<A: axum_server::Address, Acc>(
    mut server: axum_server::Server<A, Acc>,
) -> axum_server::Server<A, Acc> {
    server.http_builder().http1().header_read_timeout(NEXT_REQUEST);
    server
        .http_builder()
        .http2()
        .keep_alive_interval(NEXT_REQUEST)
        .keep_alive_timeout(FIRST_REQUEST);
    server.first_request_timeout(FIRST_REQUEST)
}

/// How long a certificate is valid. Clients check the key, not the dates.
const VALID: Duration = Duration::days(3650);
/// Renewed this long before it ends.
const RENEW_BEFORE: Duration = Duration::days(365);

/// A key in PKCS#8 and a certificate for it, both DER.
#[derive(Clone)]
pub struct Identity {
    pub key: Vec<u8>,
    pub certificate: Vec<u8>,
    /// Seconds since 1970.
    pub until: i64,
}

impl Identity {
    /// A new key and certificate, or a new certificate for `key`.
    pub fn make(key: Option<&[u8]>) -> anyhow::Result<Self> {
        let pair = match key {
            Some(der) => KeyPair::try_from(der)?,
            None => KeyPair::generate_for(&PKCS_ECDSA_P256_SHA256)?,
        };
        let mut params =
            CertificateParams::new(vec!["openspeak".to_owned(), "localhost".to_owned()])?;
        let mut name = DistinguishedName::new();
        name.push(DnType::CommonName, "OpenSpeak");
        params.distinguished_name = name;
        let now = OffsetDateTime::now_utc();
        params.not_before = now - Duration::days(1);
        params.not_after = now + VALID;
        let certificate = params.self_signed(&pair)?;
        Ok(Self {
            key: pair.serialize_der(),
            certificate: certificate.der().to_vec(),
            until: params.not_after.unix_timestamp(),
        })
    }

    /// From the settings, if all of it is there and fits together.
    pub fn from_settings(settings: &BTreeMap<String, String>) -> Option<Self> {
        let key = STANDARD.decode(settings.get(KEY)?).ok()?;
        let certificate = STANDARD.decode(settings.get(CERTIFICATE)?).ok()?;
        let until = settings.get(UNTIL)?.parse().ok()?;
        KeyPair::try_from(key.as_slice()).ok()?;
        public_key_in(&certificate)?;
        Some(Self { key, certificate, until })
    }

    pub fn to_settings(&self) -> [(&'static str, String); 3] {
        [
            (KEY, STANDARD.encode(&self.key)),
            (CERTIFICATE, STANDARD.encode(&self.certificate)),
            (UNTIL, self.until.to_string()),
        ]
    }

    /// Whether the certificate ends within a year, so that a new one is due.
    pub fn due(&self) -> bool {
        self.until < (OffsetDateTime::now_utc() + RENEW_BEFORE).unix_timestamp()
    }

    /// What clients compare: SHA-256 of the public key exactly as it is in the certificate,
    /// Base64 for URLs. Renewals keep it.
    pub fn fingerprint(&self) -> String {
        let key = public_key_in(&self.certificate).expect("made here or checked when read");
        URL_SAFE_NO_PAD.encode(digest(&SHA256, key))
    }
}

/// The fingerprint of the key in a DER certificate, as [`Identity::fingerprint`] gives it. For
/// tools that check a server the way clients do. `None` if it cannot be read.
pub fn fingerprint_of(certificate: &[u8]) -> Option<String> {
    public_key_in(certificate).map(|key| URL_SAFE_NO_PAD.encode(digest(&SHA256, key)))
}

/// Where a DER element at `at` has its content, and where it ends.
fn element(der: &[u8], at: usize) -> Option<(usize, usize)> {
    let first = *der.get(at + 1)?;
    let mut start = at + 2;
    let length = if first & 0x80 == 0 {
        usize::from(first)
    } else {
        let count = usize::from(first & 0x7f);
        let bytes = der.get(start..start + count)?;
        start += count;
        bytes.iter().fold(0usize, |n, b| (n << 8) | usize::from(*b))
    };
    let end = start.checked_add(length)?;
    (end <= der.len()).then_some((start, end))
}

/// The SubjectPublicKeyInfo of a certificate, as clients hash it.
fn public_key_in(certificate: &[u8]) -> Option<&[u8]> {
    let (tbs, _) = element(certificate, 0)?;
    let (mut at, _) = element(certificate, tbs)?;
    // The version, if it is there.
    if certificate.get(at) == Some(&0xa0) {
        at = element(certificate, at)?.1;
    }
    // Serial number, signature, issuer, validity, subject.
    for _ in 0..5 {
        at = element(certificate, at)?.1;
    }
    certificate.get(at..element(certificate, at)?.1)
}

/// The certificate a server presents and the fingerprint of its key.
pub struct Tls {
    config: RustlsConfig,
    /// Only for certificates the server made: others are from an authority clients trust.
    fingerprint: RwLock<Option<String>>,
    /// Of whatever certificate is in use, and of the one before with the time it was replaced.
    keys: RwLock<(String, Option<(String, Instant)>)>,
    /// Made by the server and kept in its database, rather than files someone gave it.
    pub own: bool,
    files: Option<Files>,
}

/// Where a certificate somebody gave the server is, and from when the one in use is.
struct Files {
    certificate: PathBuf,
    key: PathBuf,
    seen: Mutex<[Option<SystemTime>; 2]>,
}

impl Files {
    fn times(&self) -> [Option<SystemTime>; 2] {
        [&self.certificate, &self.key].map(|f| std::fs::metadata(f).ok()?.modified().ok())
    }

    fn read(&self) -> io::Result<(Vec<u8>, Vec<u8>)> {
        Ok((std::fs::read(&self.certificate)?, std::fs::read(&self.key)?))
    }
}

/// The fingerprint of the first certificate in a PEM file, which is that of the server.
fn key_in_pem(certificates: &[u8]) -> io::Result<String> {
    CertificateDer::from_pem_slice(certificates)
        .ok()
        .and_then(|certificate| fingerprint_of(&certificate))
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "no certificate in the file"))
}

impl Tls {
    pub async fn new(identity: &Identity, own: bool) -> io::Result<Arc<Self>> {
        let config =
            RustlsConfig::from_der(vec![identity.certificate.clone()], identity.key.clone())
                .await?;
        let fingerprint = RwLock::new(Some(identity.fingerprint()));
        let keys = RwLock::new((identity.fingerprint(), None));
        Ok(Arc::new(Self { config, fingerprint, keys, own, files: None }))
    }

    /// From PEM files, such as those of Let's Encrypt.
    pub async fn from_files(
        certificate: &std::path::Path,
        key: &std::path::Path,
    ) -> anyhow::Result<Arc<Self>> {
        let files =
            Files { certificate: certificate.into(), key: key.into(), seen: Mutex::default() };
        // Before reading, or a change in between would go unnoticed.
        *files.seen.lock().expect("not poisoned") = files.times();
        let (certificate, key) = files.read()?;
        let keys = RwLock::new((key_in_pem(&certificate)?, None));
        let config = RustlsConfig::from_pem(certificate, key).await?;
        Ok(Arc::new(Self {
            config,
            fingerprint: RwLock::new(None),
            keys,
            own: false,
            files: Some(files),
        }))
    }

    /// Reads the files again if they have changed, as Certbot renews them every few weeks.
    /// Connections to come get the new certificate. Whether there was one.
    pub async fn reload_files(&self) -> io::Result<bool> {
        let Some(files) = &self.files else { return Ok(false) };
        let now = files.times();
        if now == *files.seen.lock().expect("not poisoned") {
            return Ok(false);
        }
        // Certificate and key may not fit together yet. Then this fails, the old ones stay, and
        // the next time tries again.
        let (certificate, key) = files.read()?;
        let fingerprint = key_in_pem(&certificate)?;
        self.config.reload_from_pem(certificate, key).await?;
        self.use_key(fingerprint);
        *files.seen.lock().expect("not poisoned") = now;
        Ok(true)
    }

    /// Takes a restored or renewed certificate for the connections to come.
    pub async fn reload(&self, identity: &Identity) -> io::Result<()> {
        self.config
            .reload_from_der(vec![identity.certificate.clone()], identity.key.clone())
            .await?;
        *self.fingerprint.write().expect("not poisoned") = Some(identity.fingerprint());
        self.use_key(identity.fingerprint());
        Ok(())
    }

    fn use_key(&self, fingerprint: String) {
        let mut keys = self.keys.write().expect("not poisoned");
        if keys.0 != fingerprint {
            let before = std::mem::replace(&mut keys.0, fingerprint);
            keys.1 = Some((before, Instant::now()));
        }
    }

    /// Whether this is the fingerprint of the key that connections see, or saw until a moment ago:
    /// somebody may be logging in just now.
    pub fn shows(&self, fingerprint: &str) -> bool {
        let keys = self.keys.read().expect("not poisoned");
        keys.0 == fingerprint
            || keys.1.as_ref().is_some_and(|(before, replaced)| {
                before == fingerprint && replaced.elapsed() < 2 * HANDSHAKE
            })
    }

    pub fn fingerprint(&self) -> Option<String> {
        self.fingerprint.read().expect("not poisoned").clone()
    }
}

/// Whether a request came over an encrypted connection, as far as this server can tell.
#[derive(Clone, Copy, Debug)]
pub struct Encrypted(pub bool);

/// How long a client may take to say how it talks, and to finish the handshake.
const HANDSHAKE: std::time::Duration = std::time::Duration::from_secs(10);

/// Takes TLS and plain connections on the same port, telling them apart by the first byte,
/// so that clients from before 0.1.6 still learn that they need an update. Without a
/// certificate (`--no-tls`, behind a proxy that encrypts) every connection counts as encrypted.
#[derive(Clone)]
pub struct Acceptor {
    tls: Option<Arc<Tls>>,
    open: Arc<Mutex<HashMap<String, usize>>>,
    /// May have all connections there are, as those of everybody come from them.
    proxies: Arc<[IpAddr]>,
}

/// Most connections at once, of everybody together. Each takes memory and a file handle, also
/// before anybody has logged in. Far more than a full server and its web interface need.
const MAX_OPEN: usize = 8192;

impl Acceptor {
    pub fn new(tls: Option<Arc<Tls>>, proxies: Vec<IpAddr>) -> Self {
        Self { tls, open: Arc::default(), proxies: proxies.into() }
    }

    /// Counts one more connection until the result is dropped, unless there are too many. One
    /// address gets three quarters of them at most, so that nobody can keep everybody out.
    fn open(&self, ip: IpAddr, most: usize) -> Option<Open> {
        let ip = ip.to_canonical();
        let mut open = self.open.lock().expect("not poisoned");
        let all: usize = open.values().sum();
        let key = ip_key(ip);
        let own = open.get(&key).copied().unwrap_or_default();
        let share = if self.proxies.contains(&ip) { most } else { most / 4 * 3 };
        if all >= most || own >= share {
            return None;
        }
        *open.entry(key.clone()).or_default() += 1;
        Some(Open { all: self.open.clone(), key })
    }
}

/// A connection that counts.
struct Open {
    all: Arc<Mutex<HashMap<String, usize>>>,
    key: String,
}

impl Drop for Open {
    fn drop(&mut self) {
        let mut all = self.all.lock().expect("not poisoned");
        if let Some(count) = all.get_mut(&self.key) {
            *count -= 1;
            if *count == 0 {
                all.remove(&self.key);
            }
        }
    }
}

impl<S: Send + 'static> Accept<TcpStream, S> for Acceptor {
    type Stream = Either<TlsStream<TcpStream>, TcpStream>;
    type Service = Marked<S>;
    type Future = Pin<Box<dyn Future<Output = io::Result<(Self::Stream, Self::Service)>> + Send>>;

    fn accept(&self, stream: TcpStream, service: S) -> Self::Future {
        // Messages are small, and somebody waits for each: otherwise one is held back until the client
        // has confirmed the one before, which may take a fifth of a second.
        let _ = stream.set_nodelay(true);
        let config = self.tls.as_ref().map(|tls| tls.config.get_inner());
        let open = stream.peer_addr().map(|peer| self.open(peer.ip(), MAX_OPEN));
        Box::pin(async move {
            let Some(open) = open? else {
                return Err(io::Error::other("too many connections"));
            };
            let marked = |encrypted| Marked { inner: service, encrypted, _open: Arc::new(open) };
            let Some(config) = config else {
                return Ok((Either::Right(stream), marked(true)));
            };
            let mut first = [0u8; 1];
            let peeked = tokio::time::timeout(HANDSHAKE, stream.peek(&mut first))
                .await
                .map_err(|_| io::Error::from(io::ErrorKind::TimedOut))??;
            // 22 starts every TLS handshake; HTTP starts with a letter.
            if peeked == 0 || first[0] != 22 {
                return Ok((Either::Right(stream), marked(false)));
            }
            let stream = tokio::time::timeout(HANDSHAKE, TlsAcceptor::from(config).accept(stream))
                .await
                .map_err(|_| io::Error::from(io::ErrorKind::TimedOut))??;
            Ok((Either::Left(stream), marked(true)))
        })
    }
}

/// Adds [`Encrypted`] to every request of a connection.
#[derive(Clone)]
pub struct Marked<S> {
    inner: S,
    encrypted: bool,
    _open: Arc<Open>,
}

impl<S: Service<Request<B>>, B> Service<Request<B>> for Marked<S> {
    type Response = S::Response;
    type Error = S::Error;
    type Future = S::Future;

    fn poll_ready(&mut self, cx: &mut Context<'_>) -> Poll<Result<(), Self::Error>> {
        self.inner.poll_ready(cx)
    }

    fn call(&mut self, mut request: Request<B>) -> Self::Future {
        request.extensions_mut().insert(Encrypted(self.encrypted));
        self.inner.call(request)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use rcgen::PublicKeyData;

    #[test]
    fn nobody_takes_all_connections() {
        let ip = |text: &str| text.parse::<IpAddr>().unwrap();
        let acceptor = Acceptor::new(None, vec![ip("10.0.0.1")]);
        let mut greedy: Vec<_> = std::iter::from_fn(|| acceptor.open(ip("192.0.2.1"), 8)).collect();
        assert_eq!(greedy.len(), 6);
        let other = acceptor.open(ip("192.0.2.2"), 8).expect("room for others");
        assert!(acceptor.open(ip("192.0.2.1"), 8).is_none());
        greedy.pop();
        assert!(acceptor.open(ip("192.0.2.1"), 8).is_some(), "it has closed one");
        drop((greedy, other));
        assert!(acceptor.open.lock().unwrap().is_empty());
        let behind: Vec<_> = std::iter::from_fn(|| acceptor.open(ip("10.0.0.1"), 8)).collect();
        assert_eq!(behind.len(), 8, "everybody comes from the proxy");
        assert!(acceptor.open(ip("192.0.2.1"), 8).is_none());
    }

    #[test]
    fn renewals_keep_the_key() {
        let first = Identity::make(None).unwrap();
        assert!(!first.due());
        assert_eq!(first.fingerprint().len(), 43);
        // The key as in the certificate, which is the key of the pair.
        let pair = KeyPair::try_from(first.key.as_slice()).unwrap();
        let spki = public_key_in(&first.certificate).unwrap();
        assert!(spki.ends_with(pair.der_bytes()), "the public key is at the end of its info");
        let renewed = Identity::make(Some(&first.key)).unwrap();
        assert_eq!(renewed.fingerprint(), first.fingerprint());
        assert_ne!(Identity::make(None).unwrap().fingerprint(), first.fingerprint());

        let settings: BTreeMap<String, String> =
            first.to_settings().into_iter().map(|(k, v)| (k.to_owned(), v)).collect();
        let read = Identity::from_settings(&settings).unwrap();
        assert_eq!(read.certificate, first.certificate);
        assert_eq!(read.fingerprint(), first.fingerprint());
        let mut broken = settings.clone();
        broken.insert(KEY.to_owned(), "nonsense".to_owned());
        assert!(Identity::from_settings(&broken).is_none());

        let old = Identity { until: 0, ..first };
        assert!(old.due());
    }
}

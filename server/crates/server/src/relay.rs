//! STUN and TURN on one UDP port, for clients that send each other files. STUN tells them their
//! public address, so that they can connect directly. If that fails, TURN relays their packets,
//! which stay encrypted between the two clients: the server cannot read them and keeps nothing.

use std::collections::HashMap;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr};
use std::ops::RangeInclusive;
use std::sync::atomic::{AtomicU16, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use async_trait::async_trait;
use aws_lc_rs::hmac;
use base64::Engine;
use openspeak_protocol::{AccountId, IceServer, SessionId};
use tokio::net::UdpSocket;
use tokio::sync::mpsc;
use turn::allocation::AllocationInfo;
use turn::auth::{AuthHandler, generate_auth_key_algorithm};
use turn::relay::RelayAddressGenerator;
use turn::server::Server;
use turn::server::config::{ConnConfig, ServerConfig};
use webrtc_util::Conn;

use crate::access::{Rate, ip_key};
use crate::hub::allow;

type Result<T> = std::result::Result<T, turn::Error>;

/// How long credentials for the relay are valid. A transfer that takes longer loses the relay,
/// but not a direct connection.
const CREDENTIALS_LIFETIME: Duration = Duration::from_secs(6 * 60 * 60);

/// The same credentials are handed out again while they are valid for at least this long.
const CREDENTIALS_SPARE: Duration = Duration::from_secs(5 * 60 * 60);
/// Relays of one person at a time. Clients send and receive up to 10 files each at once, and
/// each needs one; the rest is for those that are tried again. There are only 100 for everybody.
const MAX_RELAYS: usize = 24;
/// How often it is looked up which relays there really are.
const CHECK_INTERVAL: Duration = Duration::from_secs(60);
/// Relays of somebody who has left end after this long. Clients whose line broke are back within
/// a minute and keep their transfers until then; those who leave on purpose end them at once.
const AFTER_LEAVING: Duration = Duration::from_secs(10 * 60);

/// Whom a relay belongs to.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Holder {
    Account(AccountId),
    /// Without a database there are no accounts.
    Session(SessionId),
}

pub struct Relay {
    server: Arc<Server>,
    credentials: Arc<Credentials>,
    address: SocketAddr,
    relaying: bool,
    relayed: Arc<AtomicU64>,
}

impl Relay {
    /// Answers STUN on `socket`, which clients reach at `advertised`. Relays only with `ports`,
    /// on the IP address of `socket`.
    pub async fn start(
        socket: UdpSocket,
        advertised: SocketAddr,
        ports: Option<RangeInclusive<u16>>,
    ) -> anyhow::Result<Self> {
        let credentials = Arc::new(Credentials::new(ports.as_ref().map_or(0, |p| p.len()))?);
        let (closed, closing) = mpsc::channel(64);
        let relaying = ports.is_some();
        let relayed = Arc::new(AtomicU64::new(0));
        let generator = Ports {
            relayed: relayed.clone(),
            bind: socket.local_addr()?.ip(),
            advertised: advertised.ip(),
            next: AtomicU16::new(0),
            ports,
        };
        let server = Server::new(ServerConfig {
            conn_configs: vec![ConnConfig {
                conn: Arc::new(Steady::new(socket, credentials.clone())),
                relay_addr_generator: Box::new(generator),
            }],
            realm: "openspeak".into(),
            auth_handler: credentials.clone(),
            channel_bind_timeout: Duration::ZERO,
            alloc_close_notify: Some(closed),
        })
        .await?;
        let server = Arc::new(server);
        tokio::spawn(watch(Arc::downgrade(&server), credentials.clone(), closing));
        Ok(Self { server, credentials, address: advertised, relaying, relayed })
    }

    /// Bytes sent on by the relay since the start, of encrypted files.
    pub fn relayed_bytes(&self) -> u64 {
        self.relayed.load(Ordering::Relaxed)
    }

    /// What a client needs to connect to another one, with credentials for the relay.
    pub fn ice(&self, holder: Holder) -> Vec<IceServer> {
        let credentials = self.relaying.then(|| self.credentials.issue(holder));
        let (username, credential) = credentials.unzip();
        vec![IceServer { address: self.address.to_string(), username, credential }]
    }

    /// Somebody has left: no new relays, but those there are go on for [`AFTER_LEAVING`], as
    /// clients keep their transfers while they connect again.
    pub fn ended(&self, holder: Holder) {
        if let Some(held) = self.credentials.lock().get_mut(&holder) {
            held.ended.get_or_insert_with(Instant::now);
        }
    }

    /// Somebody is here, maybe again.
    pub fn returned(&self, holder: Holder) {
        if let Some(held) = self.credentials.lock().get_mut(&holder) {
            held.ended = None;
        }
    }

    /// Ends the relays of somebody who was thrown out.
    pub fn revoke(&self, holder: Holder) {
        let Some(held) = self.credentials.lock().remove(&holder) else { return };
        let server = self.server.clone();
        tokio::spawn(async move {
            for (username, _) in held.usernames {
                let _ = server.delete_allocations_by_username(username).await;
            }
        });
    }
}

/// Who may use the relay, and with how many relays.
struct Credentials {
    key: hmac::Key,
    holders: Mutex<HashMap<Holder, Held>>,
    /// Relays there can be at a time.
    most: usize,
}

#[derive(Default)]
struct Held {
    /// With the time until when they are valid, in seconds since 1970. The newest one last.
    usernames: Vec<(String, u64)>,
    /// Addresses that have a relay, or asked for one at that time.
    sources: HashMap<SocketAddr, Instant>,
    /// Since when they are gone, if they are.
    ended: Option<Instant>,
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs()
}

impl Credentials {
    fn new(most: usize) -> anyhow::Result<Self> {
        let mut secret = [0; 32];
        getrandom::fill(&mut secret)?;
        let key = hmac::Key::new(hmac::HMAC_SHA256, &secret);
        Ok(Self { key, holders: Mutex::default(), most })
    }

    fn lock(&self) -> MutexGuard<'_, HashMap<Holder, Held>> {
        self.holders.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn password(&self, username: &str) -> String {
        let tag = hmac::sign(&self.key, username.as_bytes());
        base64::engine::general_purpose::STANDARD.encode(tag)
    }

    fn issue(&self, holder: Holder) -> (String, String) {
        let mut holders = self.lock();
        let held = holders.entry(holder).or_default();
        held.ended = None;
        let now = now();
        held.usernames.retain(|(_, until)| *until > now);
        let username = match held.usernames.last() {
            Some((name, until)) if *until > now + CREDENTIALS_SPARE.as_secs() => name.clone(),
            _ => {
                // Random, as the name alone already counts as a try, before the password is
                // checked.
                let mut random = [0; 16];
                getrandom::fill(&mut random).expect("the system has random numbers");
                let name: String = random.iter().map(|b| format!("{b:02x}")).collect();
                held.usernames.push((name.clone(), now + CREDENTIALS_LIFETIME.as_secs()));
                name
            }
        };
        let password = self.password(&username);
        (username, password)
    }

    /// Whether `source` may have a relay, which then counts.
    fn allow(&self, username: &str, source: SocketAddr) -> bool {
        let now = now();
        let mut holders = self.lock();
        let crowded = self.crowded(&holders, source.ip());
        let held = holders
            .values_mut()
            .find(|h| h.usernames.iter().any(|(name, until)| name == username && *until > now));
        let Some(held) = held else { return false };
        let known = held.sources.contains_key(&source);
        if !known && (held.ended.is_some() || held.sources.len() >= MAX_RELAYS || crowded) {
            return false;
        }
        held.sources.insert(source, Instant::now());
        true
    }

    /// Whether only the last quarter of the relays is left and this address already has many, so
    /// that one computer with several profiles cannot take them all. Not a limit for every
    /// address, as for the places on the server. This computer is not limited.
    fn crowded(&self, holders: &HashMap<Holder, Held>, ip: IpAddr) -> bool {
        let used: usize = holders.values().map(|h| h.sources.len()).sum();
        if used < self.most - self.most / 4 || ip.to_canonical().is_loopback() {
            return false;
        }
        let address = ip_key(ip);
        let sources = holders.values().flat_map(|h| h.sources.keys());
        sources.filter(|s| ip_key(s.ip()) == address).count() >= MAX_RELAYS.min(self.most / 4)
    }

    /// Whether there is a relay for this address and port, or about to be.
    fn relays(&self, source: SocketAddr) -> bool {
        self.lock().values().any(|h| h.sources.contains_key(&source))
    }

    fn closed(&self, relay: &AllocationInfo) {
        for held in self.lock().values_mut() {
            if held.usernames.iter().any(|(name, _)| *name == relay.username) {
                held.sources.remove(&relay.five_tuple.src_addr);
            }
        }
    }

    /// Forgets addresses that did not get a relay, and people who have none and are gone, or have
    /// been gone for long. Returns the names of relays that belong to nobody any more.
    fn compare(&self, relays: &[(String, SocketAddr)], at: Instant) -> Vec<String> {
        let now = now();
        let mut holders = self.lock();
        for held in holders.values_mut() {
            held.sources.retain(|source, since| {
                at.saturating_duration_since(*since) < CHECK_INTERVAL
                    || relays.iter().any(|(_, s)| s == source)
            });
            held.usernames.retain(|(name, until)| {
                // Running transfers may outlive the time in which new ones can start.
                *until > now || relays.iter().any(|(used, _)| used == name)
            });
        }
        holders.retain(|holder, h| {
            // Without a database nobody can be told to be back, so those relays go on.
            let long_gone = matches!(holder, Holder::Account(_))
                && h.ended
                    .is_some_and(|since| at.saturating_duration_since(since) >= AFTER_LEAVING);
            !long_gone && (!h.sources.is_empty() || h.ended.is_none() && !h.usernames.is_empty())
        });
        let known =
            |name: &String| holders.values().any(|h| h.usernames.iter().any(|(n, _)| n == name));
        relays.iter().map(|(name, _)| name).filter(|name| !known(name)).cloned().collect()
    }
}

impl AuthHandler for Credentials {
    fn password_algorithms(&self) -> Vec<u16> {
        vec![2, 1]
    }

    fn auth_handle_algorithm(
        &self,
        username: &str,
        realm: &str,
        source: SocketAddr,
        algorithm: u16,
    ) -> Result<Vec<u8>> {
        if !self.allow(username, source) {
            return Err(turn::Error::Other("no relay for this user".into()));
        }
        generate_auth_key_algorithm(username, realm, &self.password(username), algorithm)
    }

    fn auth_handle(&self, username: &str, realm: &str, source: SocketAddr) -> Result<Vec<u8>> {
        self.auth_handle_algorithm(username, realm, source, 1)
    }
}

/// Keeps the count of everybody's relays right until the server ends.
async fn watch(
    server: std::sync::Weak<Server>,
    credentials: Arc<Credentials>,
    mut closing: mpsc::Receiver<AllocationInfo>,
) {
    let mut every = tokio::time::interval(CHECK_INTERVAL);
    loop {
        tokio::select! {
            relay = closing.recv() => match relay {
                Some(relay) => credentials.closed(&relay),
                None => return,
            },
            _ = every.tick() => {
                // On its own, as closing relays waits for this loop to hear of it.
                let (server, credentials) = (server.clone(), credentials.clone());
                tokio::spawn(async move {
                    let Some(server) = server.upgrade() else { return };
                    let Ok(relays) = server.get_allocations_info(None).await else { return };
                    let relays: Vec<_> =
                        relays.into_values().map(|r| (r.username, r.five_tuple.src_addr)).collect();
                    for username in credentials.compare(&relays, Instant::now()) {
                        let _ = server.delete_allocations_by_username(username).await;
                    }
                });
            }
        }
    }
}

/// Opens a relay on one of `ports`, and none if they are missing.
struct Ports {
    bind: IpAddr,
    advertised: IpAddr,
    next: AtomicU16,
    ports: Option<RangeInclusive<u16>>,
    relayed: Arc<AtomicU64>,
}

#[async_trait]
impl RelayAddressGenerator for Ports {
    fn validate(&self) -> Result<()> {
        Ok(())
    }

    fn supports_family(&self, use_ipv4: bool) -> bool {
        self.advertised.is_ipv4() == use_ipv4
    }

    async fn allocate_conn(
        &self,
        use_ipv4: bool,
        _requested_port: u16,
    ) -> Result<(Arc<dyn Conn + Send + Sync>, SocketAddr)> {
        let Some(ports) = self.ports.clone().filter(|_| self.supports_family(use_ipv4)) else {
            return Err(turn::Error::Other("this server does not relay".into()));
        };
        let count = ports.end() - ports.start() + 1;
        // Round robin, so that a port that has just been closed is not used again at once.
        for _ in 0..count {
            let port = ports.start() + self.next.fetch_add(1, Ordering::Relaxed) % count;
            if let Ok(socket) = UdpSocket::bind((self.bind, port)).await {
                let conn = Filtered {
                    socket,
                    advertised: self.advertised,
                    local: reachable(self.bind),
                    ports,
                    relayed: self.relayed.clone(),
                };
                return Ok((Arc::new(conn), SocketAddr::new(self.advertised, port)));
            }
        }
        Err(turn::Error::Other("all relay ports are in use".into()))
    }
}

/// Requests per address on the port for files, about 10 a second in the long run. Every one that
/// comes without a login leaves something behind in `turn` for an hour, and gets an answer larger
/// than itself, wherever it claims to come from. Enough for many transfers behind one router; what
/// a relay passes on is no request.
const REQUEST_RATE: Rate = Rate { count: 1000, seconds: 100 };
/// And of all addresses together, as somebody may have, or make up, any number of them: `turn`
/// looks through all that is left behind for the next request, on the same task that relays files.
/// Those who have a relay do not count, so that running transfers go on.
const ALL_REQUESTS: Rate = Rate { count: 3000, seconds: 100 };
/// The log says at most this often that those are used up.
const WARN_EVERY: Duration = Duration::from_secs(60);

/// Whether a datagram asks for something: a STUN message (RFC 8489, 5) of the class "request".
fn request(datagram: &[u8]) -> bool {
    matches!(datagram, [a, b, ..] if a & 0xC0 == 0 && a & 0x01 == 0 && b & 0x10 == 0)
}

/// Waits for the next datagram, past errors: `turn` would stop reading for good at the first one.
/// Windows reports some for a single datagram, such as one sent before that nobody took, or one
/// that is larger than `buf`.
async fn receive(socket: &UdpSocket, buf: &mut [u8]) -> (usize, SocketAddr) {
    let mut errors = 0;
    loop {
        match socket.recv_from(buf).await {
            Ok(received) => return received,
            Err(_) if errors < 100 => errors += 1,
            Err(e) => {
                tracing::warn!("reading from the port for files keeps failing: {e}");
                tokio::time::sleep(Duration::from_secs(1)).await;
            }
        }
    }
}

/// The port clients talk to, which goes on after errors.
struct Steady {
    socket: UdpSocket,
    /// When the requests of each address are paid off, see [`REQUEST_RATE`].
    paid: Mutex<HashMap<String, Instant>>,
    /// The same for all together, see [`ALL_REQUESTS`].
    all_paid: Mutex<Instant>,
    warned: Mutex<Option<Instant>>,
    credentials: Arc<Credentials>,
}

impl Steady {
    fn new(socket: UdpSocket, credentials: Arc<Credentials>) -> Self {
        let all_paid = Mutex::new(Instant::now());
        Self { socket, paid: Mutex::default(), all_paid, warned: Mutex::default(), credentials }
    }

    fn allow(&self, source: SocketAddr) -> bool {
        let mut paid = self.paid.lock().unwrap_or_else(PoisonError::into_inner);
        let now = Instant::now();
        // Not every time, as the source of a datagram may be made up and there may be many.
        if paid.len() >= 4096 && !paid.contains_key(&ip_key(source.ip())) {
            paid.retain(|_, until| *until > now);
            if paid.len() >= 65536 {
                return false;
            }
        }
        // Only what is answered counts, so one address cannot use up what is for all.
        let mut until = paid.get(&ip_key(source.ip())).copied().unwrap_or(now);
        let allowed = allow(&mut until, REQUEST_RATE)
            && (self.credentials.relays(source) || self.allow_all());
        if allowed {
            paid.insert(ip_key(source.ip()), until);
        }
        allowed
    }

    fn allow_all(&self) -> bool {
        if allow(&mut self.all_paid.lock().unwrap_or_else(PoisonError::into_inner), ALL_REQUESTS) {
            return true;
        }
        let mut warned = self.warned.lock().unwrap_or_else(PoisonError::into_inner);
        if warned.is_none_or(|at| at.elapsed() >= WARN_EVERY) {
            *warned = Some(Instant::now());
            tracing::warn!("too many requests at the port for files, new transfers may fail");
        }
        false
    }

    async fn next(&self, buf: &mut [u8]) -> (usize, SocketAddr) {
        loop {
            let (length, source) = receive(&self.socket, buf).await;
            if !request(&buf[..length]) || self.allow(source) {
                return (length, source);
            }
        }
    }
}

#[async_trait]
impl Conn for Steady {
    async fn connect(&self, addr: SocketAddr) -> webrtc_util::Result<()> {
        Conn::connect(&self.socket, addr).await
    }
    async fn recv(&self, buf: &mut [u8]) -> webrtc_util::Result<usize> {
        Ok(self.next(buf).await.0)
    }
    async fn recv_from(&self, buf: &mut [u8]) -> webrtc_util::Result<(usize, SocketAddr)> {
        Ok(self.next(buf).await)
    }
    async fn send(&self, buf: &[u8]) -> webrtc_util::Result<usize> {
        Conn::send(&self.socket, buf).await
    }
    async fn send_to(&self, buf: &[u8], target: SocketAddr) -> webrtc_util::Result<usize> {
        Conn::send_to(&self.socket, buf, target).await
    }
    fn local_addr(&self) -> webrtc_util::Result<SocketAddr> {
        Conn::local_addr(&self.socket)
    }
    fn remote_addr(&self) -> Option<SocketAddr> {
        Conn::remote_addr(&self.socket)
    }
    async fn close(&self) -> webrtc_util::Result<()> {
        Conn::close(&self.socket).await
    }
    fn as_any(&self) -> &(dyn std::any::Any + Send + Sync) {
        self
    }
}

/// Relays only to other relays of this server: both sides of a transfer get one, so that is
/// enough. Otherwise anyone logged in could reach whatever listens on the server itself or in
/// its network, or send to the internet in its name.
///
/// Such packets stay on this machine. By the advertised address they would come back through a
/// router or Docker, if at all, and then seem to come from there.
struct Filtered {
    socket: UdpSocket,
    /// Where relays are as clients know them, and as they reach each other here.
    advertised: IpAddr,
    local: IpAddr,
    ports: RangeInclusive<u16>,
    relayed: Arc<AtomicU64>,
}

impl Filtered {
    /// Where to send what is meant for `target`, if that is a relay.
    fn inside(&self, target: SocketAddr) -> Option<SocketAddr> {
        let relay = target.ip().to_canonical() == self.advertised.to_canonical()
            && self.ports.contains(&target.port());
        relay.then(|| SocketAddr::new(self.local, target.port()))
    }

    /// The relay a packet came from, as clients know it.
    fn outside(&self, source: SocketAddr) -> Option<SocketAddr> {
        let relay = source.ip().to_canonical() == self.local.to_canonical()
            && self.ports.contains(&source.port());
        relay.then(|| SocketAddr::new(self.advertised, source.port()))
    }
}

/// How sockets bound to `bind` reach each other.
fn reachable(bind: IpAddr) -> IpAddr {
    match bind {
        IpAddr::V4(ip) if ip.is_unspecified() => Ipv4Addr::LOCALHOST.into(),
        IpAddr::V6(ip) if ip.is_unspecified() => Ipv6Addr::LOCALHOST.into(),
        ip => ip,
    }
}

#[async_trait]
impl Conn for Filtered {
    /// The TURN server only uses `recv_from` and `send_to`, as a relay has many peers.
    async fn connect(&self, _addr: SocketAddr) -> webrtc_util::Result<()> {
        Err(webrtc_util::Error::Other("relays are not connected".into()))
    }
    async fn recv(&self, buf: &mut [u8]) -> webrtc_util::Result<usize> {
        Ok(self.recv_from(buf).await?.0)
    }
    async fn recv_from(&self, buf: &mut [u8]) -> webrtc_util::Result<(usize, SocketAddr)> {
        loop {
            let (size, source) = receive(&self.socket, buf).await;
            if let Some(source) = self.outside(source) {
                return Ok((size, source));
            }
        }
    }
    async fn send(&self, _buf: &[u8]) -> webrtc_util::Result<usize> {
        Err(webrtc_util::Error::Other("relays are not connected".into()))
    }
    async fn send_to(&self, buf: &[u8], target: SocketAddr) -> webrtc_util::Result<usize> {
        let Some(target) = self.inside(target) else {
            // Dropped like any lost packet.
            return Ok(buf.len());
        };
        self.relayed.fetch_add(buf.len() as u64, Ordering::Relaxed);
        Conn::send_to(&self.socket, buf, target).await
    }
    fn local_addr(&self) -> webrtc_util::Result<SocketAddr> {
        Conn::local_addr(&self.socket)
    }
    fn remote_addr(&self) -> Option<SocketAddr> {
        Conn::remote_addr(&self.socket)
    }
    async fn close(&self) -> webrtc_util::Result<()> {
        Conn::close(&self.socket).await
    }
    fn as_any(&self) -> &(dyn std::any::Any + Send + Sync) {
        self
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ports(advertised: &str) -> Ports {
        Ports {
            bind: Ipv4Addr::UNSPECIFIED.into(),
            advertised: advertised.parse().unwrap(),
            next: AtomicU16::new(0),
            ports: Some(39880..=39889),
            relayed: Arc::default(),
        }
    }

    fn source(port: u16) -> SocketAddr {
        SocketAddr::new(Ipv4Addr::LOCALHOST.into(), port)
    }

    #[tokio::test]
    async fn requests_are_limited() {
        let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
        let credentials = Arc::new(Credentials::new(100).unwrap());
        let steady = Steady::new(socket, credentials.clone());
        assert!((0..1000).all(|port| steady.allow(source(port))));
        assert!(!steady.allow(source(1)), "all ports of an address count together");
        assert!(steady.allow("192.0.2.1:1".parse().unwrap()));

        // All together as well, but whoever has a relay keeps it.
        let (anna, _) = credentials.issue(Holder::Account(1));
        let relay = "192.0.2.1:2".parse().unwrap();
        assert!(credentials.allow(&anna, relay));
        let from = |i: u16| SocketAddr::new(Ipv4Addr::from(0xc633_6400 + u32::from(i)).into(), 1);
        let answered = (0..5000).filter(|i| steady.allow(from(*i))).count();
        assert!((1999..2200).contains(&answered), "{answered}");
        assert!((0..500).all(|_| steady.allow(relay)));

        // Binding, allocate and channel bind; then an answer, an indication and relayed data.
        assert!(request(&[0x00, 0x01]) && request(&[0x00, 0x03]) && request(&[0x00, 0x09]));
        assert!(!request(&[0x01, 0x01]) && !request(&[0x00, 0x16]) && !request(&[0x40, 0x00]));
        assert!(!request(&[]));
    }

    #[test]
    fn nobody_takes_all_relays() {
        let credentials = Credentials::new(100).unwrap();
        let (anna, _) = credentials.issue(Holder::Account(1));
        let (ben, _) = credentials.issue(Holder::Account(2));
        let most = MAX_RELAYS as u16;
        for port in 0..most {
            assert!(credentials.allow(&anna, source(port)));
        }
        assert!(!credentials.allow(&anna, source(most)));
        // More credentials are no way around it, nor is connecting again.
        assert_eq!(credentials.issue(Holder::Account(1)).0, anna);
        // One that is there may go on, and others are not affected.
        assert!(credentials.allow(&anna, source(0)));
        assert!(credentials.allow(&ben, source(most)));
        assert!(!credentials.allow("made up", source(1)));

        // Nothing new after leaving, until they are back.
        credentials.lock().get_mut(&Holder::Account(2)).unwrap().ended = Some(Instant::now());
        assert!(!credentials.allow(&ben, source(1)));
        assert!(credentials.allow(&ben, source(most)));
        credentials.issue(Holder::Account(2));
        assert!(credentials.allow(&ben, source(1)));

        // Relays of somebody unknown are to be closed.
        let relays = [(ben, source(most)), ("gone".to_owned(), source(5))];
        assert_eq!(credentials.compare(&relays, Instant::now()), ["gone"]);
    }

    #[test]
    fn one_address_does_not_take_the_last_relays() {
        let credentials = Credentials::new(100).unwrap();
        let from = |address: &str, port| SocketAddr::new(address.parse().unwrap(), port);
        // Several profiles on one computer, or a party behind one router.
        let same = |port: u16| {
            let (name, _) = credentials.issue(Holder::Account(u32::from(port / 20)));
            credentials.allow(&name, from("192.0.2.1", port))
        };
        let given = (0..200).filter(|port| same(*port)).count();
        assert_eq!(given, 75);
        // The rest is for others, and those who have a relay keep it.
        let (other, _) = credentials.issue(Holder::Account(100));
        assert!(credentials.allow(&other, from("192.0.2.2", 1)));
        assert!(same(0));

        // With few relays as well.
        let credentials = Credentials::new(8).unwrap();
        let (anna, _) = credentials.issue(Holder::Account(1));
        let given = (0..8).filter(|p| credentials.allow(&anna, from("2001:db8::1", *p))).count();
        assert_eq!(given, 6);
        assert!(!credentials.allow(&anna, from("2001:db8::2", 9)), "the same network");
        assert!(credentials.allow(&anna, from("2001:db8:1::1", 9)));
    }

    #[test]
    fn relays_end_some_time_after_their_owner_has_left() {
        let credentials = Credentials::new(100).unwrap();
        let account = Holder::Account(1);
        let (anna, _) = credentials.issue(account);
        assert!(credentials.allow(&anna, source(1)));
        let relays = [(anna.clone(), source(1))];
        let left = Instant::now();
        let leave = |holder| credentials.lock().get_mut(&holder).unwrap().ended = Some(left);
        leave(account);
        // Long enough to connect again.
        let soon = left + AFTER_LEAVING - Duration::from_secs(1);
        assert!(credentials.compare(&relays, soon).is_empty());
        assert_eq!(credentials.compare(&relays, left + AFTER_LEAVING), [anna]);

        // Without accounts nobody can come back as the same person.
        let session = Holder::Session(1);
        let (guest, _) = credentials.issue(session);
        assert!(credentials.allow(&guest, source(2)));
        leave(session);
        assert!(credentials.compare(&[(guest, source(2))], left + AFTER_LEAVING).is_empty());
    }

    #[tokio::test]
    async fn whoever_is_thrown_out_loses_the_relay() {
        let socket = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        let address = socket.local_addr().unwrap();
        let relay = Relay::start(socket, address, Some(39890..=39899)).await.unwrap();
        let holder = Holder::Account(1);
        let allocate = async |relay: &Relay| {
            let ice = relay.ice(holder).remove(0);
            let client = turn::client::Client::new(turn::client::ClientConfig {
                stun_serv_addr: String::new(),
                turn_serv_addr: ice.address,
                username: ice.username.unwrap(),
                password: ice.credential.unwrap(),
                realm: String::new(),
                software: String::new(),
                rto_in_ms: 0,
                conn: Arc::new(UdpSocket::bind("127.0.0.1:0").await.unwrap()),
                vnet: None,
            })
            .await
            .unwrap();
            client.listen().await.unwrap();
            let allocated = client.allocate().await;
            (client, allocated.is_ok())
        };
        let count = async || relay.server.get_allocations_info(None).await.unwrap().len();
        let (client, ok) = allocate(&relay).await;
        assert!(ok);
        assert_eq!(count().await, 1);

        // Leaving keeps it, being thrown out does not.
        relay.ended(holder);
        assert_eq!(count().await, 1);
        relay.returned(holder);
        assert!(relay.credentials.lock()[&holder].ended.is_none());
        relay.revoke(holder);
        let gone = async {
            while count().await > 0 {
                tokio::time::sleep(Duration::from_millis(20)).await;
            }
        };
        tokio::time::timeout(Duration::from_secs(5), gone).await.unwrap();
        drop(client);

        // Coming back works again.
        assert!(allocate(&relay).await.1);
    }

    #[tokio::test]
    async fn the_port_survives_what_windows_reports_as_errors() {
        let socket = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        let address = socket.local_addr().unwrap();
        let _relay = Relay::start(socket, address, None).await.unwrap();
        let mut request = vec![0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42];
        request.extend([7; 12]);
        // Gone before the answer comes, and a datagram larger than any of STUN.
        for _ in 0..20 {
            let gone = UdpSocket::bind("127.0.0.1:0").await.unwrap();
            gone.send_to(&request, address).await.unwrap();
        }
        let client = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        client.send_to(&[0; 9000], address).await.unwrap();
        tokio::time::sleep(Duration::from_millis(200)).await;
        client.send_to(&request, address).await.unwrap();
        let mut answer = [0; 512];
        let received = client.recv_from(&mut answer);
        tokio::time::timeout(Duration::from_secs(5), received).await.unwrap().unwrap();
        assert_eq!(answer[..2], [1, 1]);
    }

    #[tokio::test]
    async fn relays_reach_each_other_by_an_address_this_machine_does_not_have() {
        // As in a container, or behind a router.
        let ports = ports("203.0.113.7");
        let (a, a_addr) = ports.allocate_conn(true, 0).await.unwrap();
        let (b, b_addr) = ports.allocate_conn(true, 0).await.unwrap();
        assert_eq!(a_addr.ip(), ports.advertised);

        // Somebody who is no relay is not heard.
        let stranger = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        stranger.send_to(b"stranger", ("127.0.0.1", b_addr.port())).await.unwrap();

        a.send_to(b"file", b_addr).await.unwrap();
        let mut buf = [0; 32];
        let received = tokio::time::timeout(Duration::from_secs(5), b.recv_from(&mut buf));
        let (size, source) = received.await.unwrap().unwrap();
        assert_eq!((&buf[..size], source), (&b"file"[..], a_addr));
        assert_eq!(ports.relayed.load(Ordering::Relaxed), 4);
    }

    #[tokio::test]
    async fn only_relays_are_reached() {
        let filtered = Filtered {
            socket: UdpSocket::bind("127.0.0.1:0").await.unwrap(),
            advertised: "192.168.1.5".parse().unwrap(),
            local: Ipv4Addr::LOCALHOST.into(),
            ports: 9880..=9889,
            relayed: Arc::default(),
        };
        let relay = "192.168.1.5:9885".parse().unwrap();
        assert_eq!(filtered.inside(relay), Some("127.0.0.1:9885".parse().unwrap()));
        for target in [
            "192.168.1.5:22",
            "192.168.1.6:9885",
            "127.0.0.1:9885",
            "10.0.0.1:53",
            "169.254.169.254:80",
            "8.8.8.8:53",
            "8.8.8.8:9885",
            "[64:ff9b::808:808]:53",
            "[::ffff:127.0.0.1]:9885",
            "[2001:4860:4860::8888]:53",
        ] {
            assert_eq!(filtered.inside(target.parse().unwrap()), None, "{target}");
        }
    }
}

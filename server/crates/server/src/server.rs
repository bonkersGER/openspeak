//! Ties together who is connected ([`Hub`]) and what is stored ([`Store`]). Everything
//! users and administrators can do goes through here, whichever API they use.

use std::collections::HashMap;
use std::net::IpAddr;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant};

use openspeak_media::MediaHandle;
use openspeak_protocol::{AccountId, ChannelId, ErrorCode, ServerMessage, SessionId};
use sha2::{Digest, Sha256};
use subtle::ConstantTimeEq;
use tokio::sync::mpsc;
use tracing::{error, info, warn};

use crate::access::{Access, Rate, fingerprint, ip_key, ip_network};
use crate::guesses::{self, Guesses};
use crate::hub::{self, Hub, Places, allow, unwelcome};
use crate::icon_search::IconSearch;
use crate::metrics::{Counters, History};
use crate::network::Network;
use crate::password;
use crate::refusal::{DENIED, NO_DATABASE, NOT_FOUND, Refusal, refuse};
use crate::relay::Relay;
use crate::store::{Actor, Backup, Change, Store, allowed};
use crate::text::{clean_reason, name_key, plain_spaces, system_name, valid_name};
use crate::two_factor;

/// Failed logins per address and way in within the window.
const MAX_FAILURES: u32 = 10;
const FAILURE_WINDOW: Duration = Duration::from_secs(60);
/// How many times that, and as many logins and new profiles, a whole network of IPv6 may have.
/// Some customers get one, with thousands of the parts that count as an address.
pub(crate) const NETWORK_SHARE: u32 = 8;
/// Logins over the WebSocket per address: everybody sees each one come and go, so connecting
/// again and again would flood them. Enough for a crowd behind one router.
const LOGIN_RATE: Rate = Rate { count: 30, seconds: 60 };
/// New profiles per address, each of which is stored for good. A whole party may come for the
/// first time through one router.
const PROFILE_RATE: Rate = Rate { count: 100, seconds: 60 * 60 };
/// Wrong codes from an authenticator app per account, whatever addresses they come from, and
/// how long after the last one the account takes no more. Only who knows the password gets
/// this far, so nobody else can lock somebody out.
const MAX_WRONG_CODES: u32 = 5;
const CODE_LOCK: Duration = Duration::from_secs(15 * 60);
const TOKEN_LIFETIME: Duration = Duration::from_secs(12 * 60 * 60);
/// Keys start with this, so that they are recognized when they turn up somewhere.
const KEY_PREFIX: &str = "osbot_";

/// The ways in. Failed logins count for each on its own, so that whoever guesses at one of them
/// does not keep others at the same address from the rest.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Entrance {
    /// To the voice server with the server password.
    Guest,
    /// To the voice server with the password of an account.
    Account,
    /// To the web interface.
    Web,
    Bot,
    /// Into a channel with its password.
    Channel,
}

/// When the first failure within the window was and how many there are, by way in and address.
type Failures = HashMap<(Entrance, String), (Instant, u32)>;

/// How somebody logs in to the voice server.
pub enum Credentials<'a> {
    /// The Ed25519 key of a profile, which has proven to hold its private key, with the server
    /// password if there is one.
    Profile {
        public_key: &'a [u8],
        password: Option<&'a str>,
        /// It has also proven that it sees this server, and nobody in between.
        bound: bool,
    },
    /// The password of the account called like the nickname.
    Account(&'a str),
    Bot(&'a str),
}

/// A new key for a bot, and what to store of it. The key itself is shown only once.
pub fn new_bot_key() -> Result<(String, Vec<u8>), Refusal> {
    let mut bytes = [0; 32];
    getrandom::fill(&mut bytes).map_err(|e| {
        error!("no random numbers: {e}");
        refuse(ErrorCode::Unavailable, "cannot create a key right now")
    })?;
    let key =
        format!("{KEY_PREFIX}{}", bytes.iter().map(|b| format!("{b:02x}")).collect::<String>());
    let hash = key_hash(&key);
    Ok((key, hash))
}

/// What is stored of a bot's key.
pub fn key_hash(key: &str) -> Vec<u8> {
    Sha256::digest(key.as_bytes()).to_vec()
}

pub struct Config {
    pub name: String,
    /// Password for profiles.
    pub password: Option<String>,
    pub max_users: usize,
    /// How often one person may be connected at once, each time with another name. 0 for no limit.
    pub max_per_person: usize,
    /// How many may be connected from one address, besides accounts with a password and bots. 0
    /// for no limit of its own, as a whole party may come through one router.
    pub max_per_address: usize,
    /// Limit for every shared screen; 0 turns sharing off.
    pub max_screen_kbps: u32,
    /// Channels to use without a database. Must not be empty then.
    pub channels: Vec<String>,
    /// The one of `channels` for users who are away.
    pub afk_channel: Option<String>,
    pub store: Option<Store>,
    /// Reverse proxies whose `X-Forwarded-For` is believed.
    pub trusted_proxies: Vec<IpAddr>,
    /// Where the web interface and the API may be used from, besides this machine itself, but not
    /// what bots need of it. Empty for everywhere.
    pub admin_from: Vec<Network>,
    /// Without it, files cannot be sent.
    pub files: Option<FileRelay>,
    /// Without it, clients in the local network do not find the server by themselves.
    pub discovery: Option<crate::discovery::Discovery>,
    /// Lets Prometheus read `/metrics` from elsewhere. Without it, only from this machine, and not
    /// at all if a proxy may be on it.
    pub metrics_token: Option<String>,
    /// Whether channel managers may search for icons at services on the internet.
    pub icon_search: bool,
    /// How often the history for the web interface takes a sample; shorter only in tests.
    pub stats_interval: Duration,
    /// The certificate connections use; `None` when a proxy in front encrypts them.
    pub tls: Option<Arc<crate::tls::Tls>>,
    /// Names clients reach the server by with a certificate of an authority, wherever that is.
    pub public_hosts: Vec<String>,
    /// Refuses profiles that do not prove which server they see: clients from before 0.1.31, and
    /// browsers, which do not tell a page.
    pub refuse_old_logins: bool,
    /// Whether people may join in the browser. Can then still be turned off in the web interface.
    pub web_client: bool,
    /// Tells browsers to only use https. Only with a certificate that the server did not make.
    pub hsts: bool,
}

/// Where clients find their public address and, if `ports` are given, a relay, so that they can
/// send each other files.
pub struct FileRelay {
    pub socket: tokio::net::UdpSocket,
    /// Where clients reach `socket`. Relays are on the same IP address.
    pub advertised: std::net::SocketAddr,
    pub ports: Option<std::ops::RangeInclusive<u16>>,
}

pub struct Server {
    pub hub: Hub,
    /// Profiles derive their key for this server from it.
    server_id: String,
    pub trusted_proxies: Vec<IpAddr>,
    pub admin_from: Vec<Network>,
    pub started: Instant,
    pub metrics_token: Option<String>,
    pub tls: Option<Arc<crate::tls::Tls>>,
    public_hosts: Vec<String>,
    refuse_old_logins: bool,
    web_client: bool,
    pub counters: Counters,
    pub history: History,
    pub machine: crate::machine::Machine,
    /// Used until another one is set in the web interface.
    password: Option<String>,
    /// The hash of the server password and the SHA-256 of what fits it, once somebody knew it.
    /// Hashing is slow on purpose, too slow for everybody coming back at once after a restart.
    right_password: Mutex<Option<(String, [u8; 32])>>,
    store: Option<Store>,
    /// Held while the hub takes over a new state, so that an older one cannot win.
    updating: tokio::sync::Mutex<()>,
    failures: Mutex<Failures>,
    /// The wrong passwords for each account.
    guesses: Mutex<Guesses>,
    /// Whether the log says already that everybody comes from one address.
    one_address: AtomicBool,
    /// When the logins of each address are paid off, see [`LOGIN_RATE`].
    logins: Mutex<HashMap<String, Instant>>,
    /// The same for new profiles, see [`PROFILE_RATE`].
    new_profiles: Mutex<HashMap<String, Instant>>,
    /// Logins to the HTTP API. Gone after a restart.
    tokens: Mutex<HashMap<String, Token>>,
    /// The time step of the last code from an authenticator app each account used: a code
    /// somebody saw over a shoulder must not work a second time.
    used_codes: Mutex<HashMap<AccountId, u64>>,
    /// When the last wrong code for each account came, and how many, see [`MAX_WRONG_CODES`].
    wrong_codes: Mutex<HashMap<AccountId, (Instant, u32)>>,
    /// When each bot may write through the HTTP API again.
    bot_messages: Mutex<HashMap<AccountId, Instant>>,
    /// `None` if it is turned off.
    pub icon_search: Option<IconSearch>,
}

/// Somebody who knew the password of an account, and which of its passwords that was.
#[derive(Clone, Copy)]
pub struct LoggedIn {
    pub account: AccountId,
    password_version: i32,
}

#[derive(Clone, Copy)]
struct Token {
    issued: Instant,
    account: AccountId,
    password_version: i32,
}

impl Server {
    pub async fn start(config: Config, media: MediaHandle) -> anyhow::Result<Arc<Self>> {
        // Listening starts before loading, or a change in between would go unnoticed.
        let (access, changes) = match &config.store {
            Some(store) => {
                let changes = store.listen().await?;
                let mut access = store.load().await?;
                // From then on, it is changed in the web interface.
                // A name that would not do there stays the default for this run only.
                if access.server_name.is_none() && valid_name(&config.name) {
                    let change = Change::SetServerName { name: config.name.clone() };
                    access = store
                        .change(Actor::Console, &change)
                        .await
                        .map_err(|e| anyhow::anyhow!("cannot store the name of the server: {e:?}"))?
                        .1;
                }
                if access.max_users.is_none() {
                    let max_users = u32::try_from(config.max_users).unwrap_or(u32::MAX);
                    let change = Change::SetMaxUsers { max_users };
                    access = store
                        .change(Actor::Console, &change)
                        .await
                        .map_err(|e| anyhow::anyhow!("cannot store the number of users: {e:?}"))?
                        .1;
                }
                if access.max_screen_kbps.is_none() && config.max_screen_kbps > 0 {
                    let change =
                        Change::SetMaxScreenKbps { max_screen_kbps: config.max_screen_kbps };
                    access = store
                        .change(Actor::Console, &change)
                        .await
                        .map_err(|e| anyhow::anyhow!("cannot store the limit for screens: {e:?}"))?
                        .1;
                }
                (access, Some(changes))
            }
            None => (Access::open(&config.channels, config.afk_channel.as_deref()), None),
        };
        anyhow::ensure!(!access.channels.is_empty(), "at least one channel is needed");
        let relay = match config.files {
            Some(f) => Some(Relay::start(f.socket, f.advertised, f.ports).await?),
            None => None,
        };
        let places = Places {
            users: config.max_users,
            per_person: config.max_per_person,
            per_address: config.max_per_address,
        };
        let hub = Hub::new(config.name, places, config.max_screen_kbps, access, media, relay);
        let server = Arc::new(Self {
            hub,
            trusted_proxies: config.trusted_proxies,
            admin_from: config.admin_from,
            started: Instant::now(),
            metrics_token: config.metrics_token,
            tls: config.tls,
            public_hosts: config.public_hosts.iter().map(|h| h.trim().to_lowercase()).collect(),
            refuse_old_logins: config.refuse_old_logins,
            web_client: config.web_client && !config.refuse_old_logins,
            counters: Counters::default(),
            history: History::new(config.stats_interval),
            machine: crate::machine::Machine::new(),
            password: config.password,
            right_password: Mutex::default(),
            server_id: match &config.store {
                Some(store) => store.server_id().to_owned(),
                // Nothing is kept, so profiles need not be recognized after a restart.
                None => random_hex()?,
            },
            store: config.store,
            updating: tokio::sync::Mutex::default(),
            failures: Mutex::default(),
            guesses: Mutex::default(),
            one_address: AtomicBool::default(),
            logins: Mutex::default(),
            new_profiles: Mutex::default(),
            tokens: Mutex::default(),
            used_codes: Mutex::default(),
            wrong_codes: Mutex::default(),
            bot_messages: Mutex::default(),
            icon_search: config.icon_search.then(IconSearch::default),
        });
        if let Some(mut changes) = changes {
            let server = Arc::downgrade(&server);
            tokio::spawn(async move {
                loop {
                    // Reloads also after an error, when changes may have been missed.
                    if let Err(e) = changes.next().await {
                        warn!("waiting for the database: {e}");
                        tokio::time::sleep(Duration::from_secs(5)).await;
                    }
                    let Some(server) = server.upgrade() else { return };
                    server.reload().await;
                }
            });
        }
        Ok(server)
    }

    pub fn store(&self) -> Result<&Store, Refusal> {
        self.store.as_ref().ok_or(NO_DATABASE)
    }

    /// A picture in Base64, if a channel or group has the one with this hash now.
    pub async fn icon(&self, hash: &str) -> Option<String> {
        use base64::Engine;
        let png = self.icon_png(hash).await.ok()?;
        Some(base64::engine::general_purpose::STANDARD.encode(png))
    }

    pub async fn icon_png(&self, hash: &str) -> Result<Vec<u8>, Refusal> {
        if !self.hub.with_access(|access| access.uses_icon(hash)) {
            return Err(NOT_FOUND);
        }
        self.store()?.icon(hash).await?.ok_or(NOT_FOUND)
    }

    async fn reload(&self) {
        let Some(store) = &self.store else { return };
        let _updating = self.updating.lock().await;
        match store.load().await {
            Ok(access) => self.hub.set_access(access),
            Err(e) => return error!("cannot read the database: {e}"),
        }
        self.take_certificate(store).await;
    }

    /// Uses the certificate in the database from now on, if it has another key than so far: from
    /// a backup, or because `openspeak-server new-certificate-key` made one.
    async fn take_certificate(&self, store: &Store) {
        let Some(tls) = self.tls.as_ref().filter(|tls| tls.own) else { return };
        let identity = match store.tls_identity().await {
            Ok(identity) => identity,
            Err(e) => return warn!("cannot use the certificate in the database: {e:#}"),
        };
        let fingerprint = identity.fingerprint();
        if tls.fingerprint().as_ref() == Some(&fingerprint) {
            return;
        }
        match tls.reload(&identity).await {
            Ok(()) => info!("another certificate is used from now on, with the key {fingerprint}"),
            Err(e) => warn!("cannot use the certificate in the database: {e}"),
        }
    }

    /// Carries out a change if `actor` is allowed to, and applies it at once.
    pub async fn change(&self, actor: Actor, change: Change) -> Result<Option<u32>, Refusal> {
        let store = self.store()?;
        // Asked again with the database, but what is clearly forbidden must not hold up others.
        if !self.hub.with_access(|access| allowed(actor, &change, access)) {
            return Err(DENIED);
        }
        let _updating = self.updating.lock().await;
        let (id, access) = store.change(actor, &change).await?;
        self.hub.set_access(access);
        match change {
            Change::Kick { .. } => self.counters.kicks.fetch_add(1, Relaxed),
            Change::Ban { .. } => self.counters.bans.fetch_add(1, Relaxed),
            _ => 0,
        };
        Ok(id)
    }

    /// Whether this server can tell if a client sees it, and not somebody in between. Not behind
    /// a proxy whose certificate nobody told it about. `encrypted`: the connection, up to here.
    pub fn knows_its_certificate(&self, encrypted: bool) -> bool {
        !self.public_hosts.is_empty()
            || (encrypted && self.tls.is_some() && self.trusted_proxies.is_empty())
    }

    /// Whether a page with this `Origin` comes from this server, which was asked for as `host`.
    pub fn is_own_page(&self, origin: &str, host: &str) -> bool {
        let Some((_, page)) = origin.split_once("://") else { return false };
        let name = match page.rsplit_once(':') {
            Some((name, port)) if port.bytes().all(|b| b.is_ascii_digit()) => name,
            _ => page,
        };
        page.eq_ignore_ascii_case(host)
            || self.public_hosts.iter().any(|h| h.eq_ignore_ascii_case(name))
    }

    /// Whether what the client sees is this server.
    fn is_this(&self, seen: &openspeak_protocol::SeenServer) -> bool {
        // Whoever holds a certificate of an authority for the name is this server as well.
        self.tls.as_ref().is_some_and(|tls| tls.shows(&seen.key))
            || self.public_hosts.contains(&seen.host)
    }

    /// Whether people can join in the browser. `None` if the server was started without that, so that
    /// nobody can turn it on.
    pub fn web_client(&self) -> Option<bool> {
        self.web_client.then(|| self.hub.with_access(|a| a.web_client.unwrap_or(true)))
    }

    /// Whether a profile has to prove which server it sees. Whoever did it once can do it always,
    /// so a login without that may have been signed for somebody else.
    pub fn needs_bound_login(&self, public_key: &[u8]) -> bool {
        self.refuse_old_logins
            || self.hub.with_access(|a| {
                let account = a.profile_with_key(public_key).and_then(|id| a.accounts.get(&id));
                account.is_some_and(|a| a.bound_login)
            })
    }

    /// The key of a profile that has signed the challenge of this connection.
    pub fn verify_identity(
        &self,
        identity: &openspeak_protocol::Identity,
        nonce: &str,
        server_id: &str,
    ) -> Result<Vec<u8>, Refusal> {
        let key = verify_identity(identity, nonce, server_id)?;
        if identity.server.as_ref().is_some_and(|seen| !self.is_this(seen)) {
            tracing::warn!(
                "refused a login that was signed for another certificate. If a proxy in front of \
                 this server encrypts, name the address that people use with --public-host"
            );
            return Err(refuse(
                ErrorCode::WrongServer,
                "this login was made for another server; somebody may be in between",
            ));
        }
        Ok(key)
    }

    /// Admits somebody to the voice server, with an account, as a bot or as a guest.
    pub async fn login(
        &self,
        nickname: &str,
        credentials: Credentials<'_>,
        ip: IpAddr,
        outbox: mpsc::Sender<ServerMessage>,
    ) -> Result<SessionId, Refusal> {
        if !allow_address(&self.logins, ip, LOGIN_RATE) {
            return Err(refuse(ErrorCode::TooManyAttempts, "too many logins, wait a minute"));
        }
        let (account, password_version, fingerprint) = match credentials {
            Credentials::Account(password) => {
                let LoggedIn { account, password_version } =
                    self.check_account(Entrance::Account, nickname, password, ip).await?;
                // The voice client cannot ask for the code, and the password alone is not enough.
                if self.hub.with_access(|a| a.accounts.get(&account).is_some_and(|a| a.two_factor))
                {
                    let message = "this account needs a code from an authenticator app; \
                        connect with a profile instead";
                    return Err(refuse(ErrorCode::AuthenticationFailed, message));
                }
                (Some(account), Some(password_version), None)
            }
            Credentials::Bot(key) => (Some(self.check_bot(key, ip)?), None, None),
            Credentials::Profile { public_key, password, bound } => {
                self.check_server_password(password, ip).await?;
                let account = self.profile_account(public_key, nickname, ip, bound).await?;
                (account, None, Some(fingerprint(public_key)))
            }
        };
        let id = self.hub.login(nickname, account, password_version, fingerprint, ip, outbox)?;
        if let Some(address) = self.hub.one_address()
            && !self.one_address.swap(true, Relaxed)
        {
            warn!(
                "everybody connected seems to come from {address}. If this is not one computer, \
                 the server does not see the real addresses, as in some setups of Docker or behind \
                 a proxy, and they all share the limits for failed logins and new profiles; see \
                 \"Server options\" in the README"
            );
        }
        Ok(id)
    }

    /// Profiles derive their key for this server from it. A restored backup brings its own.
    pub fn server_id(&self) -> String {
        match &self.store {
            Some(store) => store.server_id(),
            None => self.server_id.clone(),
        }
    }

    /// Replaces the whole database with a backup. Everybody connected is disconnected and
    /// comes back, as accounts may be different afterwards, and every login to the web
    /// interface ends. Returns the name of the file with the state before.
    ///
    /// Goes on when whoever asked for it goes away, as half of it would be worse than none.
    pub async fn restore(
        self: &Arc<Self>,
        actor: Actor,
        backup: Backup,
    ) -> Result<String, Refusal> {
        let server = self.clone();
        tokio::spawn(async move { server.restore_now(actor, &backup).await }).await.unwrap_or_else(
            |e| {
                error!("restoring a backup failed: {e}");
                Err(refuse(ErrorCode::Unavailable, "restoring the backup failed"))
            },
        )
    }

    async fn restore_now(&self, actor: Actor, backup: &Backup) -> Result<String, Refusal> {
        let store = self.store()?;
        let _updating = self.updating.lock().await;
        let (saved_as, access) = store.restore(actor, backup).await?;
        // A backup from another machine brings its certificate along, which clients know.
        self.take_certificate(store).await;
        self.tokens().clear();
        self.hub.set_access(access);
        self.hub.disconnect_everyone();
        Ok(saved_as)
    }

    /// The account of a profile, created at its first visit. None without a database.
    async fn profile_account(
        &self,
        public_key: &[u8],
        nickname: &str,
        ip: IpAddr,
        bound: bool,
    ) -> Result<Option<AccountId>, Refusal> {
        let nickname = &plain_spaces(nickname);
        let known = self.hub.with_access(|a| a.profile_with_key(public_key));
        // Whoever was called like the system before that was refused stays so.
        let reserved = self.hub.with_access(|a| {
            let before = known.and_then(|id| a.accounts.get(&id)).map(|a| a.name.as_str());
            a.name_reserved(nickname, known)
                || system_name(nickname) && before != Some(nickname.as_str())
        });
        if reserved {
            return Err(refuse(
                ErrorCode::AccountRequired,
                "this name belongs to somebody else here, choose another one",
            ));
        }
        let Some(store) = &self.store else { return Ok(None) };
        // Whoever does not get in leaves no new account or name behind.
        self.hub.may_enter(nickname, known, ip)?;
        if known.is_none() && !allow_address(&self.new_profiles, ip, PROFILE_RATE) {
            return Err(refuse(
                ErrorCode::TooManyAttempts,
                "too many new profiles from this address, try again later",
            ));
        }
        let _updating = self.updating.lock().await;
        let (id, access) = store.seen_profile(public_key, nickname, bound).await?;
        if let Some(access) = access {
            self.hub.set_access(access);
        }
        Ok(Some(id))
    }

    /// The bot a key belongs to. Failures count like wrong passwords.
    pub fn check_bot(&self, key: &str, ip: IpAddr) -> Result<AccountId, Refusal> {
        self.store()?;
        self.check_attempts(Entrance::Bot, ip)?;
        let Some(id) = self.hub.with_access(|a| a.bot_with_key(&key_hash(key))) else {
            self.count_failure(Entrance::Bot, ip);
            self.failed_login();
            warn!(%ip, "failed login: unknown bot key");
            return Err(refuse(ErrorCode::AuthenticationFailed, "unknown bot key"));
        };
        self.check_welcome(id)?;
        Ok(id)
    }

    /// Text from a bot that need not be connected, for scripts.
    pub fn bot_message(
        &self,
        key: &str,
        ip: IpAddr,
        channel_id: Option<ChannelId>,
        session_id: Option<SessionId>,
        text: &str,
    ) -> Result<(), Refusal> {
        let bot = self.check_bot(key, ip)?;
        {
            let rate = self.hub.with_access(Access::message_rate);
            let mut paid = self.bot_messages.lock().unwrap_or_else(PoisonError::into_inner);
            let now = Instant::now();
            paid.retain(|_, until| *until > now);
            if !allow(paid.entry(bot).or_insert(now), rate) {
                return Err(refuse(
                    ErrorCode::TooManyMessages,
                    "you are writing too quickly, wait a moment",
                ));
            }
        }
        self.hub.write_as_bot(bot, channel_id, session_id, text)
    }

    /// Whether guests need a password.
    pub fn has_password(&self) -> bool {
        match self.hub.with_access(|a| a.server_password.clone()) {
            Some(hash) => !hash.is_empty(),
            None => self.password.is_some(),
        }
    }

    async fn check_server_password(
        &self,
        password: Option<&str>,
        ip: IpAddr,
    ) -> Result<(), Refusal> {
        const WRONG: Refusal = refuse(ErrorCode::AuthenticationFailed, "wrong server password");
        self.check_attempts(Entrance::Guest, ip)?;
        let given = password.unwrap_or_default();
        if let Some(hash) = self.hub.with_access(|a| a.server_password.clone()) {
            if hash.is_empty() {
                return Ok(());
            }
            // Trying without one is how people find out that they need a password.
            if given.is_empty() {
                return Err(WRONG);
            }
            let digest: [u8; 32] = sha2::Sha256::digest(given.as_bytes()).into();
            let known = self.right_password().clone();
            if known.is_some_and(|(h, right)| h == hash && bool::from(right.ct_eq(&digest))) {
                return Ok(());
            }
            // Counted in advance, as for accounts.
            self.count_failure(Entrance::Guest, ip);
            if !password::verify(given, Some(hash.clone())).await {
                self.failed_login();
                warn!(%ip, "failed login: wrong server password");
                return Err(WRONG);
            }
            self.forgive(Entrance::Guest, ip);
            *self.right_password() = Some((hash, digest));
        } else if let Some(expected) = &self.password
            && !bool::from(expected.as_bytes().ct_eq(given.as_bytes()))
        {
            if !given.is_empty() {
                self.count_failure(Entrance::Guest, ip);
                self.failed_login();
                warn!(%ip, "failed login: wrong server password");
            }
            return Err(WRONG);
        }
        Ok(())
    }

    pub async fn check_account(
        &self,
        entrance: Entrance,
        name: &str,
        password: &str,
        ip: IpAddr,
    ) -> Result<LoggedIn, Refusal> {
        let store = self.store()?;
        self.check_attempts(entrance, ip)?;
        // Counted in advance, as many attempts could be made while the first is checked.
        // Names no account can have are kept as one, as they could be very long.
        let name = Some(name.trim()).filter(|name| valid_name(name)).unwrap_or_default();
        let (key, address) = (name_key(name), ip_key(ip));
        let attempt = self.guesses().attempt(&key, &address, ip_network(ip), Instant::now());
        let Some(guessed) = attempt else {
            return Err(refuse(
                ErrorCode::TooManyAttempts,
                "too many wrong passwords for this account, try again in 15 minutes",
            ));
        };
        self.count_failure(entrance, ip);
        let account = self.hub.with_access(|a| a.account_named(name));
        let stored = match account {
            Some(id) => store.password_hash(id).await?,
            None => None,
        };
        let version = stored.as_ref().map(|(_, version)| *version);
        let correct = password::verify(password, stored.map(|(hash, _)| hash)).await;
        match account.zip(version) {
            Some((account, password_version)) if correct => {
                self.forgive(entrance, ip);
                self.guesses().right(&key, &address);
                Ok(LoggedIn { account, password_version })
            }
            _ => {
                self.failed_login();
                // Not what was typed as a name: it could be a password in the wrong field.
                match account {
                    Some(account) => warn!(account, name, %ip, "failed login: wrong password"),
                    None => warn!(%ip, "failed login: no such account"),
                }
                if let Some(account) = account.filter(|_| guessed == guesses::MANY) {
                    warn!(
                        account,
                        name,
                        "many wrong passwords for this account, somebody may be guessing; for a \
                         while every address gets only a few attempts at it"
                    );
                }
                Err(refuse(ErrorCode::AuthenticationFailed, "wrong account name or password"))
            }
        }
    }

    /// Notes that somebody logged in to the web interface, in the audit log and the log.
    pub async fn note_login(&self, account: AccountId, ip: IpAddr) -> Result<(), Refusal> {
        let change = Change::LogIn { account_id: account, ip: ip_key(ip) };
        self.change(Actor::Account(account), change).await?;
        info!(account, %ip, "logged in to the web interface");
        Ok(())
    }

    /// The second step for accounts with an authenticator app. Call after [`check_account`].
    /// Without a code, asks for one.
    ///
    /// [`check_account`]: Self::check_account
    pub async fn check_code(
        &self,
        account: AccountId,
        code: Option<&str>,
        ip: IpAddr,
    ) -> Result<(), Refusal> {
        let Some(secret) = self.store()?.totp_secret(account).await? else {
            // Turned off in between, perhaps for a new phone.
            self.wrong_codes().remove(&account);
            return Ok(());
        };
        let Some(code) = code.filter(|c| !c.trim().is_empty()) else {
            let message = "enter the code from your authenticator app";
            return Err(refuse(ErrorCode::TwoFactorRequired, message));
        };
        self.check_attempts(Entrance::Web, ip)?;
        // Counted in advance, like passwords.
        let count = {
            let mut wrong = self.wrong_codes();
            wrong.retain(|_, (last, _)| last.elapsed() < CODE_LOCK);
            let (last, count) = wrong.entry(account).or_insert((Instant::now(), 0));
            if *count >= MAX_WRONG_CODES {
                return Err(refuse(
                    ErrorCode::TooManyAttempts,
                    "too many wrong codes for this account, try again in 15 minutes",
                ));
            }
            *last = Instant::now();
            *count += 1;
            *count
        };
        self.count_failure(Entrance::Web, ip);
        let step = two_factor::check(&secret, code);
        if step.is_none() {
            self.failed_login();
            warn!(account, %ip, "failed login: wrong code from an authenticator app");
            if count == MAX_WRONG_CODES {
                warn!(account, %ip, "too many wrong codes from an authenticator app");
                // Somebody knows the password, which the owner should hear about.
                let change = Change::LockTwoFactor { account_id: account, ip: ip_key(ip) };
                if let Err(e) = self.change(Actor::Guest, change).await {
                    error!("cannot record the wrong codes: {}", e.message);
                }
            }
            return Err(refuse(ErrorCode::AuthenticationFailed, "wrong code"));
        }
        if !step.is_some_and(|step| self.use_code(account, step)) {
            self.failed_login();
            warn!(account, %ip, "failed login: a code that was used already");
            let message = "this code was used already, wait for the next one";
            return Err(refuse(ErrorCode::AuthenticationFailed, message));
        }
        self.wrong_codes().remove(&account);
        self.forgive(Entrance::Web, ip);
        Ok(())
    }

    /// Whether the code of this time step was not used before.
    fn use_code(&self, account: AccountId, step: u64) -> bool {
        let mut used = self.used_codes.lock().unwrap_or_else(PoisonError::into_inner);
        if used.get(&account).is_some_and(|last| step <= *last) {
            return false;
        }
        used.insert(account, step);
        true
    }

    /// The code that has set up a new app does not count again either. Those of an app before are
    /// of no interest any more.
    pub fn code_used(&self, account: AccountId, step: u64) {
        self.used_codes.lock().unwrap_or_else(PoisonError::into_inner).insert(account, step);
    }

    pub async fn kick(&self, by: SessionId, id: SessionId, reason: &str) -> Result<(), Refusal> {
        self.kick_as(self.actor(by)?, id, reason).await
    }

    pub async fn kick_as(&self, actor: Actor, id: SessionId, reason: &str) -> Result<(), Refusal> {
        let person = self.hub.person(id)?;
        let reason = clean_reason(reason);
        let change = Change::Kick {
            name: person.nickname,
            account_id: person.account_id,
            reason: reason.clone(),
        };
        self.moderate(actor, change).await?;
        info!(session = id, ?actor, "kicked");
        self.hub.eject(id, Refusal { code: ErrorCode::Kicked, message: reason.into() });
        Ok(())
    }

    pub async fn ban(
        &self,
        by: SessionId,
        id: SessionId,
        reason: &str,
        minutes: Option<u32>,
    ) -> Result<(), Refusal> {
        self.ban_as(self.actor(by)?, id, reason, minutes).await
    }

    pub async fn ban_as(
        &self,
        actor: Actor,
        id: SessionId,
        reason: &str,
        minutes: Option<u32>,
    ) -> Result<(), Refusal> {
        let person = self.hub.person(id)?;
        let reason = clean_reason(reason);
        let ip = Some(person.ip);
        let change = Change::ban(person.nickname, person.account_id, ip, reason, minutes);
        // The hub removes everybody the ban applies to.
        self.moderate(actor, change).await?;
        info!(session = id, ?actor, "banned");
        Ok(())
    }

    /// Keeps somebody from being heard, also after connecting again, or lets them be heard again.
    pub async fn mute_as(&self, actor: Actor, id: SessionId, muted: bool) -> Result<(), Refusal> {
        let person = self.hub.person(id)?;
        let change = Change::Mute { name: person.nickname, account_id: person.account_id, muted };
        // The hub does it for every connection of the account.
        self.moderate(actor, change).await?;
        info!(session = id, ?actor, muted, "muted by a moderator");
        Ok(())
    }

    /// Lets somebody into a channel, with its password if they need that. Afterwards they need it
    /// no more, until it changes or the connection ends.
    pub async fn join(
        &self,
        id: SessionId,
        channel_id: ChannelId,
        password: Option<&str>,
    ) -> Result<(), Refusal> {
        // Trying without one is how old clients find out that they need one.
        if let Some(password) = password.filter(|p| !p.is_empty())
            && let Some((lock, hash)) = self.hub.lock_on(id, channel_id)
        {
            self.check_channel_password(id, lock, password, &hash).await?;
            self.hub.open(id, lock, hash);
        }
        // Looks at everything again, as it may have changed in the meantime.
        self.hub.join(id, channel_id)
    }

    async fn check_channel_password(
        &self,
        id: SessionId,
        channel_id: ChannelId,
        password: &str,
        hash: &str,
    ) -> Result<(), Refusal> {
        let ip = self.hub.person(id)?.ip;
        self.check_attempts(Entrance::Channel, ip)?;
        // Counted in advance, as for accounts.
        self.count_failure(Entrance::Channel, ip);
        if !password::verify(password, Some(hash.to_owned())).await {
            warn!(session = id, channel_id, %ip, "wrong password for a channel");
            return Err(refuse(ErrorCode::ChannelPassword, "wrong password for this channel"));
        }
        self.forgive(Entrance::Channel, ip);
        Ok(())
    }

    /// Moves somebody to another channel, for an account or its connection `by`. Recorded unless
    /// it is the own person.
    pub async fn move_as(
        &self,
        actor: Actor,
        by: Option<SessionId>,
        id: SessionId,
        channel_id: ChannelId,
    ) -> Result<(), Refusal> {
        let account = match actor {
            Actor::Account(account) => Some(account),
            Actor::Console | Actor::Guest => None,
        };
        let by = hub::Mover { account, session: by };
        if let Some(moved) = self.hub.check_move(by, id, channel_id)? {
            let hub::Move { name, account_id, from, to, from_place, to_place, opened } = moved;
            let change = Change::Move { name, account_id, from, to, from_place, to_place, opened };
            self.moderate(actor, change).await?;
            info!(session = id, ?actor, channel_id, "moved");
        }
        self.hub.move_user(by, id, channel_id)
    }

    pub fn actor_of(&self, session: SessionId) -> Result<Actor, Refusal> {
        self.actor(session)
    }

    pub async fn create_channel(
        &self,
        by: SessionId,
        name: &str,
        temporary: bool,
        parent_id: Option<ChannelId>,
        password: Option<&str>,
    ) -> Result<(), Refusal> {
        let password = password.filter(|p| !p.is_empty());
        if temporary {
            // Hashing takes a while, so whatever is refused anyway comes first.
            password.map_or(Ok(()), password::check_shared)?;
            self.hub.allow_temporary_channel(by, name, parent_id)?;
            let hash = match password {
                Some(password) => Some(password::hash_shared(password).await?),
                None => None,
            };
            return self.hub.create_temporary_channel(by, name, parent_id, hash);
        }
        if password.is_some() {
            // It takes the right to manage permissions, see `Change::SetAccess`.
            let message = "only temporary channels are created with a password";
            return Err(refuse(ErrorCode::InvalidRequest, message));
        }
        let change = Change::CreateChannel { name: name.trim().to_owned(), parent_id };
        self.moderate(self.actor(by)?, change).await
    }

    pub async fn delete_channel(
        &self,
        by: SessionId,
        channel_id: ChannelId,
    ) -> Result<(), Refusal> {
        if self.hub.delete_temporary_channel(by, channel_id)? {
            return Ok(());
        }
        self.moderate(self.actor(by)?, Change::DeleteChannel { channel_id }).await
    }

    /// Without a database nobody has these permissions, which is the better explanation.
    async fn moderate(&self, actor: Actor, change: Change) -> Result<(), Refusal> {
        if self.store.is_none() {
            return Err(DENIED);
        }
        self.change(actor, change).await.map(drop)
    }

    fn actor(&self, session: SessionId) -> Result<Actor, Refusal> {
        Ok(self.hub.person(session)?.account_id.map_or(Actor::Guest, Actor::Account))
    }

    /// Returns a secret that identifies the account in the HTTP API.
    /// Only for the password that was checked: a new one ends the login, also if it came since.
    pub fn issue_token(&self, login: LoggedIn) -> Result<String, Refusal> {
        let LoggedIn { account, password_version } = login;
        let mut bytes = [0; 32];
        getrandom::fill(&mut bytes).map_err(|e| {
            error!("no random numbers: {e}");
            refuse(ErrorCode::Unavailable, "cannot log in right now")
        })?;
        let token: String = bytes.iter().map(|b| format!("{b:02x}")).collect();
        let mut tokens = self.tokens();
        tokens.retain(|_, t| t.issued.elapsed() < TOKEN_LIFETIME);
        let issued = Instant::now();
        tokens.insert(token.clone(), Token { issued, account, password_version });
        Ok(token)
    }

    pub fn revoke_token(&self, token: &str) {
        self.tokens().remove(token);
    }

    /// The account a token belongs to, if it may still be used.
    pub fn token_account(&self, token: &str) -> Result<AccountId, Refusal> {
        const LOG_IN: Refusal = refuse(ErrorCode::NotAuthenticated, "log in first");
        let token = self.tokens().get(token).copied().ok_or(LOG_IN)?;
        self.check_welcome(token.account)?;
        let current = self.hub.with_access(|access| {
            let account = access.accounts.get(&token.account);
            account.is_some_and(|a| a.password_version == token.password_version)
        });
        if !current || token.issued.elapsed() >= TOKEN_LIFETIME {
            return Err(LOG_IN);
        }
        Ok(token.account)
    }

    /// Refuses accounts that are disabled, deleted or banned.
    pub fn check_welcome(&self, account: AccountId) -> Result<(), Refusal> {
        self.hub.with_access(|access| unwelcome(access, Some(account), None).map_or(Ok(()), Err))
    }

    fn check_attempts(&self, entrance: Entrance, ip: IpAddr) -> Result<(), Refusal> {
        let failures = self.failures();
        for (key, share) in shares(ip) {
            if failures.get(&(entrance, key)).is_some_and(|(since, count)| {
                *count >= MAX_FAILURES * share && since.elapsed() < FAILURE_WINDOW
            }) {
                return Err(match entrance {
                    Entrance::Channel => refuse(
                        ErrorCode::TooManyAttempts,
                        "too many wrong passwords, wait a minute",
                    ),
                    _ => {
                        refuse(ErrorCode::TooManyAttempts, "too many failed logins, wait a minute")
                    }
                });
            }
        }
        Ok(())
    }

    /// For the statistics. Attempts count against the limit before they are checked, but most of
    /// them turn out right.
    fn failed_login(&self) {
        self.counters.failed_logins.fetch_add(1, Relaxed);
    }

    fn count_failure(&self, entrance: Entrance, ip: IpAddr) {
        let mut failures = self.failures();
        failures.retain(|_, (since, _)| since.elapsed() < FAILURE_WINDOW);
        for (key, _) in shares(ip) {
            failures.entry((entrance, key)).or_insert((Instant::now(), 0)).1 += 1;
        }
    }

    /// Takes back one failure, but not those before: whoever knows one password could
    /// otherwise try others without limit.
    fn forgive(&self, entrance: Entrance, ip: IpAddr) {
        let mut failures = self.failures();
        for (key, _) in shares(ip) {
            if let Some((_, count)) = failures.get_mut(&(entrance, key)) {
                *count = count.saturating_sub(1);
            }
        }
    }

    fn right_password(&self) -> MutexGuard<'_, Option<(String, [u8; 32])>> {
        self.right_password.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn failures(&self) -> MutexGuard<'_, Failures> {
        self.failures.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn guesses(&self) -> MutexGuard<'_, Guesses> {
        self.guesses.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn wrong_codes(&self) -> MutexGuard<'_, HashMap<AccountId, (Instant, u32)>> {
        self.wrong_codes.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn tokens(&self) -> MutexGuard<'_, HashMap<String, Token>> {
        self.tokens.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

/// The key of a profile that has signed the challenge of this connection.
fn verify_identity(
    identity: &openspeak_protocol::Identity,
    nonce: &str,
    server_id: &str,
) -> Result<Vec<u8>, Refusal> {
    use aws_lc_rs::signature::{ED25519, UnparsedPublicKey};
    use base64::Engine;
    use base64::engine::general_purpose::STANDARD;
    const WRONG: Refusal = refuse(ErrorCode::AuthenticationFailed, "the profile is not valid");
    let key = STANDARD.decode(&identity.public_key).map_err(|_| WRONG)?;
    let signature = STANDARD.decode(&identity.signature).map_err(|_| WRONG)?;
    if key.len() != 32 {
        return Err(WRONG);
    }
    let message = match &identity.server {
        // Broken lines could make it mean something else.
        Some(seen) if seen.key.contains('\n') || seen.host.contains('\n') => return Err(WRONG),
        Some(seen) => openspeak_protocol::bound_login_message(nonce, server_id, seen),
        None => openspeak_protocol::login_message(nonce, server_id),
    };
    UnparsedPublicKey::new(&ED25519, &key)
        .verify(message.as_bytes(), &signature)
        .map_err(|_| WRONG)?;
    Ok(key)
}

/// 16 random bytes in hexadecimal.
pub fn random_hex() -> Result<String, Refusal> {
    let mut bytes = [0u8; 16];
    getrandom::fill(&mut bytes).map_err(|e| {
        error!("no random numbers: {e}");
        refuse(ErrorCode::Unavailable, "no random numbers")
    })?;
    Ok(bytes.iter().map(|b| format!("{b:02x}")).collect())
}

/// What an address counts for, and how many times the usual limit each may have.
fn shares(ip: IpAddr) -> impl Iterator<Item = (String, u32)> {
    [Some((ip_key(ip), 1)), ip_network(ip).map(|n| (n, NETWORK_SHARE))].into_iter().flatten()
}

/// Whether one more from this address fits into `rate`; counts it if so. This computer is
/// not limited: tests, and reverse proxies without `--trusted-proxy`, would all share it.
fn allow_address(paid: &Mutex<HashMap<String, Instant>>, ip: IpAddr, rate: Rate) -> bool {
    if ip.to_canonical().is_loopback() {
        return true;
    }
    let mut paid = paid.lock().unwrap_or_else(PoisonError::into_inner);
    let now = Instant::now();
    paid.retain(|_, until| *until > now);
    shares(ip).all(|(key, share)| {
        let rate = Rate { count: rate.count * share, seconds: rate.seconds };
        allow(paid.entry(key).or_insert(now), rate)
    })
}

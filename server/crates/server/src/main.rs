use std::io::IsTerminal;
use std::net::{IpAddr, SocketAddr};
use std::path::{Path, PathBuf};
use std::time::Duration;

use anyhow::{Context, ensure};
use clap::{Parser, Subcommand};
use openspeak_server::access::Access;
use openspeak_server::backups::{self, Daily};
use openspeak_server::discovery::{self, Discovery};
use openspeak_server::network::Network;
use openspeak_server::store::{self, Actor, Change, Store};
use openspeak_server::tls::{Acceptor, Identity, Tls, close_silent};
use openspeak_server::{Config, FileRelay, app, detect_ip, new_bot_key, password};
use tokio::net::UdpSocket;
use tracing::{info, warn};
use tracing_subscriber::EnvFilter;

/// Self-hosted OpenSpeak voice server.
#[derive(Parser)]
#[command(version)]
struct Args {
    #[command(subcommand)]
    command: Option<Command>,
    /// Where accounts, permissions, bans and channels are kept: an SQLite file as
    /// sqlite://path/file.db, created if missing
    #[arg(long, env = "OPENSPEAK_DATABASE_URL", hide_env_values = true, global = true,
        default_value = store::DEFAULT_URL)]
    database_url: String,
    /// Keeps nothing: no accounts, no web interface and nobody who moderates. Channels
    /// come from --channel at every start. For trying out and tests
    #[arg(long, env = "OPENSPEAK_NO_DATABASE", global = true)]
    no_database: bool,
    /// Name of the account that is created with a random password at the first start, when
    /// there are no accounts yet
    #[arg(long, env = "OPENSPEAK_ADMIN_NAME", default_value = "admin")]
    admin_name: String,
    /// TCP address for signaling (WebSocket, /healthz, /metrics)
    #[arg(long, env = "OPENSPEAK_LISTEN", default_value = "127.0.0.1:9870")]
    listen: SocketAddr,
    /// UDP port for voice, on the same IP address as --listen
    #[arg(long, env = "OPENSPEAK_MEDIA_PORT", default_value_t = 9871)]
    media_port: u16,
    /// IP address clients send voice to; needed behind NAT [default: detected]
    #[arg(long, env = "OPENSPEAK_ADVERTISE_IP")]
    advertise_ip: Option<IpAddr>,
    /// PEM certificate chain to use instead of the server's own, for example from Let's
    /// Encrypt; together with --tls-key
    #[arg(long, env = "OPENSPEAK_TLS_CERT", requires = "tls_key")]
    tls_cert: Option<PathBuf>,
    /// PEM private key
    #[arg(long, env = "OPENSPEAK_TLS_KEY", requires = "tls_cert")]
    tls_key: Option<PathBuf>,
    /// Tells browsers to only use https for the name of this server, for 30 days after each visit;
    /// together with --tls-cert. This goes for every port of that name, so also for other services
    /// there, and nobody gets past a certificate that has expired
    #[arg(long, env = "OPENSPEAK_HSTS", requires = "tls_cert")]
    hsts: bool,
    /// No encryption here, only for a reverse proxy in front that encrypts. Clients refuse
    /// servers they reach without encryption
    #[arg(long, env = "OPENSPEAK_NO_TLS", conflicts_with = "tls_cert")]
    no_tls: bool,
    /// Name clients reach the server by, when a proxy in front of it has a certificate of an
    /// authority for that name, such as voice.example.org; repeat for more, or separate them with
    /// commas. The server then notices when somebody passes on a login meant for another one
    #[arg(long = "public-host", env = "OPENSPEAK_PUBLIC_HOST", value_delimiter = ',')]
    public_hosts: Vec<String>,
    /// Refuses clients from before 0.1.31, whose login could have been passed on by another server.
    /// Profiles that have used a newer client once are protected without this
    #[arg(long, env = "OPENSPEAK_REFUSE_OLD_LOGINS")]
    refuse_old_logins: bool,
    /// Nobody joins in the browser, only with OpenSpeak itself. Without this, the "Server" page of
    /// the web interface turns it on and off. --refuse-old-logins turns it off as well, as browsers
    /// do not tell a page which server they see
    #[arg(long, env = "OPENSPEAK_NO_WEB_CLIENT")]
    no_web_client: bool,
    #[arg(long, env = "OPENSPEAK_NAME", default_value = "OpenSpeak")]
    name: String,
    /// Channel to create; repeat for more. Users arrive in the first one. With a
    /// database, this only counts at the first start
    #[arg(long = "channel", default_values = ["Lobby", "Talk", "AFK"])]
    channels: Vec<String>,
    /// Where users who are away are moved to, one of the channels above; empty for nowhere. With
    /// a database it is only used when the channels are created, and chosen in the web interface
    /// later.
    #[arg(long, env = "OPENSPEAK_AFK_CHANNEL", default_value = "AFK")]
    afk_channel: String,
    /// Makes the server private: password required to connect without an account. Without
    /// one (the default, also when empty) anyone who reaches the server can join as a guest.
    /// Once it was changed in the web interface, only that counts. Others on this machine may see
    /// what is given here, so better use OPENSPEAK_PASSWORD or --password-file
    #[arg(long, env = "OPENSPEAK_PASSWORD", hide_env_values = true)]
    password: Option<String>,
    /// A file with that password in one line, instead of --password
    #[arg(long, env = "OPENSPEAK_PASSWORD_FILE")]
    password_file: Option<PathBuf>,
    /// How many may be connected at once. With a database, only the first start uses it;
    /// afterwards it is changed in the web interface
    #[arg(long, env = "OPENSPEAK_MAX_USERS", default_value_t = 64)]
    max_users: usize,
    /// How often one person may be connected at once, for example on several computers, each time
    /// with another name. 0 for no limit
    #[arg(long, env = "OPENSPEAK_MAX_PER_PERSON", default_value_t = 5)]
    max_per_person: usize,
    /// How many people may be connected from one address at once. 0 for no limit, as many may share
    /// the address of a router; the last quarter of the places is not for such a crowd anyway.
    /// Where every computer has an address of its own, a small number keeps one of them from
    /// taking the places of others
    #[arg(long, env = "OPENSPEAK_MAX_PER_ADDRESS", default_value_t = 0)]
    max_per_address: usize,
    /// Most a shared screen may use, in kbit/s. The server sends it to everyone who is
    /// watching, so its own connection needs a multiple of that. With a database it counts only
    /// at the first start; the "Server" page of the web interface changes it afterwards. 0 turns
    /// sharing off
    #[arg(long, env = "OPENSPEAK_MAX_SCREEN_KBPS", default_value_t = 12_000,
        value_parser = clap::value_parser!(u32).range(0..=50_000))]
    max_screen_kbps: u32,
    /// UDP port where clients that send each other files find their public address, on the same
    /// IP address as --listen
    #[arg(long, env = "OPENSPEAK_FILE_PORT", default_value_t = 9872)]
    file_port: u16,
    /// Does not answer clients in the local network that look for servers, on UDP port 9870. People
    /// then need the address or a link. A server with --tls-cert or --no-tls never answers, as
    /// clients reach it by its name and not by its address
    #[arg(long, env = "OPENSPEAK_NO_DISCOVERY")]
    no_discovery: bool,
    /// Turns sending files off
    #[arg(long, env = "OPENSPEAK_NO_FILES")]
    no_files: bool,
    /// UDP ports for relaying files between clients that cannot connect directly, as first-last.
    /// The files stay encrypted between the clients. "none" for direct connections only
    #[arg(long, env = "OPENSPEAK_RELAY_PORTS", default_value = "9880-9979", value_parser = parse_ports)]
    relay_ports: Ports,
    /// IP address of a reverse proxy in front of this server, or several with commas between.
    /// Its X-Forwarded-For header then tells where users come from. Without this, everybody
    /// seems to come from the proxy, and all share the limits for logins and new profiles
    #[arg(long, env = "OPENSPEAK_TRUSTED_PROXY", value_delimiter = ',', value_parser = parse_proxy)]
    trusted_proxy: Vec<Option<IpAddr>>,
    /// Where the server may be managed from, besides this machine itself: IP addresses such as
    /// 10.0.0.5 or networks such as 10.0.0.0/24, with commas between. Elsewhere, the web interface
    /// and the HTTP API refuse everybody, also with the right password; joining, also in the
    /// browser, is not affected. 127.0.0.1 leaves only this machine. Without this, everywhere
    #[arg(long, env = "OPENSPEAK_ADMIN_FROM", value_delimiter = ',', value_parser = parse_network)]
    admin_from: Vec<Option<Network>>,
    /// Where a backup is kept every day, which holds all secrets of the server
    /// [default: the folder "backups" next to the SQLite file]
    #[arg(long, env = "OPENSPEAK_BACKUP_FOLDER")]
    backup_folder: Option<PathBuf>,
    /// How many daily backups stay; older ones are deleted. 0 for no daily backups
    #[arg(long, env = "OPENSPEAK_BACKUP_KEEP", default_value_t = 7)]
    backup_keep: usize,
    /// Lets Prometheus read /metrics from other machines, sent as "Authorization: Bearer
    /// <token>". Without it, /metrics only answers on this machine, and with a proxy on this
    /// machine to nobody. Others on this machine may see what is given here, so better use
    /// OPENSPEAK_METRICS_TOKEN or --metrics-token-file
    #[arg(long, env = "OPENSPEAK_METRICS_TOKEN", hide_env_values = true)]
    metrics_token: Option<String>,
    /// A file with that token in one line, instead of --metrics-token
    #[arg(long, env = "OPENSPEAK_METRICS_TOKEN_FILE")]
    metrics_token_file: Option<PathBuf>,
    /// Turns off the search for channel and group icons in the web interface, for which the server
    /// asks Iconify, Steam and Wikimedia Commons on the internet. Icons from files still work
    #[arg(long, env = "OPENSPEAK_NO_ICON_SEARCH")]
    no_icon_search: bool,
    /// Seconds between samples of the load shown in the web interface. Only for tests
    #[arg(long, default_value_t = 10.0, hide = true)]
    stats_interval: f64,
}

#[derive(Subcommand)]
enum Command {
    /// Manage accounts directly in the database, for example to create the first one.
    /// A running server takes over the changes
    #[command(subcommand)]
    Account(AccountCommand),
    /// Write a backup of everything in the database into a file, also while the server runs. An
    /// older file of that name is replaced. Restore it on the "Server" page
    Backup { file: PathBuf },
    /// Give the server's own certificate a new key, for when somebody else may have the old one,
    /// for example from a backup. Everybody then needs the new link to connect. A running server
    /// takes it over
    NewCertificateKey {
        /// Really do it; without this, it only says what would happen
        #[arg(long)]
        yes: bool,
    },
}

#[derive(Subcommand)]
enum AccountCommand {
    /// Create an account; asks for its password
    Add {
        name: String,
        /// Group to join, such as Admin; repeat for more
        #[arg(long = "group")]
        groups: Vec<String>,
    },
    /// Set a new password
    Password { name: String },
    /// Turn off the code from an authenticator app, for somebody who lost their phone
    ResetTwoFactor { name: String },
    /// Create a bot and print its key, which logs it in instead of a password
    Bot {
        name: String,
        /// Group to join; repeat for more
        #[arg(long = "group")]
        groups: Vec<String>,
    },
    /// Give a bot a new key and print it; the old one stops working
    BotKey { name: String },
}

/// UDP ports as first-last, or none.
#[derive(Clone)]
struct Ports(Option<std::ops::RangeInclusive<u16>>);

/// Empty means none, so that compose files can leave it out.
fn parse_proxy(text: &str) -> Result<Option<IpAddr>, String> {
    let text = text.trim();
    if text.is_empty() {
        return Ok(None);
    }
    let ip: IpAddr = text.parse().map_err(|_| format!("{text} is no IP address"))?;
    Ok(Some(ip.to_canonical()))
}

/// Empty means none here, too.
fn parse_network(text: &str) -> Result<Option<Network>, String> {
    let text = text.trim();
    if text.is_empty() { Ok(None) } else { text.parse().map(Some) }
}

fn parse_ports(text: &str) -> Result<Ports, String> {
    if text == "none" {
        return Ok(Ports(None));
    }
    let bad = || format!("expected first-last, such as 9880-9979, or none, not {text}");
    let (first, last) = text.split_once('-').ok_or_else(bad)?;
    let (first, last): (u16, u16) =
        (first.trim().parse().map_err(|_| bad())?, last.trim().parse().map_err(|_| bad())?);
    if first == 0 || last < first {
        return Err(bad());
    }
    Ok(Ports(Some(first..=last)))
}

/// Creates an administrator with a random password if there are no accounts at all, and shows
/// the password once, only here.
async fn first_admin(
    store: &Store,
    name: &str,
    listen: &SocketAddr,
    tls: bool,
) -> anyhow::Result<()> {
    let access = store.load().await?;
    if !access.accounts.is_empty() {
        return Ok(());
    }
    let groups = access.groups.iter().filter(|(_, g)| g.eq_ignore_ascii_case("admin"));
    let secret = new_password();
    let change = Change::CreateAccount {
        name: name.to_owned(),
        password_hash: password::hash(&secret).await?,
        groups: groups.map(|(id, _)| *id).collect(),
    };
    store.change(Actor::Console, &change).await?;
    let host =
        if listen.ip().is_unspecified() { "127.0.0.1".to_owned() } else { listen.ip().to_string() };
    let scheme = if tls { "https" } else { "http" };
    let warning = if tls {
        "\n The browser warns once about the certificate the server made for itself."
    } else {
        ""
    };
    let line = "=".repeat(64);
    println!(
        "\n{line}\n First start: created the account \"{name}\" in the group Admin\n \
         Password: {secret}\n Log in at {scheme}://{host}:{}/admin/ and change it there.{warning}\n \
         This password is shown only now, but it stays valid, also where a log keeps this.\n \
         A new one: openspeak-server account password {name}\n\
         {line}\n",
        listen.port()
    );
    Ok(())
}

/// Random, easy to type and to read out: no letters that look alike.
fn new_password() -> String {
    const LETTERS: &[u8] = b"abcdefghjkmnpqrstuvwxyzABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    let mut random = [0u8; 20];
    getrandom::fill(&mut random).expect("the system has random numbers");
    let letters = random.iter().map(|b| LETTERS[usize::from(*b) % LETTERS.len()] as char);
    let mut password = String::new();
    for (i, letter) in letters.enumerate() {
        if i > 0 && i % 5 == 0 {
            password.push('-');
        }
        password.push(letter);
    }
    password
}

async fn manage_accounts(store: &Store, command: AccountCommand) -> anyhow::Result<()> {
    let access = store.load().await?;
    match command {
        AccountCommand::Add { name, groups } => {
            let groups = group_ids(&access, &groups)?;
            let password_hash = password::hash(&ask_password()?).await?;
            let change = Change::CreateAccount { name: name.clone(), password_hash, groups };
            store.change(Actor::Console, &change).await?;
            println!("Created the account {name}.");
        }
        AccountCommand::Password { name } => {
            let account_id = access
                .account_named(&name)
                .with_context(|| format!("there is no account {name}"))?;
            let password_hash = password::hash(&ask_password()?).await?;
            store
                .change(Actor::Console, &Change::SetPassword { account_id, password_hash })
                .await?;
            println!("Changed the password of {name}.");
        }
        AccountCommand::ResetTwoFactor { name } => {
            let account_id = access
                .account_named(&name)
                .with_context(|| format!("there is no account {name}"))?;
            let change = Change::SetTwoFactor { account_id, secret: None };
            store.change(Actor::Console, &change).await?;
            println!("{name} logs in with the password alone now and can set up a new app.");
        }
        AccountCommand::Bot { name, groups } => {
            let groups = group_ids(&access, &groups)?;
            let (key, key_hash) = new_bot_key().map_err(|e| anyhow::anyhow!(e.message))?;
            store
                .change(Actor::Console, &Change::CreateBot { name: name.clone(), key_hash, groups })
                .await?;
            println!("Created the bot {name}. Its key, which is not shown again:\n{key}");
        }
        AccountCommand::BotKey { name } => {
            let account_id =
                access.account_named(&name).with_context(|| format!("there is no bot {name}"))?;
            let (key, key_hash) = new_bot_key().map_err(|e| anyhow::anyhow!(e.message))?;
            store.change(Actor::Console, &Change::RenewBotKey { account_id, key_hash }).await?;
            println!("The new key of {name}, which is not shown again:\n{key}");
        }
    }
    Ok(())
}

async fn new_certificate_key(
    store: &Store,
    yes: bool,
    address: Option<IpAddr>,
    port: u16,
) -> anyhow::Result<()> {
    ensure!(
        yes,
        "nothing has changed yet.\n\n\
         With a new key, everybody who has been on this server is refused by their own client, \
         with the warning that the certificate has changed and that somebody may be listening in. \
         To get in again they have to open the new link and confirm that they trust the new key. \
         Old links and bots that were given the old key do not work any more either.\n\n\
         To go ahead: openspeak-server new-certificate-key --yes"
    );
    let fingerprint = store.new_tls_identity().await?.fingerprint();
    let host = match address {
        Some(IpAddr::V6(ip)) => format!("[{ip}]"),
        Some(IpAddr::V4(ip)) => ip.to_string(),
        None => "<address>".to_owned(),
    };
    println!(
        "The new key of the certificate: {fingerprint}\n\
         The new link to join: openspeak://{host}:{port}#{fingerprint}\n\n\
         Send the link to everybody, by another way than this server. They have to confirm that \
         they trust the new key. The overview of the web interface shows the link as well.\n\
         A running server takes the new key over within a few seconds. Whoever is connected stays \
         connected.\n\
         Older backups still hold the old key, and restoring one brings it back."
    );
    Ok(())
}

fn group_ids(access: &Access, names: &[String]) -> anyhow::Result<Vec<u32>> {
    names
        .iter()
        .map(|wanted| {
            let found = access.groups.iter().find(|(_, g)| g.eq_ignore_ascii_case(wanted));
            found.map(|(id, _)| *id).with_context(|| format!("there is no group {wanted}"))
        })
        .collect()
}

/// Without a terminal, the password is one line of standard input.
fn ask_password() -> anyhow::Result<String> {
    if std::io::stdin().is_terminal() {
        let password = rpassword::prompt_password("Password: ")?;
        ensure!(password == rpassword::prompt_password("Again: ")?, "the passwords are different");
        return Ok(password);
    }
    let mut line = String::new();
    std::io::stdin().read_line(&mut line)?;
    Ok(line.trim_end_matches(['\r', '\n']).to_owned())
}

/// A password or token, given as `--<option>` or in the file of `--<option>-file`.
fn secret(
    option: &str,
    text: Option<String>,
    file: Option<&Path>,
) -> anyhow::Result<Option<String>> {
    // Empty means none, so that compose files can leave it out with ${OPENSPEAK_PASSWORD:-}.
    let text = text.filter(|t| !t.is_empty());
    let Some(file) = file else { return Ok(text) };
    ensure!(text.is_none(), "use either --{option} or --{option}-file, not both");
    let content = std::fs::read_to_string(file)
        .with_context(|| format!("cannot read the --{option}-file {}", file.display()))?;
    // Some editors on Windows put a mark at the start.
    let content = content.trim_start_matches('\u{feff}').trim_end_matches(['\r', '\n']);
    // An empty file is a mistake. Without a password, anyone could join.
    ensure!(
        !content.is_empty() && !content.contains(['\r', '\n']),
        "the --{option}-file {} has to consist of one line",
        file.display()
    );
    Ok(Some(content.to_owned()))
}

/// Ctrl+C, or SIGTERM from a service manager or `docker stop`.
async fn stop_requested() -> std::io::Result<()> {
    #[cfg(unix)]
    {
        use tokio::signal::unix::{SignalKind, signal};
        let mut terminate = signal(SignalKind::terminate())?;
        tokio::select! {
            result = tokio::signal::ctrl_c() => result,
            _ = terminate.recv() => Ok(()),
        }
    }
    #[cfg(not(unix))]
    tokio::signal::ctrl_c().await
}

#[tokio::main]
async fn main() -> anyhow::Result<()> {
    tracing_subscriber::fmt()
        .with_env_filter(
            EnvFilter::try_from_default_env()
                .unwrap_or_else(|_| EnvFilter::new("info,str0m=warn,is=warn,dimpl=warn,sqlx=warn")),
        )
        .init();
    let mut args = Args::parse();
    args.public_hosts.retain(|h| !h.trim().is_empty());
    let trusted_proxies: Vec<IpAddr> = args.trusted_proxy.iter().copied().flatten().collect();
    let behind_proxy = args.no_tls || !trusted_proxies.is_empty();
    ensure!(
        !args.refuse_old_logins || !behind_proxy || !args.public_hosts.is_empty(),
        "--refuse-old-logins behind a proxy needs --public-host, the name people connect to"
    );
    let admin_from: Vec<Network> = args.admin_from.iter().copied().flatten().collect();
    ensure!(
        admin_from.is_empty() || !args.no_tls || !trusted_proxies.is_empty(),
        "--admin-from behind a proxy needs --trusted-proxy, or everybody has the address of the proxy"
    );
    let afk_channel = Some(args.afk_channel.clone()).filter(|name| !name.is_empty());
    // These are for the database of a server. A new one would only hide that it is elsewhere, unless
    // somebody names the place, to add accounts before the first start.
    if let Some(command) = &args.command {
        let named = args.database_url != store::DEFAULT_URL;
        ensure!(!args.no_database, "this needs a database, not --no-database");
        ensure!(
            Store::exists(&args.database_url) || (named && matches!(command, Command::Account(_))),
            "there is no database at {}, seen from the folder {}; start this where the server \
             runs, or say with --database-url where the database is",
            args.database_url,
            std::env::current_dir().unwrap_or_default().display()
        );
    }
    let store = if args.no_database {
        None
    } else {
        Some(Store::open(&args.database_url, &args.channels, afk_channel.as_deref()).await?)
    };
    match args.command {
        Some(Command::Account(command)) => {
            let store = store.context("accounts need a database, not --no-database")?;
            return manage_accounts(&store, command).await;
        }
        Some(Command::Backup { file }) => {
            let store = store.context("a backup needs a database, not --no-database")?;
            backups::write(&file, &store.backup().await?)?;
            println!("Wrote {}. It holds all secrets of the server.", file.display());
            return Ok(());
        }
        Some(Command::NewCertificateKey { yes }) => {
            let store = store.context("the key is kept in a database, not with --no-database")?;
            ensure!(
                args.tls_cert.is_none() && !args.no_tls,
                "this server does not use a certificate of its own, so its key is elsewhere"
            );
            return new_certificate_key(&store, yes, args.advertise_ip, args.listen.port()).await;
        }
        None => {}
    }
    let password = secret("password", args.password, args.password_file.as_deref())?;
    let metrics_token =
        secret("metrics-token", args.metrics_token, args.metrics_token_file.as_deref())?;
    if let Some(store) = &store {
        first_admin(store, &args.admin_name, &args.listen, !args.no_tls).await?;
    }
    let tls = if args.no_tls {
        None
    } else if let Some((certificate, key)) = args.tls_cert.as_deref().zip(args.tls_key.as_deref()) {
        let tls = Tls::from_files(certificate, key).await;
        Some(tls.context("cannot load the TLS certificate or key")?)
    } else {
        let identity = match &store {
            Some(store) => store.tls_identity().await?,
            // Nothing is kept, so clients see a new certificate after every start.
            None => Identity::make(None)?,
        };
        Some(Tls::new(&identity, store.is_some()).await?)
    };

    let ip = args.listen.ip();
    let socket = UdpSocket::bind((ip, args.media_port))
        .await
        .with_context(|| format!("cannot open UDP port {}", args.media_port))?;
    let advertised_ip = match args.advertise_ip {
        Some(ip) => ip,
        None if ip.is_unspecified() => detect_ip().await,
        None => ip,
    };
    let advertised = SocketAddr::new(advertised_ip, socket.local_addr()?.port());

    let files = if args.no_files {
        None
    } else {
        let port = args.file_port;
        let socket = UdpSocket::bind((ip, port))
            .await
            .with_context(|| format!("cannot open UDP port {port}"))?;
        let advertised = SocketAddr::new(advertised_ip, socket.local_addr()?.port());
        Some(FileRelay { socket, advertised, ports: args.relay_ports.0 })
    };
    let own_certificate = tls.as_ref().is_some_and(|tls| tls.fingerprint().is_some());
    let discovery = if args.no_discovery || !own_certificate {
        None
    } else {
        Discovery::bind(args.listen).await.unwrap_or_else(|e| {
            warn!(
                "clients in the local network do not find this server by themselves: cannot open \
                 UDP port {}: {e}",
                discovery::PORT
            );
            None
        })
    };
    if discovery.is_some() {
        info!(
            "clients in the local network find this server on UDP port {}; --no-discovery turns \
             that off",
            discovery::PORT
        );
    }
    let config = Config {
        name: args.name,
        channels: args.channels,
        afk_channel,
        password,
        max_users: args.max_users,
        max_per_person: args.max_per_person,
        max_per_address: args.max_per_address,
        max_screen_kbps: args.max_screen_kbps,
        store,
        trusted_proxies: trusted_proxies.clone(),
        admin_from,
        files,
        discovery,
        metrics_token,
        icon_search: !args.no_icon_search,
        // Also turns NaN into 0.1, which from_secs_f64 would not take.
        stats_interval: Duration::from_secs_f64(args.stats_interval.max(0.1).clamp(0.1, 3600.0)),
        tls: tls.clone(),
        public_hosts: args.public_hosts,
        refuse_old_logins: args.refuse_old_logins,
        web_client: !args.no_web_client,
        hsts: args.hsts,
    };
    if let Some(store) = config.store.clone().filter(|_| args.backup_keep > 0) {
        let folder = args.backup_folder.unwrap_or_else(|| store.folder().join("backups"));
        tokio::spawn(Daily { folder, keep: args.backup_keep }.run(store));
    }
    if let Some(tls) = tls.clone().filter(|_| args.tls_cert.is_some()) {
        tokio::spawn(async move {
            let mut every = tokio::time::interval(Duration::from_secs(60));
            let mut failed = false;
            loop {
                every.tick().await;
                match tls.reload_files().await {
                    Ok(true) => info!("the TLS certificate has changed and is used from now on"),
                    Ok(false) => {}
                    Err(e) => {
                        // Once is enough, as this goes on until the files are right.
                        if !std::mem::replace(&mut failed, true) {
                            warn!("cannot read the changed TLS certificate: {e}");
                        }
                        continue;
                    }
                }
                failed = false;
            }
        });
    }
    // Renews the server's own certificate in time, also when it runs for years.
    if let (Some(tls), Some(store)) = (tls.clone().filter(|tls| tls.own), config.store.clone()) {
        tokio::spawn(async move {
            let mut every = tokio::time::interval(Duration::from_secs(24 * 3600));
            every.tick().await;
            loop {
                every.tick().await;
                match store.tls_identity().await {
                    Ok(identity) => {
                        if let Err(e) = tls.reload(&identity).await {
                            warn!("cannot renew the certificate: {e}");
                        }
                    }
                    Err(e) => warn!("cannot renew the certificate: {e:#}"),
                }
            }
        });
    }
    // Also on this machine alone, as that is where a proxy next to the server connects.
    if args.no_tls && trusted_proxies.is_empty() {
        warn!(
            "--no-tls without --trusted-proxy: behind a proxy, everybody seems to come from its \
             address and shares its limits for logins and new profiles; pass the address of the \
             proxy"
        );
    }
    if behind_proxy && config.public_hosts.is_empty() {
        warn!(
            "without --public-host, the name people connect to, this server cannot notice when \
             another one passes on the login of somebody"
        );
    }
    if !ip.is_loopback() {
        if args.no_tls {
            warn!("--no-tls: clients only connect if a proxy in front encrypts the connections");
        }
        let in_database = match &config.store {
            Some(store) => store.load().await?.server_password,
            None => None,
        };
        if in_database.is_some() && config.password.is_some() {
            info!("the server password from the web interface counts, not the one given here");
        }
        if in_database.map_or(config.password.is_none(), |hash| hash.is_empty()) {
            info!("no server password: anyone who can reach this server can join as a guest");
        }
    }
    let app =
        app(config, socket, advertised).await?.into_make_service_with_connect_info::<SocketAddr>();
    let handle = axum_server::Handle::new();
    tokio::spawn({
        let handle = handle.clone();
        async move {
            if stop_requested().await.is_ok() {
                info!("shutting down");
                handle.shutdown();
            }
        }
    });

    let scheme = if tls.is_some() { "wss" } else { "ws" };
    info!("listening on {scheme}://{}/ws, voice on udp://{advertised}", args.listen);
    if let Some(fingerprint) = tls.as_ref().and_then(|tls| tls.fingerprint()) {
        let host = match advertised_ip {
            IpAddr::V6(ip) => format!("[{ip}]"),
            IpAddr::V4(ip) => ip.to_string(),
        };
        info!("certificate key {fingerprint}");
        info!("link to join: openspeak://{host}:{}#{fingerprint}", args.listen.port());
    }
    close_silent(axum_server::bind(args.listen))
        .acceptor(Acceptor::new(tls, trusted_proxies))
        .handle(handle)
        .serve(app)
        .await
        .with_context(|| format!("cannot serve on {}", args.listen))
}

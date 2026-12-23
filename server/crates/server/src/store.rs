//! Accounts, groups, permissions, channels, bans and the audit log, in SQLite. PostgreSQL is
//! there with the feature `postgres`, which is off for now.
//!
//! Every change goes through [`Store::change`], which checks whether it is allowed and
//! writes the audit log in the same transaction. Nothing else writes to these tables.

use std::collections::{BTreeMap, BTreeSet};
use std::net::IpAddr;
use std::path::PathBuf;
use std::str::FromStr;
use std::sync::{PoisonError, RwLock};
use std::time::Duration;

use anyhow::Context;
use openspeak_protocol::{AccountId, ChannelId, ErrorCode, Permission};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use sqlx::SqliteConnection;
#[cfg(feature = "postgres")]
use sqlx::postgres::{PgListener, PgPool, PgPoolOptions};
use sqlx::sqlite::{SqliteConnectOptions, SqliteJournalMode, SqlitePool, SqlitePoolOptions};
use sqlx::types::Json;

use crate::access::{
    Access, Account, Ban, ChannelAccess, GroupId, MAX_SCREEN_KBPS, MIN_SCREEN_KBPS, Opened, Rate,
    Rule, StoredChannel, Subject, Visitor, ip_key,
};
use crate::icon;
use crate::refusal::{DENIED, NOT_FOUND, Refusal, refuse};
use crate::text::{console_name, name_key, plain_spaces, valid_name};

/// Sent after every change, so that a running server notices changes by another process.
#[cfg(feature = "postgres")]
const CHANGED: &str = "openspeak_changed";
/// Any constant; makes changes wait for each other.
#[cfg(feature = "postgres")]
const CHANGE_LOCK: i64 = 0x6f70_656e_7370_6b31;
/// How often a running server looks for changes by others in an SQLite file.
const SQLITE_POLL: Duration = Duration::from_millis(500);
/// Starts a transaction in SQLite that writes, and so waits for other writers at once instead
/// of failing later.
const WRITE: &str = "BEGIN IMMEDIATE";
/// How many channels can be inside each other.
const MAX_DEPTH: usize = 5;

/// Where the server keeps what it knows if nothing else is said.
pub const DEFAULT_URL: &str = "sqlite://openspeak.db";

#[derive(Clone)]
pub struct Store {
    db: Db,
    /// Changes only when a backup is restored.
    server_id: std::sync::Arc<RwLock<String>>,
    /// Where the state before a restore is kept: next to an SQLite file, or where the server
    /// was started.
    folder: PathBuf,
}

/// Everything in the database, for `GET /backup` and `POST /restore`. The same for SQLite and
/// PostgreSQL, so that it also moves a server from one to the other. Times are seconds since
/// 1970, keys and hashes Base64.
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Backup {
    /// 1, or 2 with restricted channels: servers from before those would open them to everybody.
    pub openspeak_backup: u32,
    pub created_at: i64,
    pub settings: BTreeMap<String, String>,
    pub groups: Vec<BackupGroup>,
    pub accounts: Vec<BackupAccount>,
    pub channels: Vec<BackupChannel>,
    pub rules: Vec<BackupRule>,
    pub bans: Vec<BackupBan>,
    pub audit_log: Vec<BackupAudit>,
    /// All permissions the server knew, which tells those nobody has from those that came later.
    /// Missing in backups from before 0.1.24.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub permissions: Option<Vec<String>>,
}

/// Permissions that came later, and the one whose rules they started with, as in the
/// migrations.
const LATER_PERMISSIONS: [(Permission, Permission); 2] = [
    (Permission::Webcam, Permission::ShareScreen),
    (Permission::PrioritySpeaker, Permission::Kick),
];

impl Backup {
    /// Rules for permissions that did not exist when the backup was made. A restore replaces
    /// all rules, and without these, nobody would have the new permissions.
    fn missing_rules(&self) -> Vec<BackupRule> {
        let mut missing = Vec::new();
        for (new, like) in LATER_PERMISSIONS {
            let (new, like) = (new.name(), like.name());
            let known = match &self.permissions {
                Some(known) => known.contains(&new),
                // An older backup does not say it, but if it was ever used, it was there.
                None => {
                    self.rules.iter().any(|r| r.permission == new)
                        || self.audit_log.iter().any(|e| e.details["permission"] == new.as_str())
                }
            };
            if known {
                continue;
            }
            let same = self.rules.iter().filter(|r| r.permission == like);
            missing.extend(same.map(|r| BackupRule { permission: new.clone(), ..r.clone() }));
        }
        missing
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BackupGroup {
    pub id: i32,
    pub name: String,
    pub name_key: String,
    /// A PNG; missing in backups from before groups had icons.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub icon: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BackupAccount {
    pub id: i32,
    pub name: String,
    pub name_key: String,
    pub password_hash: String,
    pub password_version: i32,
    pub disabled: bool,
    pub created_at: i64,
    pub bot: bool,
    pub key_hash: Option<String>,
    pub public_key: Option<String>,
    pub last_seen: Option<i64>,
    pub groups: Vec<i32>,
    /// Of the authenticator app; missing in backups from before 0.1.11.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub totp_secret: Option<String>,
    /// Missing in backups from before 0.1.31.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub bound_login: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BackupChannel {
    pub id: i32,
    pub name: String,
    pub inherit: bool,
    /// Missing in backups from before channels could be restricted.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub restricted: bool,
    /// Missing without a password. Only restricted channels have one.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub password_hash: Option<String>,
    pub parent_id: Option<i32>,
    pub afk: bool,
    /// A PNG; missing in backups from before channels had icons.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub icon: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BackupRule {
    pub group_id: Option<i32>,
    pub account_id: Option<i32>,
    pub channel_id: Option<i32>,
    pub permission: String,
    pub allow: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BackupBan {
    pub id: i32,
    pub name: String,
    pub account_id: Option<i32>,
    pub ip: Option<String>,
    pub reason: String,
    pub created_at: i64,
    pub expires_at: Option<i64>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BackupAudit {
    pub id: i64,
    pub at: i64,
    pub actor_id: Option<i32>,
    pub actor: String,
    pub action: String,
    pub target: String,
    pub details: Value,
}

fn is_some<S: serde::Serializer>(value: &Option<Vec<u8>>, to: S) -> Result<S::Ok, S::Error> {
    to.serialize_bool(value.is_some())
}

fn is_set<S: serde::Serializer>(value: &Option<String>, to: S) -> Result<S::Ok, S::Error> {
    to.serialize_bool(value.is_some())
}

fn is_filled<S: serde::Serializer>(value: &Option<String>, to: S) -> Result<S::Ok, S::Error> {
    to.serialize_bool(value.as_ref().is_some_and(|v| !v.is_empty()))
}

fn encode_bytes(bytes: Option<Vec<u8>>) -> Option<String> {
    use base64::Engine;
    bytes.map(|b| base64::engine::general_purpose::STANDARD.encode(b))
}

fn decode_bytes(text: Option<&String>) -> Result<Option<Vec<u8>>, Refusal> {
    use base64::Engine;
    text.map(|t| {
        base64::engine::general_purpose::STANDARD
            .decode(t)
            .map_err(|_| refuse(ErrorCode::InvalidRequest, "the backup is damaged"))
    })
    .transpose()
}

#[derive(Clone)]
enum Db {
    #[cfg(feature = "postgres")]
    Postgres(PgPool),
    Sqlite(SqlitePool),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Actor {
    /// Somebody with access to the server machine. May do everything.
    Console,
    Account(AccountId),
    Guest,
}

/// A change to the database. Serialized into the audit log, without password hashes.
#[derive(Debug, Serialize)]
#[serde(tag = "action", content = "details", rename_all = "snake_case")]
pub enum Change {
    CreateAccount {
        name: String,
        #[serde(skip)]
        password_hash: String,
        groups: Vec<GroupId>,
    },
    SetPassword {
        account_id: AccountId,
        #[serde(skip)]
        password_hash: String,
    },
    /// Sets up codes from an authenticator app as a second step when logging in to the web
    /// interface, or with `None` turns them off. Ends all logins with the password.
    SetTwoFactor {
        account_id: AccountId,
        /// Only whether there is one goes into the audit log.
        #[serde(rename = "enabled", serialize_with = "is_some")]
        secret: Option<Vec<u8>>,
    },
    /// Only for the audit log: too many wrong codes came with the right password.
    LockTwoFactor {
        account_id: AccountId,
        /// Where the last one came from.
        ip: String,
    },
    /// Only for the audit log: somebody logged in to the web interface.
    LogIn {
        account_id: AccountId,
        ip: String,
    },
    CreateBot {
        name: String,
        /// Of the key, which is shown only once.
        #[serde(skip)]
        key_hash: Vec<u8>,
        groups: Vec<GroupId>,
    },
    /// The old key stops working.
    RenewBotKey {
        account_id: AccountId,
        #[serde(skip)]
        key_hash: Vec<u8>,
    },
    SetDisabled {
        account_id: AccountId,
        disabled: bool,
    },
    DeleteAccount {
        account_id: AccountId,
    },
    /// Gives a profile that lost its key, on a new computer for example, the key of a new
    /// profile. The new one disappears; the old one keeps its rights and history.
    HandOver {
        account_id: AccountId,
        profile_id: AccountId,
    },
    SetMembership {
        account_id: AccountId,
        group_id: GroupId,
        member: bool,
    },
    CreateGroup {
        name: String,
    },
    RenameGroup {
        group_id: GroupId,
        name: String,
    },
    DeleteGroup {
        group_id: GroupId,
    },
    /// Gives it a picture, shown next to its members, or with `None` takes it away.
    SetGroupIcon {
        group_id: GroupId,
        /// As in `SetIcon`.
        #[serde(rename = "icon", serialize_with = "is_some")]
        png: Option<Vec<u8>>,
    },
    CreateChannel {
        name: String,
        parent_id: Option<ChannelId>,
    },
    RenameChannel {
        channel_id: ChannelId,
        name: String,
    },
    SetInherit {
        channel_id: ChannelId,
        inherit: bool,
    },
    /// Who gets in. With `Restricted`, exactly these `groups`, and single accounts that have a rule
    /// of their own.
    SetAccess {
        channel_id: ChannelId,
        access: ChannelAccess,
        groups: BTreeSet<GroupId>,
        /// The hash of a new password for a restricted channel. Empty for none, missing to keep
        /// what is there. The audit log only tells whether there is one now.
        #[serde(skip_serializing_if = "Option::is_none", serialize_with = "is_filled")]
        password: Option<String>,
    },
    /// Makes it the channel for users who are away, instead of the previous one.
    SetAfk {
        channel_id: ChannelId,
        afk: bool,
    },
    /// Makes it a subchannel of another one, or puts it on the top level.
    SetParent {
        channel_id: ChannelId,
        parent_id: Option<ChannelId>,
    },
    /// Gives it a picture, or with `None` takes it away.
    SetIcon {
        channel_id: ChannelId,
        /// Only whether there is one goes into the audit log.
        #[serde(rename = "icon", serialize_with = "is_some")]
        png: Option<Vec<u8>>,
    },
    /// Includes everything inside.
    DeleteChannel {
        channel_id: ChannelId,
    },
    /// `allow: None` removes the rule.
    SetRule {
        subject: Subject,
        channel_id: Option<ChannelId>,
        permission: Permission,
        allow: Option<bool>,
    },
    Ban {
        name: String,
        account_id: Option<AccountId>,
        ip: Option<String>,
        reason: String,
        minutes: Option<u32>,
    },
    Unban {
        ban_id: u32,
    },
    /// Changes nothing in the database, but belongs into the audit log.
    Kick {
        name: String,
        account_id: Option<AccountId>,
        reason: String,
    },
    /// Kept with the account until it is lifted.
    Mute {
        name: String,
        account_id: Option<AccountId>,
        muted: bool,
    },
    /// Like `Kick`, only in the audit log: somebody was moved to another channel.
    Move {
        name: String,
        account_id: Option<AccountId>,
        /// The names of the channels, which may be temporary ones.
        from: String,
        to: String,
        /// Where the permissions of the two come from. Missing for the whole server.
        #[serde(skip)]
        from_place: Option<ChannelId>,
        #[serde(skip)]
        to_place: Option<ChannelId>,
        /// The channels the mover has opened with a password.
        #[serde(skip)]
        opened: Opened,
    },
    SetServerName {
        name: String,
    },
    /// What guests need to get in, or with `None` nothing.
    SetServerPassword {
        /// Only whether there is one goes into the audit log.
        #[serde(rename = "enabled", serialize_with = "is_set")]
        hash: Option<String>,
    },
    /// Whether people can join in the browser.
    SetWebClient {
        enabled: bool,
    },
    /// Only for the audit log, without the text: somebody wrote to everybody.
    Announce {},
    /// Against flooding, see `Rate`.
    SetMessageRate {
        rate: Rate,
    },
    SetChannelRate {
        rate: Rate,
    },
    SetMaxUsers {
        max_users: u32,
    },
    SetMaxScreenKbps {
        max_screen_kbps: u32,
    },
    /// What the screens of one group or account may use instead of the server's limit.
    /// `None` removes it.
    SetScreenLimit {
        subject: Subject,
        screen_kbps: Option<u32>,
    },
    /// Only for the audit log: whoever has the file has the secrets of every account.
    DownloadBackup {},
    /// Only for the audit log of what was restored, see [`Store::restore`].
    Restore {
        saved_as: String,
    },
}

#[derive(Debug, Serialize)]
pub struct AuditEntry {
    pub id: i64,
    /// Seconds since 1970.
    pub at: i64,
    pub actor_id: Option<i32>,
    pub actor: String,
    pub action: String,
    pub target: String,
    pub details: Value,
}

/// Tells a running server about changes, also those made by other processes.
pub enum Changes {
    #[cfg(feature = "postgres")]
    Postgres(PgListener),
    /// SQLite cannot tell, so it is asked from time to time.
    Sqlite { db: SqliteConnection, version: i64 },
}

impl Changes {
    /// Returns when something may have changed. After an error, changes may have been missed.
    pub async fn next(&mut self) -> Result<(), sqlx::Error> {
        match self {
            // `None` is a lost connection, after which changes may have been missed as well.
            #[cfg(feature = "postgres")]
            Self::Postgres(listener) => listener.try_recv().await.map(drop),
            Self::Sqlite { db, version } => loop {
                tokio::time::sleep(SQLITE_POLL).await;
                // Differs whenever another connection has written in between.
                let now: i64 =
                    sqlx::query_scalar("PRAGMA data_version").fetch_one(&mut *db).await?;
                if std::mem::replace(version, now) != now {
                    return Ok(());
                }
            },
        }
    }
}

/// Writes a file only the user the server runs as can read: it holds password hashes and
/// the key of the certificate. On Windows, files have the rights of their folder.
pub(crate) fn write_private(path: &std::path::Path, bytes: &[u8]) -> std::io::Result<()> {
    let mut options = std::fs::OpenOptions::new();
    options.write(true).create(true).truncate(true);
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::mode(&mut options, 0o600);
    std::io::Write::write_all(&mut options.open(path)?, bytes)
}

/// Writes `name`.json into `folder`, private like the others and never over one that is there, as
/// two may come in the same second. Returns the name it got.
fn write_new(folder: &std::path::Path, name: &str, bytes: &[u8]) -> std::io::Result<String> {
    let mut number = 1;
    loop {
        let name = match number {
            1 => format!("{name}.json"),
            _ => format!("{name}-{number}.json"),
        };
        let mut options = std::fs::OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        std::os::unix::fs::OpenOptionsExt::mode(&mut options, 0o600);
        match options.open(folder.join(&name)) {
            Ok(mut file) => {
                return std::io::Write::write_all(&mut file, bytes)
                    .inspect_err(|_| drop(std::fs::remove_file(folder.join(&name))))
                    .map(|()| name);
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists && number < 100 => number += 1,
            Err(e) => return Err(e),
        }
    }
}

/// The path in the address of an SQLite file. `sqlite:///C:/…` is how such addresses are written
/// for Windows, but the slash is not part of the path.
fn file_of(options: SqliteConnectOptions) -> SqliteConnectOptions {
    let drive = options.get_filename().to_str().and_then(|name| {
        let path = name.strip_prefix('/')?;
        let mut chars = path.chars();
        let letter = chars.next()?.is_ascii_alphabetic() && chars.next()? == ':';
        (cfg!(windows) && letter).then(|| path.to_owned())
    });
    match drive {
        Some(path) => options.filename(path),
        None => options,
    }
}

/// Makes the SQLite file readable only by the user the server runs as, created empty if it is
/// missing, before SQLite creates it, or its journal files, with the usual rights.
fn make_private(database: &std::path::Path) {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if database.as_os_str() == ":memory:" {
            return;
        }
        if !database.exists() {
            if let Err(e) = write_private(database, &[]) {
                tracing::warn!("cannot create {}: {e}", database.display());
            }
            return;
        }
        let mut names = vec![database.to_path_buf()];
        for end in ["-wal", "-shm"] {
            let mut name = database.as_os_str().to_owned();
            name.push(end);
            names.push(name.into());
        }
        for name in names.iter().filter(|n| n.exists()) {
            let Ok(metadata) = std::fs::metadata(name) else { continue };
            if metadata.permissions().mode() & 0o077 != 0 {
                let private = std::fs::Permissions::from_mode(0o600);
                if let Err(e) = std::fs::set_permissions(name, private) {
                    tracing::warn!("cannot make {} private: {e}", name.display());
                }
            }
        }
    }
    #[cfg(not(unix))]
    let _ = database;
}

impl Store {
    /// Connects, or creates an SQLite file, and brings the tables up to date. `first_channels`
    /// are created if there are no channels at all.
    pub async fn open(
        url: &str,
        first_channels: &[String],
        afk_channel: Option<&str>,
    ) -> anyhow::Result<Self> {
        if url.starts_with("postgres:") || url.starts_with("postgresql:") {
            return Self::open_postgres(url, first_channels, afk_channel).await;
        }
        let options = SqliteConnectOptions::from_str(url)
            .map(file_of)
            .with_context(|| format!("{url} is neither postgres://… nor sqlite://…"))?
            .create_if_missing(true)
            .journal_mode(SqliteJournalMode::Wal)
            .busy_timeout(Duration::from_secs(10))
            .foreign_keys(true);
        make_private(options.get_filename());
        let folder = options
            .get_filename()
            .parent()
            .map(std::path::Path::to_path_buf)
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or_else(|| std::env::current_dir().unwrap_or_default());
        let pool = SqlitePoolOptions::new()
            .max_connections(5)
            .connect_with(options)
            .await
            .with_context(|| format!("cannot open the database {url}"))?;
        sqlx::migrate!("migrations/sqlite")
            .run(&pool)
            .await
            .context("cannot update the database tables")?;
        let mut tx = pool.begin_with(WRITE).await?;
        lite::first_channels(&mut tx, first_channels, afk_channel).await?;
        let server_id = std::sync::Arc::new(RwLock::new(lite::server_id(&mut tx).await?));
        tx.commit().await?;
        Ok(Self { db: Db::Sqlite(pool), server_id, folder })
    }

    #[cfg(feature = "postgres")]
    async fn open_postgres(
        url: &str,
        first_channels: &[String],
        afk_channel: Option<&str>,
    ) -> anyhow::Result<Self> {
        let pool = PgPoolOptions::new()
            .max_connections(5)
            .acquire_timeout(Duration::from_secs(5))
            .connect(url)
            .await
            .context("cannot connect to the database")?;
        sqlx::migrate!("migrations/postgres")
            .run(&pool)
            .await
            .context("cannot update the database tables")?;
        let mut tx = pool.begin().await?;
        pg::lock(&mut tx).await?;
        pg::first_channels(&mut tx, first_channels, afk_channel).await?;
        let server_id = std::sync::Arc::new(RwLock::new(pg::server_id(&mut tx).await?));
        tx.commit().await?;
        let folder = std::env::current_dir().unwrap_or_default();
        Ok(Self { db: Db::Postgres(pool), server_id, folder })
    }

    #[cfg(not(feature = "postgres"))]
    async fn open_postgres(_: &str, _: &[String], _: Option<&str>) -> anyhow::Result<Self> {
        anyhow::bail!("this server is built without PostgreSQL; use sqlite://… instead")
    }

    /// Where a backup of this database goes: next to an SQLite file, otherwise where the server
    /// was started.
    pub fn folder(&self) -> &std::path::Path {
        &self.folder
    }

    /// Whether [`Self::open`] would find an SQLite file, instead of creating an empty one. True
    /// for other databases, which it never creates.
    pub fn exists(url: &str) -> bool {
        SqliteConnectOptions::from_str(url).map_or(true, |o| file_of(o).get_filename().exists())
    }

    pub async fn load(&self) -> Result<Access, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut tx = pool.begin().await?;
                // All queries see the same state.
                sqlx::query("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY")
                    .execute(&mut *tx)
                    .await?;
                pg::load(&mut tx).await
            }
            // A transaction in SQLite sees the same state throughout anyway.
            Db::Sqlite(pool) => lite::load(&mut *pool.begin().await?).await,
        }
    }

    /// Hears about changes, including those by other processes.
    pub async fn listen(&self) -> Result<Changes, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut listener = PgListener::connect_with(pool).await?;
                listener.listen(CHANGED).await?;
                Ok(Changes::Postgres(listener))
            }
            Db::Sqlite(pool) => {
                let mut db = pool.acquire().await?.detach();
                let version = sqlx::query_scalar("PRAGMA data_version").fetch_one(&mut db).await?;
                Ok(Changes::Sqlite { db, version })
            }
        }
    }

    /// Stays the same as long as the database does. Profiles derive their key from it.
    pub fn server_id(&self) -> String {
        self.server_id.read().unwrap_or_else(PoisonError::into_inner).clone()
    }

    /// The server's own certificate: the one kept here, renewed with the same key when it is
    /// due, or a new one at the first start.
    pub async fn tls_identity(&self) -> anyhow::Result<crate::tls::Identity> {
        use crate::tls::Identity;
        let decide = |kept: Option<Identity>| -> anyhow::Result<Option<Identity>> {
            Ok(match kept {
                Some(identity) if !identity.due() => None,
                Some(identity) => Some(Identity::make(Some(&identity.key))?),
                None => Some(Identity::make(None)?),
            })
        };
        // In one transaction, so that servers sharing a database end up with the same one.
        let settings = match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut tx = pool.begin().await?;
                pg::lock(&mut tx).await?;
                let kept = Identity::from_settings(&pg::settings_with(&mut tx, "tls.").await?);
                if let Some(new) = decide(kept)? {
                    pg::put_settings(&mut tx, &new.to_settings()).await?;
                }
                let settings = pg::settings_with(&mut tx, "tls.").await?;
                tx.commit().await?;
                settings
            }
            Db::Sqlite(pool) => {
                let mut tx = pool.begin_with(WRITE).await?;
                let kept = Identity::from_settings(&lite::settings_with(&mut tx, "tls.").await?);
                if let Some(new) = decide(kept)? {
                    lite::put_settings(&mut tx, &new.to_settings()).await?;
                }
                let settings = lite::settings_with(&mut tx, "tls.").await?;
                tx.commit().await?;
                settings
            }
        };
        Identity::from_settings(&settings).context("the certificate in the database is damaged")
    }

    /// A certificate with a new key instead of the one kept here, for when somebody else may have
    /// that. Clients that trust the old key refuse this server until they are given the new one.
    pub async fn new_tls_identity(&self) -> anyhow::Result<crate::tls::Identity> {
        let new = crate::tls::Identity::make(None)?;
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut tx = pool.begin().await?;
                pg::lock(&mut tx).await?;
                pg::put_settings(&mut tx, &new.to_settings()).await?;
                sqlx::query("SELECT pg_notify($1, '')").bind(CHANGED).execute(&mut *tx).await?;
                tx.commit().await?;
            }
            Db::Sqlite(pool) => {
                let mut tx = pool.begin_with(WRITE).await?;
                lite::put_settings(&mut tx, &new.to_settings()).await?;
                tx.commit().await?;
            }
        }
        Ok(new)
    }

    /// Everything in the database, as one consistent picture.
    pub async fn backup(&self) -> Result<Backup, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut tx = pool.begin().await?;
                sqlx::query("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY")
                    .execute(&mut *tx)
                    .await?;
                pg::backup(&mut tx).await
            }
            Db::Sqlite(pool) => lite::backup(&mut *pool.begin().await?).await,
        }
    }

    /// Replaces everything with `backup`, in one step. Keeps the state before in a file in
    /// [`Self::folder`], whose name it returns together with the new state.
    pub async fn restore(
        &self,
        actor: Actor,
        backup: &Backup,
    ) -> Result<(String, Access), Refusal> {
        if !(1..=2).contains(&backup.openspeak_backup) {
            return Err(refuse(ErrorCode::InvalidRequest, "this is no backup of OpenSpeak 1"));
        }
        let before = self.backup().await?;
        let text = serde_json::to_vec_pretty(&before).unwrap_or_default();
        let name = format!("openspeak-before-restore-{}", before.created_at);
        let name = write_new(&self.folder, &name, &text).map_err(|e| {
            let folder = self.folder.display();
            tracing::error!("cannot keep the state before the restore in {folder}: {e}");
            refuse(ErrorCode::Unavailable, "cannot keep the state before the restore")
        })?;
        let path = self.folder.join(&name);
        let mut backup = backup.clone();
        // A backup from before servers had certificates keeps the one there is.
        if !backup.settings.contains_key(crate::tls::KEY) {
            let kept = before.settings.iter().filter(|(name, _)| name.starts_with("tls."));
            backup.settings.extend(kept.map(|(name, value)| (name.clone(), value.clone())));
        }
        let missing = backup.missing_rules();
        if !missing.is_empty() {
            let mut names: Vec<_> = missing.iter().map(|r| r.permission.as_str()).collect();
            names.dedup();
            tracing::info!(
                "the backup is from before these permissions, which get their usual rules: {}",
                names.join(", ")
            );
            backup.rules.extend(missing);
        }
        let backup = &backup;
        let change = Change::Restore { saved_as: name.clone() };
        let restored = self.restore_now(actor, backup, &change).await;
        let access = match restored {
            Ok(access) => access,
            Err(e) => {
                // Nothing changed, so it is not needed.
                let _ = std::fs::remove_file(&path);
                return Err(e);
            }
        };
        if let Some(id) = backup.settings.get("server_id") {
            *self.server_id.write().unwrap_or_else(PoisonError::into_inner) = id.clone();
        }
        tracing::info!("restored a backup, the state before is in {}", path.display());
        Ok((name, access))
    }

    async fn restore_now(
        &self,
        actor: Actor,
        backup: &Backup,
        change: &Change,
    ) -> Result<Access, Refusal> {
        let access = match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut tx = pool.begin().await?;
                pg::lock(&mut tx).await?;
                let access = pg::restore(&mut tx, actor, backup, change).await?;
                sqlx::query("SELECT pg_notify($1, '')").bind(CHANGED).execute(&mut *tx).await?;
                tx.commit().await?;
                access
            }
            Db::Sqlite(pool) => {
                let mut tx = pool.begin_with(WRITE).await?;
                let access = lite::restore(&mut tx, actor, backup, change).await?;
                tx.commit().await?;
                access
            }
        };
        Ok(access)
    }

    /// The account of the profile with this key, created if it is new. Also notes when it was
    /// last seen and its name, and returns the new state if anything in it changed.
    pub async fn seen_profile(
        &self,
        public_key: &[u8],
        name: &str,
        bound: bool,
    ) -> Result<(AccountId, Option<Access>), sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut tx = pool.begin().await?;
                pg::lock(&mut tx).await?;
                let (id, changed) = pg::seen_profile(&mut tx, public_key, name, bound).await?;
                let access = if changed {
                    sqlx::query("SELECT pg_notify($1, '')").bind(CHANGED).execute(&mut *tx).await?;
                    Some(pg::load(&mut tx).await?)
                } else {
                    None
                };
                tx.commit().await?;
                Ok((id, access))
            }
            Db::Sqlite(pool) => {
                let mut tx = pool.begin_with(WRITE).await?;
                let (id, changed) = lite::seen_profile(&mut tx, public_key, name, bound).await?;
                let access = if changed { Some(lite::load(&mut tx).await?) } else { None };
                tx.commit().await?;
                Ok((id, access))
            }
        }
    }

    /// When each profile was last there, in seconds since 1970.
    pub async fn last_seen(&self) -> Result<BTreeMap<AccountId, i64>, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => pg::last_seen(&mut *pool.acquire().await?).await,
            Db::Sqlite(pool) => lite::last_seen(&mut *pool.acquire().await?).await,
        }
    }

    /// The hash of the password, and how often it has changed.
    pub async fn password_hash(
        &self,
        account: AccountId,
    ) -> Result<Option<(String, i32)>, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => pg::password_hash(&mut *pool.acquire().await?, account).await,
            Db::Sqlite(pool) => lite::password_hash(&mut *pool.acquire().await?, account).await,
        }
    }

    /// The secret of the authenticator app, if the account has one.
    pub async fn totp_secret(&self, account: AccountId) -> Result<Option<Vec<u8>>, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => pg::totp_secret(&mut *pool.acquire().await?, account).await,
            Db::Sqlite(pool) => lite::totp_secret(&mut *pool.acquire().await?, account).await,
        }
    }

    /// The picture of a channel with this hash.
    pub async fn icon(&self, hash: &str) -> Result<Option<Vec<u8>>, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => pg::icon(&mut *pool.acquire().await?, hash).await,
            Db::Sqlite(pool) => lite::icon(&mut *pool.acquire().await?, hash).await,
        }
    }

    /// Newest first, starting before the entry `before`.
    pub async fn audit_log(
        &self,
        before: Option<i64>,
        limit: u32,
    ) -> Result<Vec<AuditEntry>, sqlx::Error> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => pg::audit_log(&mut *pool.acquire().await?, before, limit).await,
            Db::Sqlite(pool) => lite::audit_log(&mut *pool.acquire().await?, before, limit).await,
        }
    }

    /// Returns the id of what was created, if anything, and the new state.
    pub async fn change(
        &self,
        actor: Actor,
        change: &Change,
    ) -> Result<(Option<u32>, Access), Refusal> {
        match &self.db {
            #[cfg(feature = "postgres")]
            Db::Postgres(pool) => {
                let mut tx = pool.begin().await?;
                // From here on nobody else can change anything, so what is checked stays true.
                pg::lock(&mut tx).await?;
                let result = pg::change(&mut tx, actor, change).await?;
                sqlx::query("SELECT pg_notify($1, '')").bind(CHANGED).execute(&mut *tx).await?;
                tx.commit().await?;
                Ok(result)
            }
            Db::Sqlite(pool) => {
                // Writes at once, which keeps out other writers until the end.
                let mut tx = pool.begin_with(WRITE).await?;
                let result = lite::change(&mut tx, actor, change).await?;
                tx.commit().await?;
                Ok(result)
            }
        }
    }
}

#[cfg(feature = "postgres")]
mod pg {
    use super::*;
    use sqlx::PgConnection as Conn;

    const BANS: &str =
        "SELECT id, name, account_id, ip, reason, extract(epoch FROM expires_at)::BIGINT
        FROM ban WHERE expires_at IS NULL OR expires_at > now() ORDER BY id";
    const NEW_BAN: &str = "INSERT INTO ban (name, account_id, ip, reason, expires_at)
        VALUES ($1, $2, $3, $4, now() + $5 * INTERVAL '1 minute') RETURNING id";
    const AUDIT: &str =
        "SELECT id, extract(epoch FROM at)::BIGINT, actor_id, actor, action, target,
            details
        FROM audit_log WHERE $1::BIGINT IS NULL OR id < $1 ORDER BY id DESC LIMIT $2";
    const SEEN: &str = "UPDATE account SET name = $2, last_seen = now() WHERE id = $1";
    const NEW_PROFILE: &str = "INSERT INTO account (name, name_key, password_hash, public_key,
            last_seen)
        VALUES ($1, $2, '!', $3, now()) RETURNING id";
    const LAST_SEEN: &str = "SELECT id, extract(epoch FROM last_seen)::BIGINT FROM account
        WHERE last_seen IS NOT NULL";
    const BACKUP_ACCOUNTS: &str = "SELECT id, name, name_key, password_hash, password_version,
            disabled, extract(epoch FROM created_at)::BIGINT, bot, key_hash, public_key,
            extract(epoch FROM last_seen)::BIGINT
        FROM account ORDER BY id";
    const BACKUP_BANS: &str = "SELECT id, name, account_id, ip, reason,
            extract(epoch FROM created_at)::BIGINT, extract(epoch FROM expires_at)::BIGINT
        FROM ban ORDER BY id";
    const BACKUP_AUDIT: &str = "SELECT id, extract(epoch FROM at)::BIGINT, actor_id, actor,
            action, target, details
        FROM audit_log ORDER BY id";
    const NOW: &str = "SELECT extract(epoch FROM now())::BIGINT";
    const RESTORE_GROUP: &str = "INSERT INTO user_group (id, name, name_key)
        OVERRIDING SYSTEM VALUE VALUES ($1, $2, $3)";
    const RESTORE_ACCOUNT: &str = "INSERT INTO account (id, name, name_key, password_hash,
            password_version, disabled, created_at, bot, key_hash, public_key, last_seen)
        OVERRIDING SYSTEM VALUE
        VALUES ($1, $2, $3, $4, $5, $6, to_timestamp($7), $8, $9, $10, to_timestamp($11))";
    const RESTORE_CHANNEL: &str = "INSERT INTO channel (id, name, inherit, restricted,
            password_hash, afk)
        OVERRIDING SYSTEM VALUE VALUES ($1, $2, $3, $4, $5, $6)";
    const RESTORE_BAN: &str = "INSERT INTO ban (id, name, account_id, ip, reason, created_at,
            expires_at)
        OVERRIDING SYSTEM VALUE
        VALUES ($1, $2, $3, $4, $5, to_timestamp($6), to_timestamp($7))";
    const RESTORE_AUDIT: &str = "INSERT INTO audit_log (id, at, actor_id, actor, action, target,
            details)
        OVERRIDING SYSTEM VALUE VALUES ($1, to_timestamp($2), $3, $4, $5, $6, $7)";
    /// New ids continue after the restored ones.
    const AFTER_RESTORE: &[&str] = &[
        "SELECT setval(pg_get_serial_sequence('account', 'id'), coalesce(max(id), 0) + 1, false) FROM account",
        "SELECT setval(pg_get_serial_sequence('user_group', 'id'), coalesce(max(id), 0) + 1, false) FROM user_group",
        "SELECT setval(pg_get_serial_sequence('channel', 'id'), coalesce(max(id), 0) + 1, false) FROM channel",
        "SELECT setval(pg_get_serial_sequence('ban', 'id'), coalesce(max(id), 0) + 1, false) FROM ban",
        "SELECT setval(pg_get_serial_sequence('audit_log', 'id'), coalesce(max(id), 0) + 1, false) FROM audit_log",
    ];

    pub(super) async fn lock(db: &mut Conn) -> Result<(), sqlx::Error> {
        sqlx::query("SELECT pg_advisory_xact_lock($1)").bind(CHANGE_LOCK).execute(db).await?;
        Ok(())
    }

    include!("store/queries.rs");
}

mod lite {
    use super::*;
    use sqlx::SqliteConnection as Conn;

    const BANS: &str = "SELECT id, name, account_id, ip, reason, expires_at
        FROM ban WHERE expires_at IS NULL OR expires_at > unixepoch() ORDER BY id";
    const NEW_BAN: &str = "INSERT INTO ban (name, account_id, ip, reason, expires_at)
        VALUES ($1, $2, $3, $4, unixepoch() + CAST($5 * 60 AS INTEGER)) RETURNING id";
    const AUDIT: &str = "SELECT id, at, actor_id, actor, action, target, details
        FROM audit_log WHERE $1 IS NULL OR id < $1 ORDER BY id DESC LIMIT $2";
    const SEEN: &str = "UPDATE account SET name = $2, last_seen = unixepoch() WHERE id = $1";
    const NEW_PROFILE: &str = "INSERT INTO account (name, name_key, password_hash, public_key,
            last_seen)
        VALUES ($1, $2, '!', $3, unixepoch()) RETURNING id";
    const LAST_SEEN: &str = "SELECT id, last_seen FROM account WHERE last_seen IS NOT NULL";
    const BACKUP_ACCOUNTS: &str = "SELECT id, name, name_key, password_hash, password_version,
            disabled, created_at, bot, key_hash, public_key, last_seen
        FROM account ORDER BY id";
    const BACKUP_BANS: &str =
        "SELECT id, name, account_id, ip, reason, created_at, expires_at FROM ban ORDER BY id";
    const BACKUP_AUDIT: &str =
        "SELECT id, at, actor_id, actor, action, target, details FROM audit_log ORDER BY id";
    const NOW: &str = "SELECT unixepoch()";
    const RESTORE_GROUP: &str = "INSERT INTO user_group (id, name, name_key) VALUES ($1, $2, $3)";
    const RESTORE_ACCOUNT: &str = "INSERT INTO account (id, name, name_key, password_hash,
            password_version, disabled, created_at, bot, key_hash, public_key, last_seen)
        VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11)";
    const RESTORE_CHANNEL: &str = "INSERT INTO channel (id, name, inherit, restricted,
            password_hash, afk)
        VALUES ($1, $2, $3, $4, $5, $6)";
    const RESTORE_BAN: &str = "INSERT INTO ban (id, name, account_id, ip, reason, created_at,
            expires_at)
        VALUES ($1, $2, $3, $4, $5, $6, $7)";
    const RESTORE_AUDIT: &str = "INSERT INTO audit_log (id, at, actor_id, actor, action, target,
            details)
        VALUES ($1, $2, $3, $4, $5, $6, $7)";
    /// AUTOINCREMENT remembers the largest id by itself.
    const AFTER_RESTORE: &[&str] = &[];

    include!("store/queries.rs");
}

/// Whether the change makes sense at all, whoever wants it.
fn check(change: &Change, access: &Access) -> Result<(), Refusal> {
    let invalid = |message| Err(refuse(ErrorCode::InvalidRequest, message));
    match change {
        Change::CreateAccount { name, .. }
        | Change::CreateBot { name, .. }
        | Change::CreateGroup { name }
        | Change::RenameGroup { name, .. }
        | Change::CreateChannel { name, .. }
        | Change::RenameChannel { name, .. }
        | Change::SetServerName { name }
            if !valid_name(name) =>
        {
            invalid("names have 1 to 32 printable characters")
        }
        Change::CreateAccount { name, .. } | Change::CreateBot { name, .. }
            if plain_spaces(name) != *name =>
        {
            invalid("names of accounts have only ordinary spaces")
        }
        // That profile could not log in any more.
        Change::CreateAccount { name, .. } | Change::CreateBot { name, .. }
            if access.name_reserved(name, None) || console_name(name) =>
        {
            Err(refuse(ErrorCode::NameTaken, "this name is already in use"))
        }
        // Whoever has a group keeps the name to themselves, so two would lock each other out.
        Change::SetMembership { account_id, member: true, .. }
            if access.accounts.get(account_id).is_some_and(|a| {
                a.profile()
                    && a.groups.is_empty()
                    && access.name_reserved(&a.name, Some(*account_id))
            }) =>
        {
            let message = "somebody with rights of their own already has this name; one of them \
                           has to change it first";
            Err(refuse(ErrorCode::NameTaken, message))
        }
        Change::SetPassword { account_id, .. }
            if access.accounts.get(account_id).is_some_and(|a| a.bot) =>
        {
            invalid("bots log in with a key, not with a password")
        }
        Change::SetPassword { account_id, .. }
            if access.accounts.get(account_id).is_some_and(Account::profile) =>
        {
            invalid("profiles log in with their key, not with a password")
        }
        Change::SetTwoFactor { account_id, .. }
            if access.accounts.get(account_id).is_some_and(|a| a.bot || a.profile()) =>
        {
            invalid("only accounts with a password log in to the web interface")
        }
        Change::SetTwoFactor { account_id, secret: Some(_) }
            if access.accounts.get(account_id).is_some_and(|a| a.two_factor) =>
        {
            invalid("turn off the authenticator app first, then set up the new one")
        }
        Change::SetTwoFactor { account_id, secret: None }
            if access.accounts.get(account_id).is_some_and(|a| !a.two_factor) =>
        {
            invalid("no authenticator app is set up")
        }
        Change::Ban { minutes: Some(0), .. } => {
            invalid("a ban lasts at least a minute, or forever without a time")
        }
        Change::HandOver { account_id, profile_id } => {
            let profile = |id| access.accounts.get(id).is_some_and(Account::profile);
            if account_id == profile_id || !profile(account_id) || !profile(profile_id) {
                invalid("a profile can only be handed over to another profile")
            } else {
                Ok(())
            }
        }
        Change::RenewBotKey { account_id, .. }
            if access.accounts.get(account_id).is_some_and(|a| !a.bot) =>
        {
            invalid("only bots have keys")
        }
        Change::DeleteChannel { channel_id }
            if access.channels.keys().next() == Some(channel_id) =>
        {
            invalid("users arrive in the first channel, so it cannot be deleted")
        }
        Change::CreateChannel { parent_id: Some(parent), .. } => nest(access, *parent, 1),
        Change::SetScreenLimit { subject, screen_kbps } => {
            let known = match subject {
                Subject::Group(id) => access.groups.contains_key(id),
                Subject::Account(id) => access.accounts.contains_key(id),
                Subject::Everyone => return invalid("the limit for everyone is the server's"),
            };
            if !known {
                Err(NOT_FOUND)
            } else if screen_kbps.is_some_and(|k| !(MIN_SCREEN_KBPS..=MAX_SCREEN_KBPS).contains(&k))
            {
                invalid("a screen may use between 500 and 50000 kbit/s")
            } else {
                Ok(())
            }
        }
        Change::SetMessageRate { rate } | Change::SetChannelRate { rate } if !rate.valid() => {
            invalid("at most 1000 in 1 to 3600 seconds, or 0 for no limit")
        }
        Change::SetAccess { channel_id, access: chosen, groups, password } => {
            let restricted = *chosen == ChannelAccess::Restricted;
            if !access.channels.contains_key(channel_id)
                || !groups.iter().all(|id| access.groups.contains_key(id))
            {
                Err(NOT_FOUND)
            } else if restricted && access.channels.keys().next() == Some(channel_id) {
                invalid("users arrive in the first channel, so it cannot be restricted")
            } else if !restricted && !groups.is_empty() {
                invalid("only restricted channels are opened for groups")
            } else if !restricted && password.as_ref().is_some_and(|p| !p.is_empty()) {
                invalid("only restricted channels have a password")
            } else {
                Ok(())
            }
        }
        Change::SetAfk { channel_id, afk: true }
            if access.channels.keys().next() == Some(channel_id) =>
        {
            invalid("users arrive in the first channel, so it cannot be the AFK channel")
        }
        Change::SetAfk { channel_id, .. } if !access.channels.contains_key(channel_id) => {
            Err(NOT_FOUND)
        }
        Change::SetIcon { png: Some(png), .. } | Change::SetGroupIcon { png: Some(png), .. }
            if !icon::valid(png) =>
        {
            invalid("icons are PNG files of 64 x 64 pixels and at most 32 KB")
        }
        Change::SetParent { channel_id, .. }
            if access.channels.keys().next() == Some(channel_id) =>
        {
            invalid("users arrive in the first channel, so it stays on the top level")
        }
        Change::SetParent { channel_id, parent_id: Some(parent) } => {
            if access.path(*parent).contains(channel_id) {
                return invalid("a channel cannot be inside itself");
            }
            let depth = |id: &ChannelId| access.path(*id).len();
            let inside = access.subtree(*channel_id);
            let levels = inside.iter().map(depth).max().unwrap_or(0) + 1 - depth(channel_id);
            nest(access, *parent, levels)
        }
        Change::SetRule { channel_id: Some(_), permission, .. } if !permission.per_channel() => {
            invalid("this permission applies to the whole server, not to a channel")
        }
        _ => Ok(()),
    }
}

/// Whether `levels` more levels of channels fit into `parent`.
fn nest(access: &Access, parent: ChannelId, levels: usize) -> Result<(), Refusal> {
    if !access.channels.contains_key(&parent) {
        return Err(NOT_FOUND);
    }
    if access.path(parent).len() + levels > MAX_DEPTH {
        let message = "channels can be at most 5 levels deep";
        return Err(refuse(ErrorCode::InvalidRequest, message));
    }
    Ok(())
}

/// Whether `actor` may do this, whether or not it makes sense.
pub(crate) fn allowed(actor: Actor, change: &Change, access: &Access) -> bool {
    use Permission::{
        Ban, Kick, ManageAccounts, ManageChannels, ManagePermissions, ManageServer, MuteUsers,
    };
    let account = match actor {
        Actor::Console => return true,
        Actor::Account(id) => Some(id),
        Actor::Guest => None,
    };
    let can = |permission| access.can(account, permission, None);
    let outranks = |target| match account {
        Some(actor) => access.outranks(actor, target),
        None => target.is_none(),
    };
    match change {
        Change::CreateAccount { groups, .. } | Change::CreateBot { groups, .. } => {
            can(ManageAccounts) && (groups.is_empty() || can(ManagePermissions))
        }
        Change::SetPassword { account_id, .. } => account.is_some_and(|actor| {
            actor == *account_id
                || can(ManageAccounts) && access.may_impersonate(actor, *account_id)
        }),
        // Only the person who has the app can set it up. Others can turn it off, as a new
        // password, for somebody who lost their phone.
        Change::SetTwoFactor { account_id, secret: Some(_) } => account == Some(*account_id),
        Change::SetTwoFactor { account_id, secret: None } => account.is_some_and(|actor| {
            actor == *account_id
                || can(ManageAccounts) && access.may_impersonate(actor, *account_id)
        }),
        Change::SetDisabled { account_id, .. } => can(ManageAccounts) && outranks(Some(*account_id)),
        // A ban goes with the account.
        Change::DeleteAccount { account_id } => {
            can(ManageAccounts)
                && outranks(Some(*account_id))
                && (can(Ban) || access.ban(Some(*account_id), None).is_none())
        }
        // Whoever gets the new key can log in as the bot.
        Change::RenewBotKey { account_id, .. } => account.is_some_and(|actor| {
            can(ManageAccounts) && access.may_impersonate(actor, *account_id)
        }),
        // The profile may be the actor's own, who then is that account.
        Change::HandOver { account_id, profile_id } => account.is_some_and(|actor| {
            can(ManageAccounts)
                && access.may_impersonate(actor, *account_id)
                && outranks(Some(*profile_id))
                && (can(Ban) || access.ban(Some(*profile_id), None).is_none())
        }),
        Change::CreateChannel { parent_id, .. } => access.can(account, ManageChannels, *parent_id),
        Change::RenameChannel { channel_id, .. } | Change::SetIcon { channel_id, .. } => {
            access.can(account, ManageChannels, Some(*channel_id))
        }
        // The previous one changes as well.
        Change::SetAfk { channel_id, afk } => {
            let previous = access.afk_channel().filter(|_| *afk);
            [Some(*channel_id), previous]
                .into_iter()
                .flatten()
                .all(|id| access.can(account, ManageChannels, Some(id)))
        }
        Change::DeleteChannel { channel_id } => {
            // Something private inside may be none of their business.
            let inside = access.subtree(*channel_id);
            let may = |id| access.can(account, ManageChannels, Some(id));
            may(*channel_id) && inside.into_iter().all(may)
        }
        Change::SetMembership { .. }
        | Change::CreateGroup { .. }
        | Change::RenameGroup { .. }
        | Change::DeleteGroup { .. }
        | Change::SetGroupIcon { .. }
        | Change::SetInherit { .. }
        | Change::SetAccess { .. }
        // Changes who can get in, as other permissions apply afterwards.
        | Change::SetParent { .. }
        | Change::SetRule { .. } => can(ManagePermissions),
        Change::Ban { account_id, .. } => can(Ban) && outranks(*account_id),
        Change::Unban { .. } => can(Ban),
        Change::Kick { account_id, .. } => can(Kick) && outranks(*account_id),
        Change::Mute { account_id, .. } => can(MuteUsers) && outranks(*account_id),
        Change::Move { account_id: target, from_place, to_place, opened, .. } => {
            let by = Visitor { account, opened: Some(opened) };
            access.may_move(by, *target, *from_place, *to_place)
        }
        Change::SetServerName { .. }
        | Change::SetServerPassword { .. }
        | Change::SetWebClient { .. }
        | Change::Announce { .. }
        | Change::SetMessageRate { .. }
        | Change::SetChannelRate { .. }
        | Change::SetMaxUsers { .. }
        | Change::SetMaxScreenKbps { .. }
        | Change::SetScreenLimit { .. } => can(ManageServer),
        // Replaces all permissions, and the file holds the secrets of every account.
        Change::DownloadBackup {} | Change::Restore { .. } => {
            can(ManageServer) && can(ManagePermissions)
        }
        // Never somebody's own decision: the server notes it before anybody is logged in.
        Change::LockTwoFactor { .. } => account.is_none(),
        Change::LogIn { account_id, .. } => account == Some(*account_id),
    }
}

/// Names of what is changed, as they were before the change.
fn target(change: &Change, access: &Access) -> String {
    let group = |id: &GroupId| access.groups.get(id).cloned().unwrap_or_default();
    let channel =
        |id: &ChannelId| access.channels.get(id).map(|c| c.name.clone()).unwrap_or_default();
    match change {
        Change::CreateAccount { name, .. }
        | Change::CreateBot { name, .. }
        | Change::CreateGroup { name }
        | Change::CreateChannel { name, .. }
        | Change::Ban { name, .. }
        | Change::Kick { name, .. }
        | Change::Mute { name, .. }
        | Change::Move { name, .. } => name.clone(),
        Change::SetServerName { .. } => access.server_name.clone().unwrap_or_default(),
        Change::SetMaxUsers { .. }
        | Change::SetServerPassword { .. }
        | Change::SetWebClient { .. }
        | Change::Announce { .. }
        | Change::SetMaxScreenKbps { .. }
        | Change::SetMessageRate { .. }
        | Change::SetChannelRate { .. }
        | Change::DownloadBackup {}
        | Change::Restore { .. } => String::new(),
        Change::SetScreenLimit { subject: Subject::Group(id), .. } => group(id),
        Change::SetScreenLimit { subject: Subject::Account(id), .. } => account_name(access, *id),
        Change::SetScreenLimit { subject: Subject::Everyone, .. } => String::new(),
        Change::SetPassword { account_id, .. }
        | Change::SetTwoFactor { account_id, .. }
        | Change::LockTwoFactor { account_id, .. }
        | Change::LogIn { account_id, .. }
        | Change::RenewBotKey { account_id, .. }
        | Change::SetDisabled { account_id, .. }
        | Change::DeleteAccount { account_id } => account_name(access, *account_id),
        Change::HandOver { account_id, profile_id } => {
            format!("{}, {}", account_name(access, *account_id), account_name(access, *profile_id))
        }
        Change::SetMembership { account_id, group_id, .. } => {
            format!("{}, {}", account_name(access, *account_id), group(group_id))
        }
        Change::RenameGroup { group_id, .. }
        | Change::DeleteGroup { group_id }
        | Change::SetGroupIcon { group_id, .. } => group(group_id),
        Change::RenameChannel { channel_id, .. }
        | Change::SetInherit { channel_id, .. }
        | Change::SetAfk { channel_id, .. }
        | Change::SetIcon { channel_id, .. }
        | Change::SetParent { channel_id, .. } => channel(channel_id),
        Change::SetAccess { channel_id, groups, .. } if !groups.is_empty() => {
            let names: Vec<_> = groups.iter().map(group).collect();
            format!("{}: {}", channel(channel_id), names.join(", "))
        }
        Change::SetAccess { channel_id, .. } => channel(channel_id),
        Change::DeleteChannel { channel_id } => {
            let names: Vec<_> = access.subtree(*channel_id).iter().map(channel).collect();
            names.join(", ")
        }
        Change::SetRule { subject, channel_id, .. } => {
            let subject = match subject {
                Subject::Everyone => "everyone".to_owned(),
                Subject::Group(id) => group(id),
                Subject::Account(id) => account_name(access, *id),
            };
            match channel_id {
                Some(id) => format!("{subject}, {}", channel(id)),
                None => subject,
            }
        }
        Change::Unban { ban_id } => {
            access.bans.iter().find(|b| b.id == *ban_id).map(|b| b.name.clone()).unwrap_or_default()
        }
    }
}

fn account_name(access: &Access, id: AccountId) -> String {
    access.accounts.get(&id).map(|a| a.name.clone()).unwrap_or_default()
}

impl Change {
    /// Bans an account. The address goes into the audit log, and counts for those without an
    /// account, see [`Access::ban`].
    pub fn ban(
        name: String,
        account_id: Option<AccountId>,
        ip: Option<IpAddr>,
        reason: String,
        minutes: Option<u32>,
    ) -> Self {
        Self::Ban { name, account_id, ip: ip.map(ip_key), reason, minutes }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_every_state_before_a_restore() {
        let folder = std::env::temp_dir().join(format!("openspeak-new-{}", std::process::id()));
        std::fs::create_dir_all(&folder).unwrap();
        let first = write_new(&folder, "state", b"first").unwrap();
        let second = write_new(&folder, "state", b"second").unwrap();
        assert_eq!((first.as_str(), second.as_str()), ("state.json", "state-2.json"));
        assert_eq!(std::fs::read(folder.join(first)).unwrap(), b"first");
        std::fs::remove_dir_all(&folder).unwrap();
    }

    #[test]
    fn finds_files_on_a_drive() {
        let path = |url| {
            let options = file_of(SqliteConnectOptions::from_str(url).unwrap());
            options.get_filename().to_str().unwrap().to_owned()
        };
        assert_eq!(path("sqlite://data/voice.db"), "data/voice.db");
        assert_eq!(path("sqlite:///data/voice.db"), "/data/voice.db");
        let on_drive = if cfg!(windows) { "C:/data/voice.db" } else { "/C:/data/voice.db" };
        assert_eq!(path("sqlite:///C:/data/voice.db"), on_drive);
    }
}

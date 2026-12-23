//! Who may do what. Pure data and logic: the same state always gives the same answer,
//! whatever order rules were added in. See `docs/permissions.md`.

use std::collections::{BTreeMap, BTreeSet};
use std::net::{IpAddr, Ipv6Addr};
use std::time::{SystemTime, UNIX_EPOCH};

use openspeak_protocol::{AccountId, Badge, Channel, ChannelId, ChannelPermissions, Permission};
use serde::{Deserialize, Serialize};

use crate::text::{name_key, plain_spaces};

pub type GroupId = u32;

/// What the limit for a shared screen may be set to, in kbit/s.
pub const MIN_SCREEN_KBPS: u32 = 500;
pub const MAX_SCREEN_KBPS: u32 = 50_000;

/// Everything that decides about access, as stored in the database.
#[derive(Debug, Clone, Default)]
pub struct Access {
    /// Users arrive in the first one. Never empty while the server runs.
    pub channels: BTreeMap<ChannelId, StoredChannel>,
    pub groups: BTreeMap<GroupId, String>,
    pub accounts: BTreeMap<AccountId, Account>,
    pub rules: Vec<Rule>,
    pub bans: Vec<Ban>,
    /// What the server is called, if set in the database. `--name` otherwise.
    pub server_name: Option<String>,
    /// How many may be connected at once, if set in the database. `--max-users` otherwise.
    pub max_users: Option<usize>,
    /// The most a shared screen may use in kbit/s, if set in the database. `--max-screen-kbps`
    /// otherwise.
    pub max_screen_kbps: Option<u32>,
    /// The hash of the password guests need, if set in the database; empty if they need none.
    /// `--password` otherwise.
    pub server_password: Option<String>,
    /// Whether people can join in the browser, if set in the database. They can otherwise.
    pub web_client: Option<bool>,
    /// What the screens of a group's members may use instead, in kbit/s.
    pub group_screen_kbps: BTreeMap<GroupId, u32>,
    /// The pictures of groups, like [`StoredChannel::icon`].
    pub group_icons: BTreeMap<GroupId, String>,
    /// How many text messages and offered files somebody may send, if set in the database.
    pub message_rate: Option<Rate>,
    /// How often somebody may change the channel themselves, if set in the database.
    pub channel_rate: Option<Rate>,
}

/// At most `count` in `seconds`, against flooding: all at once, after that one more each time
/// `seconds / count` have passed. A count of 0 means no limit.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct Rate {
    pub count: u32,
    pub seconds: u32,
}

impl Rate {
    pub const DEFAULT_MESSAGES: Self = Self { count: 10, seconds: 10 };
    pub const DEFAULT_CHANNELS: Self = Self { count: 5, seconds: 30 };

    pub fn valid(self) -> bool {
        self.count <= 1000 && (1..=3600).contains(&self.seconds)
    }

    /// As text in the database, "count/seconds".
    pub fn to_setting(self) -> String {
        format!("{}/{}", self.count, self.seconds)
    }

    pub fn from_setting(text: &str) -> Option<Self> {
        let (count, seconds) = text.split_once('/')?;
        let rate = Self { count: count.parse().ok()?, seconds: seconds.parse().ok()? };
        rate.valid().then_some(rate)
    }
}

impl Access {
    pub fn message_rate(&self) -> Rate {
        self.message_rate.unwrap_or(Rate::DEFAULT_MESSAGES)
    }

    pub fn channel_rate(&self) -> Rate {
        self.channel_rate.unwrap_or(Rate::DEFAULT_CHANNELS)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StoredChannel {
    pub name: String,
    /// Whether allow rules from further up count here: those of the parent and whatever it
    /// inherits, or server-wide ones at the top level. Deny rules always count.
    pub inherit: bool,
    /// Whether being allowed to join further up is not enough here, while everything else that is
    /// allowed there counts. It takes a rule for this channel, or an administrator.
    pub restricted: bool,
    /// Top level if missing.
    pub parent: Option<ChannelId>,
    /// Where users who are away are moved to. At most one channel has it.
    pub afk: bool,
    /// The hash of its picture, which only the database holds.
    pub icon: Option<String>,
    /// The Argon2id hash of the password that also leads into a restricted channel, if any.
    pub password_hash: Option<String>,
}

/// The channels somebody has opened with their password, and the hash each had then. That counts
/// for as long as the channel has the same one.
pub type Opened = BTreeMap<ChannelId, String>;

/// Whose permissions are asked for. Mostly an account is enough; guests have none.
#[derive(Debug, Clone, Copy)]
pub struct Visitor<'a> {
    pub account: Option<AccountId>,
    /// What their connection has opened, if it matters.
    pub opened: Option<&'a Opened>,
}

impl From<Option<AccountId>> for Visitor<'_> {
    fn from(account: Option<AccountId>) -> Self {
        Self { account, opened: None }
    }
}

/// Who gets into a channel, besides administrators and those with a rule for it.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ChannelAccess {
    /// Whoever may join the channel around it, or join on the whole server.
    Open,
    /// Nobody else, but inside the same is allowed as elsewhere.
    Restricted,
    /// Nobody else, and nothing that is allowed elsewhere counts inside.
    Private,
}

#[derive(Debug, Clone)]
pub struct Account {
    pub name: String,
    pub disabled: bool,
    /// Logins with the password end when this changes, to the HTTP API and the voice server.
    pub password_version: i32,
    pub groups: BTreeSet<GroupId>,
    /// Logs in with a key, whose SHA-256 this is, and never with a password.
    pub bot: bool,
    pub key_hash: Option<Vec<u8>>,
    /// Makes it a profile, which logs in by proving it holds the private key to this Ed25519
    /// key, and never with a password. Its name is the nickname it used last.
    pub public_key: Option<Vec<u8>>,
    /// What its screens may use instead of what its groups or the server allow, in kbit/s.
    pub screen_kbps: Option<u32>,
    /// Logs in to the web interface with a code from an authenticator app after the password.
    pub two_factor: bool,
    /// A profile that has proven which server it sees when logging in. Without that it is not let in
    /// any more, as somebody else might be passing on the login.
    pub bound_login: bool,
    /// Muted by a moderator: not heard, whatever they do, until somebody lifts it.
    pub silenced: bool,
}

impl Account {
    pub fn profile(&self) -> bool {
        self.public_key.is_some()
    }

    pub fn fingerprint(&self) -> Option<String> {
        self.public_key.as_deref().map(fingerprint)
    }

    /// Whether nobody else may use its name.
    fn keeps_name(&self) -> bool {
        !self.profile() || !self.groups.is_empty()
    }
}

/// What a password can open: getting in, and moving people for those who may do that.
pub fn entering(permission: Permission) -> bool {
    matches!(permission, Permission::Join | Permission::MoveUsers)
}

/// What clients are told about a channel with these permissions; nothing if they are those of the
/// whole server.
pub fn different(
    server: &[Permission],
    channel_id: ChannelId,
    permissions: Vec<Permission>,
) -> Option<ChannelPermissions> {
    let same = server.iter().filter(|p| p.per_channel()).eq(&permissions);
    (!same).then_some(ChannelPermissions { channel_id, permissions })
}

/// Stricter than [`name_key`]: only case and the kind of space do not matter.
fn same_spelling(one: &str, other: &str) -> bool {
    plain_spaces(one).to_lowercase() == plain_spaces(other).to_lowercase()
}

/// Of a profile's key, for people to tell profiles apart: 7F3A-91C2-4B5D-0E11.
pub fn fingerprint(public_key: &[u8]) -> String {
    use sha2::Digest;
    let hash = sha2::Sha256::digest(public_key);
    let hex: Vec<String> =
        hash[..8].chunks(2).map(|p| format!("{:02X}{:02X}", p[0], p[1])).collect();
    hex.join("-")
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "kind", content = "id", rename_all = "snake_case")]
pub enum Subject {
    Everyone,
    Group(GroupId),
    Account(AccountId),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub struct Rule {
    pub subject: Subject,
    /// Server-wide if missing.
    pub channel_id: Option<ChannelId>,
    pub permission: Permission,
    pub allow: bool,
}

#[derive(Debug, Clone, Serialize)]
pub struct Ban {
    pub id: u32,
    pub name: String,
    pub account_id: Option<AccountId>,
    pub ip: Option<String>,
    pub reason: String,
    /// Seconds since 1970, forever if missing.
    pub expires_at: Option<i64>,
}

impl Access {
    /// For servers without a database: no accounts, and everyone may talk. Users who are away
    /// are moved to the first channel called `afk`.
    pub fn open(channels: &[String], afk: Option<&str>) -> Self {
        let allowed = [
            Permission::Join,
            Permission::Speak,
            Permission::Whisper,
            Permission::Write,
            Permission::ShareScreen,
            Permission::Webcam,
            Permission::SendFiles,
            Permission::CreateTemporaryChannels,
        ];
        Self {
            channels: (1..)
                .zip(channels)
                .map(|(id, name)| {
                    let channel = StoredChannel {
                        name: name.clone(),
                        inherit: true,
                        restricted: false,
                        parent: None,
                        afk: false,
                        icon: None,
                        password_hash: None,
                    };
                    (id, channel)
                })
                .collect(),
            rules: allowed
                .map(|permission| Rule {
                    subject: Subject::Everyone,
                    channel_id: None,
                    permission,
                    allow: true,
                })
                .into(),
            ..Self::default()
        }
        .with_afk(afk)
    }

    fn with_afk(mut self, name: Option<&str>) -> Self {
        if let Some(channel) = self.channels.values_mut().find(|c| Some(c.name.as_str()) == name) {
            channel.afk = true;
        }
        self
    }

    /// Where users who are away are moved to, if anywhere.
    pub fn afk_channel(&self) -> Option<ChannelId> {
        self.channels.iter().find(|(_, c)| c.afk).map(|(id, _)| *id)
    }

    /// Whether a moderator muted this account.
    pub fn silenced(&self, account: Option<AccountId>) -> bool {
        account.and_then(|id| self.accounts.get(&id)).is_some_and(|a| a.silenced)
    }

    /// What a screen of this account may use: its own limit, otherwise the highest of its
    /// groups, otherwise `server`. 0 if `server` is, as screens are turned off then.
    pub fn screen_kbps(&self, account: Option<AccountId>, server: u32) -> u32 {
        if server == 0 {
            return 0;
        }
        let Some(account) = account.and_then(|id| self.accounts.get(&id)) else { return server };
        let groups = account.groups.iter().filter_map(|g| self.group_screen_kbps.get(g)).max();
        account.screen_kbps.or(groups.copied()).unwrap_or(server)
    }

    pub fn can<'a>(
        &self,
        who: impl Into<Visitor<'a>>,
        permission: Permission,
        channel: Option<ChannelId>,
    ) -> bool {
        let who = who.into();
        match self.decide(who, permission, channel) {
            Some(rule) => rule.allow,
            // No rule lets them in, but none denies it either.
            None => permission == Permission::Join && self.has_opened(who, channel),
        }
    }

    /// The channel whose password leads into this one, and its hash: that of the channel itself,
    /// or of the innermost one around it that does not let everybody in.
    pub fn password_for(&self, channel: ChannelId) -> Option<(ChannelId, &str)> {
        let stored = |id| self.channels.get(&id).map(|c| (id, c));
        let (id, channel) = self
            .path(channel)
            .into_iter()
            .filter_map(stored)
            .find(|(_, c)| !c.inherit || c.restricted)?;
        Some((id, channel.password_hash.as_deref()?))
    }

    fn has_opened(&self, who: Visitor, channel: Option<ChannelId>) -> bool {
        let Some((id, hash)) = channel.and_then(|id| self.password_for(id)) else { return false };
        who.opened.and_then(|opened| opened.get(&id)).is_some_and(|known| known == hash)
    }

    /// What clients are told about a stored channel.
    pub fn channel(&self, id: ChannelId) -> Option<Channel> {
        let channel = self.channels.get(&id)?;
        Some(Channel {
            id,
            name: channel.name.clone(),
            temporary: false,
            parent_id: channel.parent,
            afk: channel.afk,
            icon: channel.icon.clone(),
            password: self.password_for(id).is_some(),
        })
    }

    /// The channel and those around it, from the inside to the outside.
    pub fn path(&self, channel: ChannelId) -> Vec<ChannelId> {
        let parent = |id: &ChannelId| self.channels.get(id).and_then(|c| c.parent);
        // The limit only matters if somebody put a loop into the database by hand.
        std::iter::successors(Some(channel), parent).take(self.channels.len() + 1).collect()
    }

    /// The channel and everything inside it.
    pub fn subtree(&self, channel: ChannelId) -> Vec<ChannelId> {
        self.channels.keys().copied().filter(|id| self.path(*id).contains(&channel)).collect()
    }

    /// Finds the rule that settles whether something is allowed. Looks at every rule that
    /// is for this user, server-wide, in this channel or in one around it. One that denies
    /// decides; otherwise at least one has to allow. Guests have no account. Administrators get
    /// into every channel, whatever the rules there say. A password is no rule, see [`Self::can`].
    pub fn decide<'a>(
        &self,
        who: impl Into<Visitor<'a>>,
        permission: Permission,
        channel: Option<ChannelId>,
    ) -> Option<&Rule> {
        let who = who.into();
        let account = who.account;
        if permission == Permission::Join
            && let Some(rule) = self.administers(account)
        {
            return Some(rule);
        }
        let groups = account.and_then(|id| self.accounts.get(&id)).map(|a| &a.groups);
        let path = channel.map(|id| self.path(id)).unwrap_or_default();
        // A private channel keeps out whatever is allowed further up, a restricted one only what
        // brings people in. Not for administrators, who could change that anyway, and whoever may
        // move people may do so wherever they get in.
        let entering = entering(permission);
        let closed = |c: &StoredChannel| !c.inherit || c.restricted && entering;
        let limit =
            path.iter().position(|id| self.channels.get(id).is_some_and(closed)).filter(|_| {
                self.administers(account).is_none()
                    && !(permission == Permission::MoveUsers
                        && self.can(who, Permission::Join, channel))
            });
        let mut allowed = None;
        for rule in self.rules.iter().filter(|r| r.permission == permission) {
            let applies = match rule.subject {
                Subject::Everyone => true,
                Subject::Group(id) => groups.is_some_and(|g| g.contains(&id)),
                Subject::Account(id) => account == Some(id),
            };
            // How far away the rule was made; server-wide is the furthest.
            let distance = match rule.channel_id {
                Some(id) => path.iter().position(|c| *c == id),
                None => Some(path.len()),
            };
            let Some(distance) = distance.filter(|_| applies) else { continue };
            if !rule.allow {
                return Some(rule);
            }
            if limit.is_none_or(|limit| distance <= limit) {
                allowed = allowed.or(Some(rule));
            }
        }
        allowed
    }

    pub fn permissions<'a>(
        &self,
        who: impl Into<Visitor<'a>>,
        channel: Option<ChannelId>,
    ) -> Vec<Permission> {
        let who = who.into();
        Permission::ALL
            .into_iter()
            .filter(|p| channel.is_none() || p.per_channel())
            .filter(|p| self.can(who, *p, channel))
            .collect()
    }

    /// Permissions in channels where they are not the server-wide ones.
    pub fn exceptions<'a>(&self, who: impl Into<Visitor<'a>>) -> Vec<ChannelPermissions> {
        let who = who.into();
        let server = self.permissions(who, None);
        self.channels.keys().filter_map(|id| self.exception(who, &server, *id, *id)).collect()
    }

    /// The same for a single channel which has the permissions of `like`. `server` are the
    /// server-wide ones.
    pub fn exception(
        &self,
        who: Visitor,
        server: &[Permission],
        channel_id: ChannelId,
        like: ChannelId,
    ) -> Option<ChannelPermissions> {
        different(server, channel_id, self.permissions(who, Some(like)))
    }

    /// Whether `actor` may throw out `target`: not if that person has server-wide rights
    /// that `actor` lacks. Whoever manages permissions could get any right and stands
    /// above this.
    pub fn outranks(&self, actor: AccountId, target: Option<AccountId>) -> bool {
        self.covers(actor, target, None)
    }

    /// Whether `actor` may move `target` between two channels: with permission to move people in
    /// both, and not somebody who ranks higher. In private and restricted channels it counts for
    /// those who may join there, see [`Self::decide`]. The others need not be allowed to join, but
    /// whoever moves themselves does.
    pub fn may_move<'a>(
        &self,
        actor: impl Into<Visitor<'a>>,
        target: Option<AccountId>,
        from: Option<ChannelId>,
        to: Option<ChannelId>,
    ) -> bool {
        let who = actor.into();
        let Some(actor) = who.account else { return false };
        let can = |permission, channel| self.can(who, permission, channel);
        can(Permission::MoveUsers, from)
            && can(Permission::MoveUsers, to)
            && if target == Some(actor) {
                can(Permission::Join, to)
            } else {
                self.outranks(actor, target)
            }
    }

    /// Whether `actor` would gain nothing by logging in as `target`.
    pub fn may_impersonate(&self, actor: AccountId, target: AccountId) -> bool {
        self.outranks(actor, Some(target))
            && self.channels.keys().all(|id| self.covers(actor, Some(target), Some(*id)))
    }

    /// Whether somebody is shown to others as an administrator, and gets into every channel.
    pub fn administrator(&self, account: Option<AccountId>) -> bool {
        self.administers(account).is_some()
    }

    /// The rule that makes somebody an administrator.
    fn administers(&self, account: Option<AccountId>) -> Option<&Rule> {
        account?;
        self.decide(account, Permission::ManagePermissions, None).filter(|rule| rule.allow)
    }

    /// The groups of somebody that have a picture.
    pub fn badges(&self, account: Option<AccountId>) -> Vec<Badge> {
        let Some(account) = account.and_then(|id| self.accounts.get(&id)) else { return vec![] };
        let makes_admins = |group| {
            self.rules.iter().any(|r| {
                r.subject == Subject::Group(group)
                    && r.channel_id.is_none()
                    && r.permission == Permission::ManagePermissions
                    && r.allow
            })
        };
        let badge = |group: &GroupId| {
            Some(Badge {
                name: self.groups.get(group)?.clone(),
                icon: self.group_icons.get(group)?.clone(),
                admin: makes_admins(*group),
            })
        };
        account.groups.iter().filter_map(badge).collect()
    }

    /// Those of `icons` that a channel or group has now, each once.
    pub fn icons_in_use<'a>(&self, icons: &'a [String]) -> BTreeSet<&'a str> {
        let channels = self.channels.values().filter_map(|c| c.icon.as_deref());
        let used: BTreeSet<_> =
            channels.chain(self.group_icons.values().map(String::as_str)).collect();
        icons.iter().map(String::as_str).filter(|icon| used.contains(icon)).collect()
    }

    /// Whether a channel or group has the picture with this hash.
    pub fn uses_icon(&self, hash: &str) -> bool {
        self.channels.values().any(|c| c.icon.as_deref() == Some(hash))
            || self.group_icons.values().any(|icon| icon == hash)
    }

    fn covers(&self, actor: AccountId, target: Option<AccountId>, channel: Option<u32>) -> bool {
        self.can(Some(actor), Permission::ManagePermissions, None)
            || self
                .permissions(target, channel)
                .into_iter()
                .all(|p| self.can(Some(actor), p, channel))
    }

    /// Whether anybody is left who can repair the permissions. That takes the web interface,
    /// which only accounts with a password get into.
    pub fn has_administrator(&self) -> bool {
        self.accounts.iter().any(|(id, account)| {
            !account.disabled
                && !account.bot
                && !account.profile()
                && self.can(Some(*id), Permission::ManagePermissions, None)
                && self.ban(Some(*id), None).is_none()
        })
    }

    /// The account with a password or the bot of this name. Profiles may share names.
    pub fn account_named(&self, name: &str) -> Option<AccountId> {
        let find = |same: &dyn Fn(&str) -> bool| {
            let named = |a: &Account| !a.profile() && same(&a.name);
            self.accounts.iter().find(|(_, a)| named(a)).map(|(id, _)| *id)
        };
        // There may be two that look the same from before that was refused. Each is found by its
        // own spelling.
        let (exact, key) = (name.to_lowercase(), name_key(name));
        find(&|n| n.to_lowercase() == exact).or_else(|| find(&|n| name_key(n) == key))
    }

    /// Whether `name` is reserved for somebody other than `profile`: an account with a password,
    /// a bot, or a profile in a group. Who has it reserved keeps it, even if somebody else has one
    /// that looks the same, from before that was refused.
    pub fn name_reserved(&self, name: &str, profile: Option<AccountId>) -> bool {
        let key = name_key(name);
        !self.owns_name(profile, name)
            && self
                .accounts
                .iter()
                .any(|(id, a)| Some(*id) != profile && a.keeps_name() && name_key(&a.name) == key)
    }

    /// Whether this name is reserved for this account, in this spelling.
    pub fn owns_name(&self, account: Option<AccountId>, name: &str) -> bool {
        account
            .and_then(|id| self.accounts.get(&id))
            .is_some_and(|a| a.keeps_name() && same_spelling(&a.name, name))
    }

    /// Whether two people must not be connected with these names at the same time.
    pub fn names_clash(
        &self,
        (one, name): (Option<AccountId>, &str),
        (other, other_name): (Option<AccountId>, &str),
    ) -> bool {
        name_key(name) == name_key(other_name)
            && (same_spelling(name, other_name)
                || !self.owns_name(one, name)
                || !self.owns_name(other, other_name))
    }

    pub fn profile_with_key(&self, public_key: &[u8]) -> Option<AccountId> {
        let has = |a: &Account| a.public_key.as_deref() == Some(public_key);
        self.accounts.iter().find(|(_, a)| has(a)).map(|(id, _)| *id)
    }

    /// The bot whose key has this SHA-256, if it is not disabled.
    pub fn bot_with_key(&self, hash: &[u8]) -> Option<AccountId> {
        use subtle::ConstantTimeEq;
        self.accounts
            .iter()
            .find(|(_, a)| a.key_hash.as_deref().is_some_and(|known| bool::from(known.ct_eq(hash))))
            .map(|(id, _)| *id)
    }

    /// The ban that keeps somebody out, if any. It holds the account or profile, not the address, as
    /// several people may share one. An address only counts without an account, and with a database
    /// everybody gets one.
    pub fn ban(&self, account: Option<AccountId>, ip: Option<IpAddr>) -> Option<&Ban> {
        let ip = ip.map(ip_key);
        let now = now();
        self.bans.iter().filter(|b| b.expires_at.is_none_or(|at| at > now)).find(
            |b| match account {
                Some(_) => b.account_id == account,
                None => b.ip.is_some() && b.ip == ip,
            },
        )
    }
}

pub fn now() -> i64 {
    let elapsed = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default();
    i64::try_from(elapsed.as_secs()).unwrap_or(i64::MAX)
}

/// How bans and login limits identify an address. A single customer usually gets a /64
/// of IPv6 and can pick any address in it.
pub fn ip_key(ip: IpAddr) -> String {
    match ip.to_canonical() {
        IpAddr::V4(ip) => ip.to_string(),
        IpAddr::V6(ip) => {
            format!("{}/64", Ipv6Addr::from_bits(ip.to_bits() & !u128::from(u64::MAX)))
        }
    }
}

/// The largest network of IPv6 that a single customer gets, for limits only: a ban of it could
/// hit others.
pub fn ip_network(ip: IpAddr) -> Option<String> {
    match ip.to_canonical() {
        IpAddr::V4(_) => None,
        IpAddr::V6(ip) => Some(format!("{}/48", Ipv6Addr::from_bits(ip.to_bits() >> 80 << 80))),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use Permission::{Join, Kick, ManagePermissions, Speak};

    const MEMBER: AccountId = 1;
    const ADMIN: AccountId = 2;
    const MEMBERS: GroupId = 1;
    const ADMINS: GroupId = 2;
    const LOBBY: ChannelId = 1;
    const PRIVATE: ChannelId = 2;

    fn rule(
        subject: Subject,
        channel_id: Option<u32>,
        permission: Permission,
        allow: bool,
    ) -> Rule {
        Rule { subject, channel_id, permission, allow }
    }

    fn access(rules: &[Rule]) -> Access {
        let account = |name: &str, group| Account {
            name: name.into(),
            disabled: false,
            password_version: 1,
            groups: BTreeSet::from([group]),
            bot: false,
            key_hash: None,
            public_key: None,
            screen_kbps: None,
            two_factor: false,
            bound_login: false,
            silenced: false,
        };
        let mut access = Access::open(&["Lobby".into(), "Private".into()], None);
        access.channels.get_mut(&PRIVATE).unwrap().inherit = false;
        access.accounts.insert(MEMBER, account("Member", MEMBERS));
        access.accounts.insert(ADMIN, account("Admin", ADMINS));
        access.rules.extend(rules);
        access
    }

    #[test]
    fn nothing_is_allowed_by_default() {
        let access = Access::default();
        assert_eq!(access.permissions(None, None), []);
        assert_eq!(access.permissions(Some(MEMBER), None), []);
    }

    #[test]
    fn deny_wins_at_every_level_and_in_any_order() {
        let levels = [Subject::Everyone, Subject::Group(MEMBERS), Subject::Account(MEMBER)];
        for allowed in levels {
            for denied in levels {
                for (allow_in, deny_in) in [
                    (None, None),
                    (None, Some(LOBBY)),
                    (Some(LOBBY), None),
                    (Some(LOBBY), Some(LOBBY)),
                ] {
                    let mut rules =
                        [rule(allowed, allow_in, Speak, true), rule(denied, deny_in, Speak, false)];
                    for _ in 0..2 {
                        assert!(!access(&rules).can(Some(MEMBER), Speak, Some(LOBBY)), "{rules:?}");
                        rules.reverse();
                    }
                }
            }
        }
    }

    #[test]
    fn rules_reach_only_those_they_are_for() {
        let access = access(&[
            rule(Subject::Group(MEMBERS), None, Speak, false),
            rule(Subject::Account(ADMIN), Some(LOBBY), Join, false),
        ]);
        assert!(!access.can(Some(MEMBER), Speak, None));
        assert!(access.can(Some(ADMIN), Speak, None) && access.can(None, Speak, None));
        assert!(!access.can(Some(ADMIN), Join, Some(LOBBY)));
        assert!(access.can(Some(ADMIN), Join, None) && access.can(Some(MEMBER), Join, Some(LOBBY)));
    }

    #[test]
    fn private_channels_need_their_own_rules() {
        let allow = rule(Subject::Group(MEMBERS), Some(PRIVATE), Join, true);
        let access_with = access(&[allow]);
        assert!(access_with.can(Some(MEMBER), Join, Some(PRIVATE)));
        assert!(!access_with.can(Some(ADMIN), Join, Some(PRIVATE)));
        assert!(!access_with.can(None, Join, Some(PRIVATE)));
        // A server-wide deny still counts.
        let denied = access(&[allow, rule(Subject::Account(MEMBER), None, Join, false)]);
        assert!(!denied.can(Some(MEMBER), Join, Some(PRIVATE)));

        assert_eq!(
            access_with.exceptions(Some(MEMBER)),
            [ChannelPermissions { channel_id: PRIVATE, permissions: vec![Join] }]
        );
    }

    #[test]
    fn subchannels_follow_the_channels_around_them() {
        const OUTER: ChannelId = 3;
        const INNER: ChannelId = 4;
        let nested = |rules: &[Rule], outer_inherits, inner_inherits| {
            let mut access = access(rules);
            let channel = |inherit, parent| StoredChannel {
                name: "x".into(),
                inherit,
                restricted: false,
                parent,
                afk: false,
                icon: None,
                password_hash: None,
            };
            access.channels.insert(OUTER, channel(outer_inherits, Some(LOBBY)));
            access.channels.insert(INNER, channel(inner_inherits, Some(OUTER)));
            access
        };
        let member = Subject::Account(MEMBER);
        // Where a permission is allowed, and whether it reaches INNER.
        for (place, outer_inherits, inner_inherits, reaches) in [
            (None, true, true, true),
            (None, false, true, false),
            (None, true, false, false),
            (Some(LOBBY), true, true, true),
            (Some(LOBBY), false, true, false),
            (Some(OUTER), false, true, true),
            (Some(OUTER), true, false, false),
            (Some(INNER), false, false, true),
            (Some(PRIVATE), true, true, false),
        ] {
            let case = (place, outer_inherits, inner_inherits);
            let allow = rule(member, place, Kick, true);
            let access = nested(&[allow], outer_inherits, inner_inherits);
            assert_eq!(access.can(Some(MEMBER), Kick, Some(INNER)), reaches, "{case:?}");

            // Deny always comes through, unless it is in a channel next door.
            let rules = [rule(member, place, Kick, false), rule(member, Some(INNER), Kick, true)];
            let access = nested(&rules, outer_inherits, inner_inherits);
            let allowed = access.can(Some(MEMBER), Kick, Some(INNER));
            assert_eq!(allowed, place == Some(PRIVATE), "{case:?}");
        }

        let mut access = nested(&[], true, true);
        assert_eq!(access.path(INNER), [INNER, OUTER, LOBBY]);
        assert_eq!(access.subtree(LOBBY), [LOBBY, OUTER, INNER]);
        // Rules inside do not count outside.
        access.rules.push(rule(member, Some(INNER), Kick, true));
        assert!(!access.can(Some(MEMBER), Kick, Some(OUTER)));
        // A loop must not hang the server.
        access.channels.get_mut(&OUTER).unwrap().parent = Some(INNER);
        assert!(access.can(Some(MEMBER), Speak, Some(INNER)));
    }

    #[test]
    fn nobody_outranks_somebody_with_more_rights() {
        const MODERATOR: AccountId = 3;
        let mut access = access(&[
            rule(Subject::Account(MODERATOR), None, Kick, true),
            rule(Subject::Group(ADMINS), None, ManagePermissions, true),
            rule(Subject::Account(MEMBER), Some(PRIVATE), Join, true),
        ]);
        let account = Account {
            name: "Mod".into(),
            disabled: false,
            password_version: 1,
            groups: BTreeSet::from([MEMBERS]),
            bot: false,
            key_hash: None,
            public_key: None,
            screen_kbps: None,
            two_factor: false,
            bound_login: false,
            silenced: false,
        };
        access.accounts.insert(MODERATOR, account);
        assert!(access.outranks(MODERATOR, Some(MEMBER)) && access.outranks(MODERATOR, None));
        assert!(
            !access.outranks(MODERATOR, Some(ADMIN)) && access.outranks(ADMIN, Some(MODERATOR))
        );
        // Becoming that person would open a private channel.
        assert!(!access.may_impersonate(MODERATOR, MEMBER));
        assert!(access.may_impersonate(ADMIN, MEMBER));

        assert!(access.has_administrator());
        // Only a password gets into the web interface, where permissions are managed.
        access.accounts.get_mut(&ADMIN).unwrap().public_key = Some(vec![1; 32]);
        assert!(!access.has_administrator());
        access.accounts.get_mut(&ADMIN).unwrap().public_key = None;
        access.accounts.get_mut(&ADMIN).unwrap().bot = true;
        assert!(!access.has_administrator());
        access.accounts.get_mut(&ADMIN).unwrap().bot = false;
        assert!(access.has_administrator());
        access.accounts.get_mut(&ADMIN).unwrap().disabled = true;
        assert!(!access.has_administrator());
    }

    #[test]
    fn moving_needs_both_channels_and_the_rank_or_the_right_to_join() {
        use Permission::MoveUsers;
        let mut access = access(&[
            rule(Subject::Account(MEMBER), None, MoveUsers, true),
            rule(Subject::Group(ADMINS), None, ManagePermissions, true),
            rule(Subject::Group(ADMINS), None, MoveUsers, true),
        ]);
        let (lobby, private) = (Some(LOBBY), Some(PRIVATE));
        let to_lobby = |access: &Access, by, who| access.may_move(by, who, lobby, lobby);
        assert!(to_lobby(&access, Some(ADMIN), Some(MEMBER)));
        assert!(!to_lobby(&access, Some(MEMBER), Some(ADMIN)), "ranks higher");
        assert!(!to_lobby(&access, None, None), "nobody in particular");
        // Administrators get in everywhere.
        for who in [MEMBER, ADMIN] {
            assert!(access.may_move(Some(ADMIN), Some(who), lobby, private));
        }
        // For others, server-wide rules do not count in the private channel.
        let guest = None;
        assert!(!access.may_move(Some(MEMBER), guest, lobby, private));
        assert!(!access.may_move(Some(MEMBER), guest, private, lobby));
        access.rules.push(rule(Subject::Account(MEMBER), private, MoveUsers, true));
        assert!(access.may_move(Some(MEMBER), guest, lobby, private));
        // Oneself only where one may join, whatever the rank.
        assert!(!access.may_move(Some(MEMBER), Some(MEMBER), lobby, private));
        assert!(to_lobby(&access, Some(MEMBER), Some(MEMBER)));
        access.rules.push(rule(Subject::Account(MEMBER), lobby, Join, false));
        assert!(!to_lobby(&access, Some(MEMBER), Some(MEMBER)));
    }

    #[test]
    fn people_are_moved_wherever_the_mover_gets_in() {
        use Permission::{ManageChannels, MoveUsers};
        const INNER: ChannelId = 3;
        let (lobby, private, inner) = (Some(LOBBY), Some(PRIVATE), Some(INNER));
        let mover = rule(Subject::Account(MEMBER), None, MoveUsers, true);
        let joins = rule(Subject::Group(MEMBERS), private, Join, true);
        let with = |rules: &[Rule]| {
            let mut access = access(rules);
            let mut channel = access.channels[&PRIVATE].clone();
            (channel.inherit, channel.parent) = (true, private);
            access.channels.insert(INNER, channel);
            access
        };
        let both_ways = |access: &Access, there| {
            let may = |from, to| access.may_move(Some(MEMBER), None, from, to);
            assert_eq!(may(lobby, there), may(there, lobby));
            may(lobby, there)
        };
        for there in [private, inner] {
            assert!(both_ways(&with(&[mover, joins]), there));
            assert!(!both_ways(&with(&[mover]), there), "cannot join there");
            assert!(!both_ways(&with(&[joins]), there), "may not move anybody");
            // Denied is denied, server-wide and in the channel.
            for (permission, place) in
                [(MoveUsers, None), (MoveUsers, private), (Join, None), (Join, private)]
            {
                let denied = rule(Subject::Everyone, place, permission, false);
                assert!(!both_ways(&with(&[mover, joins, denied]), there), "{denied:?}");
            }
        }
        // Nothing else that is allowed server-wide comes along.
        let access = with(&[mover, joins, rule(Subject::Account(MEMBER), None, Kick, true)]);
        let manages = rule(Subject::Account(MEMBER), None, ManageChannels, true);
        assert_eq!(access.permissions(Some(MEMBER), private), [Join, MoveUsers]);
        assert_eq!(with(&[joins, manages]).permissions(Some(MEMBER), private), [Join]);
    }

    #[test]
    fn restricted_channels_only_limit_who_gets_in() {
        use Permission::MoveUsers;
        const INNER: ChannelId = 3;
        const INNERMOST: ChannelId = 4;
        let (outer, inner, innermost) = (Some(PRIVATE), Some(INNER), Some(INNERMOST));
        let joins = rule(Subject::Group(MEMBERS), outer, Join, true);
        let with = |rules: &[Rule], inner_restricted| {
            let mut access = access(rules);
            let channel = access.channels.get_mut(&PRIVATE).unwrap();
            (channel.inherit, channel.restricted) = (true, true);
            let channel = channel.clone();
            for (id, parent, restricted) in
                [(INNER, PRIVATE, inner_restricted), (INNERMOST, INNER, false)]
            {
                let parent = Some(parent);
                access.channels.insert(id, StoredChannel { parent, restricted, ..channel.clone() });
            }
            access
        };
        // Everybody may join on the whole server, which does not count here.
        let open = with(&[joins], false);
        for place in [outer, inner, innermost] {
            assert!(open.can(Some(MEMBER), Join, place));
            assert!(!open.can(Some(ADMIN), Join, place) && !open.can(None, Join, place));
            // Whoever is inside may do what is allowed elsewhere.
            assert!(open.can(None, Speak, place) && open.can(Some(ADMIN), Speak, place));
        }
        assert!(open.can(None, Join, Some(LOBBY)));
        assert_eq!(open.exceptions(Some(MEMBER)), [], "all as on the whole server");
        // One inside another opens only for its own.
        let nested = with(&[joins], true);
        assert!(nested.can(Some(MEMBER), Join, outer));
        assert!(!nested.can(Some(MEMBER), Join, inner));
        assert!(!nested.can(Some(MEMBER), Join, innermost));
        // Denied is denied.
        for place in [None, outer] {
            let denied = rule(Subject::Account(MEMBER), place, Join, false);
            assert!(!with(&[joins, denied], false).can(Some(MEMBER), Join, inner));
        }
        // Moving people goes with getting in.
        let mover = rule(Subject::Everyone, None, MoveUsers, true);
        let access = with(&[joins, mover], false);
        for place in [outer, innermost] {
            assert!(access.may_move(Some(MEMBER), None, Some(LOBBY), place));
            assert!(access.may_move(Some(MEMBER), None, place, Some(LOBBY)));
            assert!(!access.may_move(Some(ADMIN), None, Some(LOBBY), place));
        }
        // Administrators need nothing for it.
        let makes = rule(Subject::Group(ADMINS), None, ManagePermissions, true);
        let access = with(&[makes, mover], true);
        assert!(access.may_move(Some(ADMIN), Some(ADMIN), Some(LOBBY), innermost));
    }

    #[test]
    fn a_password_leads_in_where_no_rule_does() {
        use Permission::MoveUsers;
        const INNER: ChannelId = 3;
        let with = |rules: &[Rule], outer: Option<&str>, inner: Option<Option<&str>>| {
            let mut access = access(rules);
            let channel = access.channels.get_mut(&PRIVATE).unwrap();
            (channel.inherit, channel.restricted) = (true, true);
            channel.password_hash = outer.map(Into::into);
            let inner = StoredChannel {
                parent: Some(PRIVATE),
                restricted: inner.is_some(),
                password_hash: inner.flatten().map(Into::into),
                ..channel.clone()
            };
            access.channels.insert(INNER, inner);
            access
        };
        let (outer, inner) = (Some(PRIVATE), Some(INNER));
        let opened = |id, hash: &str| Opened::from([(id, hash.to_owned())]);
        let knows = opened(PRIVATE, "one");
        let member = Visitor { account: Some(MEMBER), opened: Some(&knows) };

        // It also opens what is inside. Nobody else gets in, and another password does not count.
        let access = with(&[], Some("one"), None);
        for place in [outer, inner] {
            assert!(access.can(member, Join, place));
            assert!(access.can(Visitor { account: None, ..member }, Join, place), "guests too");
            assert!(!access.can(Some(MEMBER), Join, place));
            assert!(!with(&[], Some("two"), None).can(member, Join, place));
            assert!(!with(&[], None, None).can(member, Join, place));
            assert_eq!(access.password_for(place.unwrap()), Some((PRIVATE, "one")));
        }
        assert_eq!(access.password_for(LOBBY), None);
        assert_eq!(access.exceptions(member), []);
        // Not into one that has its own, or nothing but groups.
        for own in [None, Some("other")] {
            let access = with(&[], Some("one"), Some(own));
            assert!(access.can(member, Join, outer) && !access.can(member, Join, inner));
            assert_eq!(access.password_for(INNER), own.map(|hash| (INNER, hash)));
        }
        let knows_inner = opened(INNER, "other");
        let access = with(&[], None, Some(Some("other")));
        let inside = Visitor { opened: Some(&knows_inner), ..member };
        assert!(access.can(inside, Join, inner) && !access.can(inside, Join, outer));

        // Denied is denied, here and further up.
        for place in [None, outer] {
            let denied = rule(Subject::Account(MEMBER), place, Join, false);
            assert!(!with(&[denied], Some("one"), None).can(member, Join, inner));
        }
        // Moving people goes with getting in, and nothing else comes along.
        let mover = rule(Subject::Everyone, None, MoveUsers, true);
        let access = with(&[mover], Some("one"), None);
        for (from, to) in [(Some(LOBBY), inner), (inner, Some(LOBBY))] {
            assert!(access.may_move(member, None, from, to));
            assert!(!access.may_move(Some(MEMBER), None, from, to));
        }
        assert!(!with(&[], Some("one"), None).may_move(member, None, Some(LOBBY), outer));
    }

    #[test]
    fn administrators_get_into_every_channel() {
        let makes = rule(Subject::Group(ADMINS), None, ManagePermissions, true);
        let closed = [
            rule(Subject::Everyone, None, Join, false),
            rule(Subject::Everyone, Some(PRIVATE), Join, false),
        ];
        let mut open = access(&closed);
        assert!(!open.can(Some(ADMIN), Join, Some(LOBBY)));
        open.rules.push(makes);
        for place in [None, Some(LOBBY), Some(PRIVATE)] {
            assert_eq!(open.decide(Some(ADMIN), Join, place), Some(&makes));
            assert!(!open.can(Some(MEMBER), Join, place) && !open.can(None, Join, place));
        }
        // There they may do what they may do elsewhere, but nothing that is denied.
        assert!(open.can(Some(ADMIN), Speak, Some(PRIVATE)));
        assert!(!open.can(Some(MEMBER), Speak, Some(PRIVATE)));
        open.rules.push(rule(Subject::Everyone, Some(PRIVATE), Speak, false));
        assert!(!open.can(Some(ADMIN), Speak, Some(PRIVATE)));
        // Without that right they are like everybody else.
        open.rules.push(rule(Subject::Account(ADMIN), None, ManagePermissions, false));
        assert!(!open.can(Some(ADMIN), Join, Some(PRIVATE)));
        open.rules.push(rule(Subject::Everyone, None, ManagePermissions, true));
        assert!(!open.can(None, Join, Some(PRIVATE)), "guests are no administrators");
    }

    #[test]
    fn bans() {
        let mut access = access(&[]);
        let ip: IpAddr = "192.0.2.7".parse().unwrap();
        let ban = Ban {
            id: 1,
            name: "Member".into(),
            account_id: Some(MEMBER),
            ip: Some(ip_key(ip)),
            reason: String::new(),
            expires_at: None,
        };
        access.bans = vec![ban.clone()];
        assert!(access.ban(Some(MEMBER), None).is_some());
        assert!(access.ban(None, Some(ip)).is_some(), "must not come back as a guest");
        assert!(access.ban(Some(ADMIN), Some(ip)).is_none(), "others at the same address");
        assert!(access.ban(None, Some("192.0.2.8".parse().unwrap())).is_none());

        access.bans = vec![Ban { expires_at: Some(now() - 1), ..ban }];
        assert!(access.ban(Some(MEMBER), Some(ip)).is_none());
    }

    #[test]
    fn names_that_look_the_same_belong_to_one() {
        const PROFILE: AccountId = 3;
        let mut access = access(&[]);
        access.accounts.get_mut(&MEMBER).unwrap().name = "Jörg".into();
        let mut profile = access.accounts[&MEMBER].clone();
        profile.public_key = Some(vec![1; 32]);
        profile.groups.clear();
        profile.name = "Jo\u{308}rg".into();
        access.accounts.insert(PROFILE, profile);
        let (mine, theirs) = ("Jörg", "Jo\u{308}rg");
        // Somebody without rights has to choose another one.
        assert!(access.name_reserved(theirs, Some(PROFILE)) && access.name_reserved(theirs, None));
        assert!(access.names_clash((Some(MEMBER), mine), (Some(PROFILE), theirs)));
        assert_eq!(access.account_named("JO\u{308}RG"), Some(MEMBER));

        // Both have theirs reserved, from before they counted as the same: nobody is locked out.
        access.accounts.get_mut(&PROFILE).unwrap().groups.insert(ADMINS);
        assert!(!access.name_reserved(theirs, Some(PROFILE)));
        assert!(!access.name_reserved(mine, Some(MEMBER)));
        assert!(!access.names_clash((Some(MEMBER), mine), (Some(PROFILE), theirs)));
        // But only in their own spelling, and not twice at once in the same.
        assert!(access.name_reserved(mine, Some(PROFILE)));
        assert!(access.names_clash((Some(MEMBER), mine), (Some(PROFILE), mine)));
        // The same for accounts with a password, which are found by their name.
        access.accounts.get_mut(&PROFILE).unwrap().public_key = None;
        assert_eq!(access.account_named(mine), Some(MEMBER));
        assert_eq!(access.account_named(theirs), Some(PROFILE));
    }

    #[test]
    fn only_icons_in_use_are_looked_for() {
        let mut access = access(&[]);
        access.channels.get_mut(&LOBBY).unwrap().icon = Some("a".into());
        access.group_icons.insert(ADMINS, "b".into());
        let asked = ["b", "", "x", "a", "b", "a"].map(String::from);
        assert_eq!(access.icons_in_use(&asked), BTreeSet::from(["a", "b"]));
        assert!(access.icons_in_use(&[]).is_empty());
    }

    #[test]
    fn addresses() {
        let key = |ip: &str| ip_key(ip.parse().unwrap());
        assert_eq!(key("::ffff:192.0.2.7"), "192.0.2.7");
        assert_eq!(key("2001:db8:1:2:3:4:5:6"), key("2001:db8:1:2::1"));
        assert_ne!(key("2001:db8:1:2::1"), key("2001:db8:1:3::1"));
    }
}

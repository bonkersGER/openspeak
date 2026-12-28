//! Who is connected and in which channel. Every change is applied, broadcast and
//! passed to the media plane under one lock, so all clients see the same order.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::net::IpAddr;
use std::sync::{Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant};

use openspeak_media::{MediaHandle, Route, Whisper};
use openspeak_protocol::{
    AccountId, CAMERA, Channel, ChannelId, ChannelPermissions, ErrorCode, MAX_VIEWS, MAX_WATCHED,
    PRIORITY, PRIORITY_SPEECH, Permission, SCREEN_SOUND_SLOTS, ServerMessage, SessionId, User,
};
use tokio::sync::mpsc;

use crate::access::{self, Access, Ban, Opened, Rate, Visitor, ip_key};
use crate::metrics::Counts;
use crate::refusal::{DENIED, Refusal, refuse};
use crate::relay::{Holder, Relay};
use crate::text::{clean_file_name, clean_message, name_key, plain_spaces, valid_name};

/// Messages a client may have outstanding before it is considered stuck.
pub const OUTBOX_CAPACITY: usize = 256;
/// Ids from here on are temporary channels, smaller ones come from the database.
const FIRST_TEMPORARY: ChannelId = 1 << 31;

/// People and channels somebody may whisper to at once.
const MAX_WHISPER_TARGETS: usize = 64;

/// The last quarter of the places is not for addresses with this many connections, so that one
/// person with a script cannot take them all. Not a limit for every address: a whole party may
/// come through one router.
const CROWD: usize = 5;

/// Files somebody has offered and that can still be accepted or are being sent. The oldest one
/// is withdrawn when there are more.
const MAX_OFFERS: usize = 64;

/// Changes everybody is told about, such as muting or sharing a screen: more would flood all
/// others, so whoever goes beyond is disconnected. People toggle a few times; scripts more.
pub const CHANGE_RATE: Rate = Rate { count: 20, seconds: 10 };
/// How often one person may accept the same file. Every time makes the sender's client connect.
const ACCEPT_RATE: Rate = Rate { count: 5, seconds: 20 };
const TOO_MANY_ACCEPTS: Refusal =
    refuse(ErrorCode::InvalidRequest, "you have accepted this file too often, wait a moment");
const TOO_MANY_CHANGES: Refusal =
    refuse(ErrorCode::Flooding, "too many changes in a short time, disconnected");
const TOO_MANY_CHANNEL_CHANGES: Refusal = refuse(
    ErrorCode::TooManyChannelChanges,
    "you are changing channels too quickly, wait a moment",
);
const PASSWORD_NEEDED: Refusal =
    refuse(ErrorCode::ChannelPassword, "this channel needs a password");
const MOVE_NEEDS_PASSWORD: Refusal = refuse(
    ErrorCode::PermissionDenied,
    "enter the password of this channel before you move people there or away",
);
const MOVE_IGNORES_PASSWORD: Refusal = refuse(
    ErrorCode::PermissionDenied,
    "you only get into this channel with its password, so you can move people there or away only in \
     OpenSpeak itself",
);
/// `Kicked`, as clients do not connect again after it. Two computers with the same profile would
/// otherwise throw each other out for ever.
const REPLACED: Refusal =
    refuse(ErrorCode::Kicked, "you have connected again, maybe on another computer");
/// `Kicked` as well: trying again with the old password would only fail.
const LOGIN_CHANGED: Refusal =
    refuse(ErrorCode::Kicked, "the password or the authenticator app of this account has changed");
const UNKNOWN_CHANNEL: Refusal = refuse(ErrorCode::UnknownChannel, "no such channel");
const UNKNOWN_USER: Refusal = refuse(ErrorCode::NotFound, "this user is not connected any more");
const UNKNOWN_OFFER: Refusal = refuse(ErrorCode::NotFound, "this file is not offered any more");

/// Who gets one of the places.
#[derive(Debug, Clone, Copy)]
pub struct Places {
    /// How many may be connected at once, unless the database says something else.
    pub users: usize,
    /// How often one person may be, each time with another name. 0 for no limit.
    pub per_person: usize,
    /// How many may be from one address, besides accounts with a password and bots. 0 for no
    /// limit but the one of [`CROWD`].
    pub per_address: usize,
}

pub struct Hub {
    server_name: String,
    places: Places,
    max_screen_kbps: u32,
    media: MediaHandle,
    /// Without it, files cannot be sent.
    relay: Option<Relay>,
    state: Mutex<State>,
}

struct State {
    access: Access,
    temporary: BTreeMap<ChannelId, Temporary>,
    /// Rules or temporary channels are different, so everybody's permissions may be as well.
    stale: bool,
    next_temporary: ChannelId,
    last_session: SessionId,
    sessions: HashMap<SessionId, Session>,
    /// Only those that may still matter.
    spent: HashMap<Who, Spent>,
    last_offer: u32,
    offers: BTreeMap<u32, Offer>,
}

/// A file somebody wants to send. The file itself never reaches the server.
/// What a client offers to send.
pub struct OfferedFile<'a> {
    pub name: &'a str,
    pub size: u64,
    pub token: u32,
    /// A folder with everything in it, `size` being all of it.
    pub folder: bool,
}

struct Offer {
    from: SessionId,
    /// Who may accept it: those it was offered to at that time.
    recipients: BTreeSet<SessionId>,
    /// Who has accepted it, and may therefore exchange signals with the sender.
    /// With the time until which their attempts count, see ACCEPT_RATE.
    accepted: BTreeMap<SessionId, Instant>,
    /// Withdrawn: nobody can accept it any more, but running transfers go on.
    cancelled: bool,
}

#[derive(Clone)]
struct Temporary {
    name: String,
    /// The stored channel it is in, whose permissions it has. Server-wide ones if missing.
    parent: Option<ChannelId>,
    /// The Argon2id hash of its own password, if it has one. That is needed in addition.
    password_hash: Option<String>,
}

impl Temporary {
    /// Whether this visitor needs no password any more, or never did.
    fn open_to(&self, access: &Access, id: ChannelId, who: Visitor) -> bool {
        self.password_hash.as_ref().is_none_or(|hash| {
            access.administrator(who.account)
                || who.opened.is_some_and(|opened| opened.get(&id) == Some(hash))
        })
    }

    /// What clients are told, see [`Access::exceptions`].
    fn exception(
        &self,
        access: &Access,
        id: ChannelId,
        who: Visitor,
        server: &[Permission],
    ) -> Option<ChannelPermissions> {
        let open = self.open_to(access, id, who);
        let mut permissions = access.permissions(who, self.parent);
        permissions.retain(|p| p.per_channel() && (open || !access::entering(*p)));
        access::different(server, id, permissions)
    }
}

struct Session {
    user: User,
    ip: IpAddr,
    /// Which password of the account they logged in with. None for profiles, bots and guests.
    password_version: Option<i32>,
    /// The last `Permissions` message, to send only changes.
    permissions: Option<ServerMessage>,
    /// What the user asked for; `State::route` leaves out whatever is not allowed.
    whisper: Option<Whisper>,
    /// Whose screen they see. Always somebody who is sharing in the same channel. Webcams are
    /// ids with [`CAMERA`].
    /// In the order asked for, at most [`MAX_WATCHED`].
    watching: Vec<SessionId>,
    /// Whether they want the sound of the screens they watch. Older clients do not.
    watch_sound: bool,
    /// Where they were before they were moved to the AFK channel. Forgotten when they move.
    back_to: Option<ChannelId>,
    /// The channels whose password they have entered.
    opened: Opened,
    /// The last `Watchers` message, to send only changes.
    watchers: Vec<SessionId>,
    camera_watchers: Vec<SessionId>,
    watchers_h264: bool,
    /// Whether the client can show screens in H.264.
    h264: bool,
    /// Dropping this ends the connection.
    outbox: mpsc::Sender<ServerMessage>,
}

/// Somebody, however often they are connected.
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
enum Who {
    Account(AccountId),
    /// The fingerprint of a profile, on a server without a database.
    Profile(String),
    Session(SessionId),
}

impl Who {
    fn of(user: &User) -> Self {
        match (user.account_id, &user.fingerprint) {
            (Some(id), _) => Self::Account(id),
            (None, Some(fingerprint)) => Self::Profile(fingerprint.clone()),
            (None, None) => Self::Session(user.session_id),
        }
    }
}

/// What somebody has used of the limits against flooding. All their connections share it, and it
/// outlives them, or connecting again would be a way around the limits.
#[derive(Clone, Copy)]
struct Spent {
    /// When all text messages sent so far are paid off, see `Rate`.
    messages_until: Instant,
    /// The same for changes of the channel.
    channels_until: Instant,
    /// The same for changes everybody is told about, see [`CHANGE_RATE`].
    changes_until: Instant,
}

impl Spent {
    fn nothing(now: Instant) -> Self {
        Self { messages_until: now, channels_until: now, changes_until: now }
    }

    fn matters(&self, now: Instant) -> bool {
        [self.messages_until, self.channels_until, self.changes_until].iter().any(|t| *t > now)
    }
}

/// Somebody connected, for moderation.
#[derive(Debug, Clone)]
pub struct Person {
    pub nickname: String,
    pub account_id: Option<AccountId>,
    pub ip: IpAddr,
}

/// Somebody about to be moved by somebody else, for the audit log.
#[derive(Debug, Clone)]
pub struct Move {
    pub name: String,
    pub account_id: Option<AccountId>,
    /// Names, as temporary channels are not stored.
    pub from: String,
    pub to: String,
    /// Where the permissions of the two channels come from, see [`place_of`].
    pub from_place: Option<ChannelId>,
    pub to_place: Option<ChannelId>,
    /// What the mover has opened, which counts as well.
    pub opened: Opened,
}

/// Who moves somebody: an account that need not be connected, such as in the web interface, or the
/// one of a connection, for which also counts what that has opened with a password.
#[derive(Debug, Clone, Copy)]
pub struct Mover {
    pub account: Option<AccountId>,
    pub session: Option<SessionId>,
}

impl Hub {
    pub fn new(
        server_name: String,
        places: Places,
        max_screen_kbps: u32,
        access: Access,
        media: MediaHandle,
        relay: Option<Relay>,
    ) -> Self {
        assert!(!access.channels.is_empty(), "at least one channel is needed");
        let state = State {
            access,
            temporary: BTreeMap::new(),
            stale: false,
            next_temporary: FIRST_TEMPORARY,
            // The marks in packets of voice are not the number of anybody: browsers name all sources of
            // a packet without their order.
            last_session: PRIORITY,
            sessions: HashMap::new(),
            spent: HashMap::new(),
            last_offer: 0,
            offers: BTreeMap::new(),
        };
        Self { server_name, places, max_screen_kbps, media, relay, state: Mutex::new(state) }
    }

    /// The most a shared screen may use now, in kbit/s. 0 if screens cannot be shared.
    pub fn max_screen_kbps(&self) -> u32 {
        self.lock().max_screen_kbps(self.max_screen_kbps)
    }

    pub fn media(&self) -> &MediaHandle {
        &self.media
    }

    pub fn counts(&self) -> Counts {
        let state = self.lock();
        let bots = state.sessions.values().filter(|s| s.user.bot).count();
        Counts {
            people: state.sessions.len() - bots,
            bots,
            sharing: state.sessions.values().filter(|s| s.user.sharing).count(),
            channels: state.access.channels.len() + state.temporary.len(),
        }
    }

    /// What clients see that look for a server: its name and how many people are there.
    pub fn name_and_people(&self) -> (String, usize) {
        let state = self.lock();
        let people = state.sessions.values().filter(|s| !s.user.bot).count();
        (state.server_name(&self.server_name), people)
    }

    /// The address everybody seems to come from, see [`shared`].
    pub fn one_address(&self) -> Option<IpAddr> {
        shared(self.lock().sessions.values().filter(|s| !s.user.bot).map(|s| s.ip))
    }

    pub fn relayed_bytes(&self) -> u64 {
        self.relay.as_ref().map_or(0, Relay::relayed_bytes)
    }

    /// Looks something up in the current permissions, accounts and channels.
    pub fn with_access<T>(&self, read: impl FnOnce(&Access) -> T) -> T {
        read(&self.lock().access)
    }

    /// Name of the server, how many users fit, the channels and who is in them.
    pub fn overview(&self) -> (String, usize, Vec<Channel>, Vec<User>) {
        let state = self.lock();
        let mut users: Vec<_> = state.sessions.values().map(|s| s.user.clone()).collect();
        users.sort_by_key(|u| u.session_id);
        (
            state.server_name(&self.server_name),
            state.max_users(self.places.users),
            state.channels(),
            users,
        )
    }

    pub fn person(&self, id: SessionId) -> Result<Person, Refusal> {
        let state = self.lock();
        let session = state.sessions.get(&id).ok_or(UNKNOWN_USER)?;
        Ok(Person {
            nickname: session.user.nickname.clone(),
            account_id: session.user.account_id,
            ip: session.ip,
        })
    }

    /// Whether somebody could log in like this now, before anything about them is stored. The
    /// login checks the same again.
    pub fn may_enter(
        &self,
        nickname: &str,
        account_id: Option<AccountId>,
        ip: IpAddr,
    ) -> Result<(), Refusal> {
        let state = self.lock();
        // Somebody new gets an account of their own, and banned addresses only keep out those
        // without one.
        if let Some(reason) = account_id.and_then(|id| unwelcome(&state.access, Some(id), Some(ip)))
        {
            return Err(reason);
        }
        let former = state.former(nickname, account_id, None);
        self.admit(&state, nickname, account_id, None, ip, former)
    }

    /// The session `former` ends if this one begins, and is not in the way.
    fn admit(
        &self,
        state: &State,
        nickname: &str,
        account_id: Option<AccountId>,
        fingerprint: Option<&str>,
        ip: IpAddr,
        former: Option<SessionId>,
    ) -> Result<(), Refusal> {
        let others = || state.sessions.values().filter(|s| Some(s.user.session_id) != former);
        let count = others().count();
        let account = account_id.and_then(|id| state.access.accounts.get(&id));
        if !valid_name(nickname) {
            return Err(refuse(
                ErrorCode::InvalidNickname,
                "nicknames have 1 to 32 printable characters",
            ));
        }
        let max_users = state.max_users(self.places.users);
        if count >= max_users {
            return Err(refuse(ErrorCode::ServerFull, "the server is full"));
        }
        let Places { per_person, per_address, .. } = self.places;
        let mine = others().filter(|s| same_person(&s.user, account_id, fingerprint)).count();
        if per_person > 0 && mine >= per_person {
            return Err(refuse(
                ErrorCode::ServerFull,
                "you are connected too many times already, with other names",
            ));
        }
        // Accounts with a password or a key were made by somebody in charge. This computer is
        // not limited, as for logins.
        let known = account.is_some_and(|a| !a.profile());
        if !known && !ip.to_canonical().is_loopback() {
            let address = ip_key(ip);
            let same = others().filter(|s| ip_key(s.ip) == address).count();
            if per_address > 0 && same >= per_address {
                return Err(refuse(
                    ErrorCode::ServerFull,
                    "too many are connected from your address already",
                ));
            }
            if count >= max_users - max_users / 4 && same >= CROWD {
                return Err(refuse(
                    ErrorCode::ServerFull,
                    "the last places are not for addresses with many connections",
                ));
            }
        }
        let me = (account_id, nickname);
        let clash = |user: &User| state.access.names_clash(me, (user.account_id, &user.nickname));
        if others().any(|s| clash(&s.user)) {
            return Err(refuse(ErrorCode::NicknameInUse, "this nickname is already in use"));
        }
        Ok(())
    }

    /// Admits somebody whose password or key has been checked, and queues their `Welcome`.
    /// With an account, its name replaces `nickname`. Whoever is still connected, as the server has
    /// not noticed yet that their line broke, is so only once afterwards. `password_version` tells
    /// which password of the account was checked, if it was one.
    pub fn login(
        &self,
        nickname: &str,
        account_id: Option<AccountId>,
        password_version: Option<i32>,
        fingerprint: Option<String>,
        ip: IpAddr,
        outbox: mpsc::Sender<ServerMessage>,
    ) -> Result<SessionId, Refusal> {
        let mut state = self.lock();
        let account = account_id.and_then(|id| state.access.accounts.get(&id));
        let bot = account.is_some_and(|a| a.bot);
        let admin = state.access.administrator(account_id);
        let badges = state.access.badges(account_id);
        let nickname = plain_spaces(account.map_or(nickname, |account| &account.name));
        if let Some(reason) = unwelcome(&state.access, account_id, Some(ip)) {
            return Err(reason);
        }
        // It may have changed while the old one was checked.
        if login_changed(&state.access, account_id, password_version) {
            return Err(LOGIN_CHANGED);
        }
        let former = state.former(&nickname, account_id, fingerprint.as_deref());
        self.admit(&state, &nickname, account_id, fingerprint.as_deref(), ip, former)?;
        // Connecting again does not help against a moderator.
        let silenced = state.access.silenced(account_id);
        if let Some(old) = former {
            if let Some(session) = state.sessions.get(&old) {
                let _ = session.outbox.try_send(ServerMessage::Error {
                    code: REPLACED.code,
                    message: REPLACED.message.into_owned(),
                    client: None,
                });
            }
            // Unlike for somebody thrown out, files on their way go on.
            self.drop_session(&mut state, old);
        }
        state.last_session += 1;
        let id = state.last_session;
        let user = User {
            session_id: id,
            nickname,
            account_id,
            fingerprint,
            channel_id: state.default_channel(),
            muted: false,
            deafened: false,
            sharing: false,
            camera: false,
            away: false,
            bot,
            silenced,
            admin,
            badges,
        };
        let now = Instant::now();
        state.spent.retain(|_, spent| spent.matters(now));
        // Whoever comes back after their line broke goes back to their channel at once.
        let rate = state.access.channel_rate();
        if let Some(spent) = state.spent.get_mut(&Who::of(&user)) {
            leave_one(&mut spent.channels_until, rate);
        }
        self.broadcast(&mut state, &ServerMessage::UserJoined { user: user.clone() });
        let session = Session {
            user,
            ip,
            password_version,
            whisper: None,
            watching: Vec::new(),
            watch_sound: false,
            back_to: None,
            opened: Opened::new(),
            watchers: Vec::new(),
            camera_watchers: Vec::new(),
            watchers_h264: true,
            h264: false,
            permissions: None,
            outbox: outbox.clone(),
        };
        self.media.set_route(id, state.route(&session, self.max_screen_kbps));
        if let Some(relay) = &self.relay {
            relay.returned(holder(id, &session));
        }
        let max_screen_kbps = state.screen_kbps_of(account_id, self.max_screen_kbps);
        state.sessions.insert(id, session);

        let mut users: Vec<_> = state.sessions.values().map(|s| s.user.clone()).collect();
        users.sort_by_key(|u| u.session_id);
        let _ = outbox.try_send(ServerMessage::Welcome {
            session_id: id,
            server_name: state.server_name(&self.server_name),
            channels: state.channels(),
            users,
            max_screen_kbps,
            files: self.relay.is_some(),
            max_watched: MAX_WATCHED as u32,
            screen_sound: true,
            max_views: if self.max_screen_kbps == 0 { 0 } else { MAX_VIEWS as u32 },
            screen_sound_slots: if self.max_screen_kbps == 0 {
                0
            } else {
                SCREEN_SOUND_SLOTS as u32
            },
            ping: true,
            temporary_passwords: true,
        });
        self.settle(&mut state);
        Ok(id)
    }

    /// Whether the client can show screens in H.264, as it said when logging in.
    pub fn set_h264(&self, id: SessionId, h264: bool) {
        let mut state = self.lock();
        if let Some(session) = state.sessions.get_mut(&id) {
            session.h264 = h264;
        }
        self.settle(&mut state);
    }

    pub fn join(&self, id: SessionId, channel_id: ChannelId) -> Result<(), Refusal> {
        let mut state = self.lock();
        if !state.has_channel(channel_id) {
            return Err(UNKNOWN_CHANNEL);
        }
        if !state.can(id, Permission::Join, Some(channel_id)) {
            return Err(state.lock_on(id, channel_id).map_or(DENIED, |_| PASSWORD_NEEDED));
        }
        let session = state.sessions.get(&id).ok_or(UNKNOWN_USER)?;
        if session.user.channel_id == channel_id {
            return Ok(());
        }
        let rate = state.access.channel_rate();
        if !allow(&mut state.spent(id)?.channels_until, rate) {
            return Err(TOO_MANY_CHANNEL_CHANGES);
        }
        self.place(&mut state, id, channel_id);
        self.settle(&mut state);
        Ok(())
    }

    /// See [`State::lock_on`].
    pub fn lock_on(&self, id: SessionId, channel_id: ChannelId) -> Option<(ChannelId, String)> {
        self.lock().lock_on(id, channel_id)
    }

    /// Lets somebody into the channel, and those inside it, whose password with this hash they
    /// have entered, until it changes. Nothing happens if it has changed already.
    pub fn open(&self, id: SessionId, channel_id: ChannelId, hash: String) {
        let mut state = self.lock();
        let state = &mut *state;
        let current = password_hash(&state.access, &state.temporary, channel_id);
        if current != Some(&hash) {
            return;
        }
        let Some(session) = state.sessions.get_mut(&id) else { return };
        session.opened.insert(channel_id, hash);
        // Tells them again what they may do, which is more now.
        session.permissions = None;
        self.settle(state);
    }

    /// Whether `by` may move somebody to a channel, see [`Access::may_move`], and what to record
    /// of it. Nothing for those who move themselves, which is like joining, or who are there
    /// already.
    pub fn check_move(
        &self,
        by: Mover,
        id: SessionId,
        channel_id: ChannelId,
    ) -> Result<Option<Move>, Refusal> {
        let state = self.lock();
        let user = state.may_move(by, id, channel_id)?;
        if user.account_id == by.account || user.channel_id == channel_id {
            return Ok(None);
        }
        Ok(Some(Move {
            name: user.nickname.clone(),
            account_id: user.account_id,
            from: state.channel_name(user.channel_id),
            to: state.channel_name(channel_id),
            from_place: place_of(&state.temporary, user.channel_id),
            to_place: place_of(&state.temporary, channel_id),
            opened: state.opened_by(by).cloned().unwrap_or_default(),
        }))
    }

    /// Moves somebody. Checks the same as [`Self::check_move`], as something may have changed since.
    pub fn move_user(
        &self,
        by: Mover,
        id: SessionId,
        channel_id: ChannelId,
    ) -> Result<(), Refusal> {
        let mut state = self.lock();
        state.may_move(by, id, channel_id)?;
        self.place(&mut state, id, channel_id);
        self.settle(&mut state);
        Ok(())
    }

    /// Whether somebody may create such a channel now. That counts as changing the channel, as
    /// they go there.
    pub fn allow_temporary_channel(
        &self,
        by: SessionId,
        name: &str,
        parent: Option<ChannelId>,
    ) -> Result<(), Refusal> {
        let mut state = self.lock();
        state.check_temporary(by, name, parent)?;
        let rate = state.access.channel_rate();
        if !allow(&mut state.spent(by)?.channels_until, rate) {
            return Err(TOO_MANY_CHANNEL_CHANGES);
        }
        Ok(())
    }

    /// The creator moves into the channel, which exists until the last user leaves.
    /// In a `parent` they have to be allowed to join. Once [`Self::allow_temporary_channel`] has
    /// agreed; looks at the rest again, as it may have changed since.
    pub fn create_temporary_channel(
        &self,
        by: SessionId,
        name: &str,
        parent: Option<ChannelId>,
        password_hash: Option<String>,
    ) -> Result<(), Refusal> {
        let mut state = self.lock();
        state.check_temporary(by, name, parent)?;
        let id = state.next_temporary;
        state.next_temporary = id.checked_add(1).unwrap_or(FIRST_TEMPORARY);
        // Whoever has chosen the password knows it.
        if let (Some(hash), Some(session)) = (&password_hash, state.sessions.get_mut(&by)) {
            session.opened.insert(id, hash.clone());
        }
        let name = name.trim().to_owned();
        state.temporary.insert(id, Temporary { name, parent, password_hash });
        state.stale = true;
        let channel = temporary_channel(&state.access, id, &state.temporary[&id]);
        self.broadcast(&mut state, &ServerMessage::ChannelCreated { channel });
        self.place(&mut state, by, id);
        self.settle(&mut state);
        Ok(())
    }

    /// Returns false if `id` is not a temporary channel.
    pub fn delete_temporary_channel(&self, by: SessionId, id: ChannelId) -> Result<bool, Refusal> {
        let mut state = self.lock();
        if !state.temporary.contains_key(&id) {
            return Ok(false);
        }
        if !state.can(by, Permission::ManageChannels, Some(id)) {
            return Err(DENIED);
        }
        self.evacuate(&mut state, |s| s.user.channel_id == id);
        self.settle(&mut state);
        Ok(true)
    }

    pub fn set_state(&self, id: SessionId, muted: bool, deafened: bool, away: bool) {
        let mut state = self.lock();
        let Some(session) = state.sessions.get_mut(&id) else { return };
        let user = &mut session.user;
        // A program is never away from its keyboard.
        let away = away && !user.bot;
        if (user.muted, user.deafened, user.away) == (muted, deafened, away) {
            return;
        }
        if !self.allow_change(&mut state, id) {
            return;
        }
        let Some(user) = state.sessions.get_mut(&id).map(|s| &mut s.user) else { return };
        let was_away = std::mem::replace(&mut user.away, away);
        (user.muted, user.deafened) = (muted, deafened);
        self.update_route(&state, id);
        let message = ServerMessage::UserState { session_id: id, muted, deafened, away };
        self.broadcast(&mut state, &message);
        match (was_away, away) {
            (false, true) => self.send_away(&mut state, id),
            (true, false) => self.bring_back(&mut state, id),
            _ => {}
        }
        self.settle(&mut state);
    }

    /// To the AFK channel, if there is one. Not while sharing the screen: whoever shows it to
    /// others is not really gone.
    fn send_away(&self, state: &mut State, id: SessionId) {
        let Some(afk) = state.access.afk_channel() else { return };
        let Some(user) = state.sessions.get(&id).map(|s| &s.user) else { return };
        if user.channel_id == afk || user.sharing || user.camera {
            return;
        }
        let from = user.channel_id;
        self.place(state, id, afk);
        if let Some(session) = state.sessions.get_mut(&id) {
            session.back_to = Some(from);
        }
    }

    /// Back to where `send_away` took them from, unless they have moved since, the channel is
    /// gone, or they may not join it any more.
    fn bring_back(&self, state: &mut State, id: SessionId) {
        let Some(to) = state.sessions.get_mut(&id).and_then(|s| s.back_to.take()) else { return };
        if state.has_channel(to) && state.can(id, Permission::Join, Some(to)) {
            self.place(state, id, to);
        }
    }

    /// Chooses who hears voice that is marked with `whisper`. People who have just left are
    /// no mistake of the user and only ignored.
    pub fn set_whisper(
        &self,
        id: SessionId,
        whisper: u32,
        sessions: Vec<SessionId>,
        channels: Vec<ChannelId>,
    ) -> Result<(), Refusal> {
        let mut state = self.lock();
        let empty = sessions.is_empty() && channels.is_empty();
        let result = if sessions.len() + channels.len() > MAX_WHISPER_TARGETS {
            Err(refuse(ErrorCode::InvalidRequest, "this is too many to whisper to"))
        } else if whisper == PRIORITY_SPEECH && !empty {
            Err(refuse(ErrorCode::InvalidRequest, "this id marks speaking with priority"))
        } else if !sessions.is_empty() && !state.can(id, Permission::Whisper, None)
            || channels.iter().any(|c| !state.can(id, Permission::Whisper, Some(*c)))
        {
            Err(DENIED)
        } else {
            Ok(())
        };
        // Whoever was chosen before must not hear what is meant for others.
        let accepted = result.is_ok() && !empty;
        let Some(session) = state.sessions.get_mut(&id) else { return Ok(()) };
        session.whisper = accepted.then_some(Whisper { id: whisper, sessions, channels });
        self.update_route(&state, id);
        result
    }

    pub fn set_sharing(&self, id: SessionId, sharing: bool) -> Result<(), Refusal> {
        let mut state = self.lock();
        let Some(user) = state.sessions.get(&id).map(|s| &s.user) else { return Ok(()) };
        if sharing
            && (self.max_screen_kbps == 0
                || user.bot
                || !state.can(id, Permission::ShareScreen, Some(user.channel_id)))
        {
            return Err(DENIED);
        }
        if user.sharing != sharing && !self.allow_change(&mut state, id) {
            return Ok(());
        }
        self.change_sharing(&mut state, id, sharing);
        self.settle(&mut state);
        Ok(())
    }

    pub fn set_camera(&self, id: SessionId, camera: bool) -> Result<(), Refusal> {
        let mut state = self.lock();
        let Some(user) = state.sessions.get(&id).map(|s| &s.user) else { return Ok(()) };
        if camera
            && (self.max_screen_kbps == 0
                || user.bot
                || !state.can(id, Permission::Webcam, Some(user.channel_id)))
        {
            return Err(DENIED);
        }
        if user.camera != camera && !self.allow_change(&mut state, id) {
            return Ok(());
        }
        self.change_camera(&mut state, id, camera);
        self.settle(&mut state);
        Ok(())
    }

    /// Those that cannot be watched are left out, which is refused afterwards.
    pub fn watch(&self, id: SessionId, sharers: &[SessionId], sound: bool) -> Result<(), Refusal> {
        let screens = sharers.iter().filter(|s| *s & CAMERA == 0).count();
        if screens > MAX_WATCHED || sharers.len() > MAX_VIEWS {
            return Err(refuse(ErrorCode::InvalidRequest, "too many screens at once"));
        }
        let mut state = self.lock();
        let Some(channel) = state.sessions.get(&id).map(|s| s.user.channel_id) else {
            return Ok(());
        };
        let mut possible: Vec<SessionId> = Vec::new();
        for sharer in sharers {
            let (owner, camera) = (sharer & !CAMERA, sharer & CAMERA != 0);
            let user = state.sessions.get(&owner).map(|s| &s.user);
            let shown = |u: &User| if camera { u.camera } else { u.sharing };
            if owner != id
                && !possible.contains(sharer)
                && user.is_some_and(|u| shown(u) && u.channel_id == channel)
            {
                possible.push(*sharer);
            }
        }
        let missing = possible.len() != sharers.len();
        if let Some(session) = state.sessions.get_mut(&id) {
            session.watching = possible;
            session.watch_sound = sound;
        }
        self.update_route(&state, id);
        self.settle(&mut state);
        if missing {
            return Err(refuse(ErrorCode::NotFound, "this screen is not shared here any more"));
        }
        Ok(())
    }

    fn change_sharing(&self, state: &mut State, id: SessionId, sharing: bool) {
        let Some(session) = state.sessions.get_mut(&id) else { return };
        if std::mem::replace(&mut session.user.sharing, sharing) == sharing {
            return;
        }
        self.update_route(state, id);
        if !sharing {
            self.forget_screen_of(state, id);
        }
        self.broadcast(state, &ServerMessage::UserSharing { session_id: id, sharing });
    }

    fn change_camera(&self, state: &mut State, id: SessionId, camera: bool) {
        let Some(session) = state.sessions.get_mut(&id) else { return };
        if std::mem::replace(&mut session.user.camera, camera) == camera {
            return;
        }
        self.update_route(state, id);
        if !camera {
            self.forget_screen_of(state, id | CAMERA);
        }
        self.broadcast(state, &ServerMessage::UserCamera { session_id: id, camera });
    }

    fn forget_offers_of(&self, state: &mut State, sender: SessionId) {
        let offers: Vec<_> =
            state.offers.iter().filter(|(_, o)| o.from == sender).map(|(id, _)| *id).collect();
        for id in offers {
            self.withdraw(state, id);
            state.offers.remove(&id);
        }
    }

    fn forget_screen_of(&self, state: &mut State, sharer: SessionId) {
        let watchers = state.watchers_of(sharer);
        for id in watchers {
            if let Some(session) = state.sessions.get_mut(&id) {
                session.watching.retain(|s| *s != sharer);
            }
            self.update_route(state, id);
        }
    }

    /// Text for everyone in the channel the sender is in. Nothing is stored or logged.
    pub fn write_to_channel(
        &self,
        by: SessionId,
        channel_id: ChannelId,
        text: &str,
    ) -> Result<(), Refusal> {
        let mut state = self.lock();
        if state.sessions.get(&by).is_none_or(|s| s.user.channel_id != channel_id) {
            return Err(refuse(ErrorCode::UnknownChannel, "you are not in this channel any more"));
        }
        let text = state.accept_message(by, Some(channel_id), text)?;
        let message = ServerMessage::ChannelMessage {
            from: by,
            channel_id,
            text,
            bot_name: None,
            announcement: false,
        };
        self.send(&mut state, &message, |user| user.channel_id == channel_id);
        self.settle(&mut state);
        Ok(())
    }

    /// Text from a bot through the HTTP API, to a channel or a person. Comes from its session if
    /// it is connected, otherwise from its name. Checked like any other message.
    pub fn write_as_bot(
        &self,
        bot: AccountId,
        channel_id: Option<ChannelId>,
        to: Option<SessionId>,
        text: &str,
    ) -> Result<(), Refusal> {
        let mut state = self.lock();
        let name = state.access.accounts.get(&bot).map(|a| a.name.clone()).ok_or(DENIED)?;
        let place = channel_id.and_then(|id| place_of(&state.temporary, id));
        if !state.access.can(Some(bot), Permission::Write, place) {
            return Err(DENIED);
        }
        let text = clean_message(text)
            .ok_or(refuse(ErrorCode::InvalidRequest, "messages have 1 to 2000 characters"))?;
        let online = state.sessions.values().find(|s| s.user.account_id == Some(bot));
        let (from, bot_name) = match online {
            Some(session) => (session.user.session_id, None),
            None => (0, Some(name)),
        };
        let message = match (channel_id, to) {
            (Some(channel_id), None) if state.has_channel(channel_id) => {
                ServerMessage::ChannelMessage {
                    from,
                    channel_id,
                    text,
                    bot_name,
                    announcement: false,
                }
            }
            (Some(_), None) => return Err(UNKNOWN_CHANNEL),
            (None, Some(to)) if to != from && state.sessions.contains_key(&to) => {
                ServerMessage::PrivateMessage { from, to, text, bot_name }
            }
            (None, Some(_)) => return Err(UNKNOWN_USER),
            _ => {
                let message = "a message goes either to a channel or to a person";
                return Err(refuse(ErrorCode::InvalidRequest, message));
            }
        };
        self.send(&mut state, &message, |user| match &message {
            ServerMessage::ChannelMessage { channel_id, .. } => user.channel_id == *channel_id,
            _ => [from, to.unwrap_or_default()].contains(&user.session_id),
        });
        self.settle(&mut state);
        Ok(())
    }

    /// Text from those in charge to everybody, in whatever channel. Returns how many people got
    /// it. Not for bots, which could take it for a command.
    pub fn announce(&self, text: &str) -> usize {
        let mut state = self.lock();
        let name = state.server_name(&self.server_name);
        let people = state.sessions.values().filter(|s| !s.user.bot);
        let channels: Vec<_> = people.map(|s| s.user.channel_id).collect();
        for &channel_id in &channels.iter().copied().collect::<BTreeSet<_>>() {
            let message = ServerMessage::ChannelMessage {
                from: 0,
                channel_id,
                text: text.to_owned(),
                bot_name: Some(name.clone()),
                announcement: true,
            };
            self.send(&mut state, &message, |user| !user.bot && user.channel_id == channel_id);
        }
        self.settle(&mut state);
        channels.len()
    }

    /// Text for one person, wherever they are. The sender gets it back as a confirmation.
    pub fn write_to_user(&self, by: SessionId, to: SessionId, text: &str) -> Result<(), Refusal> {
        let mut state = self.lock();
        if by == to || !state.sessions.contains_key(&to) {
            return Err(UNKNOWN_USER);
        }
        let text = state.accept_message(by, None, text)?;
        let message = ServerMessage::PrivateMessage { from: by, to, text, bot_name: None };
        self.send(&mut state, &message, |user| [by, to].contains(&user.session_id));
        self.settle(&mut state);
        Ok(())
    }

    /// Announces a file to everyone in the channel the sender is in, or to one person.
    pub fn offer_file(
        &self,
        by: SessionId,
        channel_id: Option<ChannelId>,
        to: Option<SessionId>,
        file: OfferedFile,
    ) -> Result<(), Refusal> {
        let OfferedFile { name, size, token, folder } = file;
        let mut state = self.lock();
        if self.relay.is_none() {
            return Err(refuse(ErrorCode::Unavailable, "files cannot be sent on this server"));
        }
        // Files are for people, who decide what to accept.
        let is_bot = |id| state.sessions.get(&id).is_some_and(|s| s.user.bot);
        if is_bot(by) {
            return Err(DENIED);
        }
        let recipients: BTreeSet<_> = match (channel_id, to) {
            (Some(channel), None) => {
                if state.sessions.get(&by).is_none_or(|s| s.user.channel_id != channel) {
                    return Err(refuse(
                        ErrorCode::UnknownChannel,
                        "you are not in this channel any more",
                    ));
                }
                state
                    .sessions
                    .values()
                    .filter(|s| {
                        s.user.channel_id == channel && s.user.session_id != by && !s.user.bot
                    })
                    .map(|s| s.user.session_id)
                    .collect()
            }
            (None, Some(to)) if to != by && state.sessions.contains_key(&to) && !is_bot(to) => {
                [to].into()
            }
            (None, Some(_)) => return Err(UNKNOWN_USER),
            _ => {
                let message = "a file goes either to a channel or to a person";
                return Err(refuse(ErrorCode::InvalidRequest, message));
            }
        };
        if !state.can(by, Permission::SendFiles, channel_id) {
            return Err(DENIED);
        }
        let name = clean_file_name(name)
            .ok_or(refuse(ErrorCode::InvalidRequest, "file names have 1 to 255 characters"))?;
        if size == 0 {
            return Err(refuse(ErrorCode::InvalidRequest, "empty files are not sent"));
        }
        state.spend(by)?;
        let mut mine = [vec![], vec![]];
        for (id, offer) in state.offers.iter().filter(|(_, o)| o.from == by) {
            mine[usize::from(offer.cancelled)].push(*id);
        }
        let [open, cancelled] = mine;
        if let Some(oldest) = open.first().filter(|_| open.len() >= MAX_OFFERS) {
            self.withdraw(&mut state, *oldest);
        }
        // Those only stay for transfers that are just connecting.
        if let Some(oldest) = cancelled.first().filter(|_| cancelled.len() >= MAX_OFFERS) {
            state.offers.remove(oldest);
        }
        state.last_offer += 1;
        let offer_id = state.last_offer;
        let mut message = ServerMessage::FileOffered {
            offer_id,
            from: by,
            channel_id,
            to,
            name,
            size,
            token: None,
            folder,
        };
        self.send(&mut state, &message, |user| recipients.contains(&user.session_id));
        if let ServerMessage::FileOffered { token: mine, .. } = &mut message {
            *mine = Some(token);
        }
        self.send(&mut state, &message, |user| user.session_id == by);
        let offer = Offer { from: by, recipients, accepted: BTreeMap::new(), cancelled: false };
        state.offers.insert(offer_id, offer);
        self.settle(&mut state);
        Ok(())
    }

    /// Connects sender and receiver, who then exchange signals. Accepting again starts anew,
    /// for example after a failed attempt.
    pub fn accept_file(&self, by: SessionId, offer_id: u32) -> Result<(), Refusal> {
        let mut state = self.lock();
        let offer = state.offers.get_mut(&offer_id).ok_or(UNKNOWN_OFFER)?;
        if offer.cancelled || !offer.recipients.contains(&by) {
            return Err(UNKNOWN_OFFER);
        }
        if !allow(offer.accepted.entry(by).or_insert_with(Instant::now), ACCEPT_RATE) {
            return Err(TOO_MANY_ACCEPTS);
        }
        let from = offer.from;
        let relay = self.relay.as_ref().expect("offers need the relay");
        for (to, session_id, sending) in [(from, by, true), (by, from, false)] {
            let Some(session) = state.sessions.get(&to) else { continue };
            let ice = relay.ice(holder(to, session));
            let message = ServerMessage::FilePeer { offer_id, session_id, sending, ice };
            self.send(&mut state, &message, |user| user.session_id == to);
        }
        self.settle(&mut state);
        Ok(())
    }

    pub fn cancel_file(&self, by: SessionId, offer_id: u32) -> Result<(), Refusal> {
        let mut state = self.lock();
        if state.offers.get(&offer_id).is_none_or(|o| o.from != by) {
            return Err(UNKNOWN_OFFER);
        }
        self.withdraw(&mut state, offer_id);
        self.settle(&mut state);
        Ok(())
    }

    /// Passes on what the two clients of an accepted offer need to connect.
    pub fn file_signal(
        &self,
        by: SessionId,
        offer_id: u32,
        to: SessionId,
        signal: serde_json::Value,
    ) -> Result<(), Refusal> {
        if !small(&signal) {
            return Err(refuse(ErrorCode::InvalidRequest, "this signal is too large"));
        }
        let mut state = self.lock();
        let offer = state.offers.get(&offer_id).ok_or(UNKNOWN_OFFER)?;
        let paired = (offer.from == by && offer.accepted.contains_key(&to))
            || (offer.from == to && offer.accepted.contains_key(&by));
        if !paired {
            return Err(UNKNOWN_OFFER);
        }
        let message = ServerMessage::FileSignal { offer_id, from: by, signal };
        self.send(&mut state, &message, |user| user.session_id == to);
        self.settle(&mut state);
        Ok(())
    }

    /// Nobody can accept it any more. It is forgotten unless somebody is receiving it.
    fn withdraw(&self, state: &mut State, offer_id: u32) {
        let Some(offer) = state.offers.get_mut(&offer_id) else { return };
        let first = !std::mem::replace(&mut offer.cancelled, true);
        let recipients = offer.recipients.clone();
        if offer.accepted.is_empty() {
            state.offers.remove(&offer_id);
        }
        if first {
            let message = ServerMessage::FileCancelled { offer_id };
            self.send(state, &message, |user| recipients.contains(&user.session_id));
        }
    }

    /// Safe to call more than once for the same session.
    pub fn remove(&self, id: SessionId) {
        let mut state = self.lock();
        self.drop_session(&mut state, id);
        self.settle(&mut state);
    }

    /// Ends every connection. Clients connect again by themselves.
    pub fn disconnect_everyone(&self) {
        let mut state = self.lock();
        let ids: Vec<_> = state.sessions.keys().copied().collect();
        for id in ids {
            self.drop_session(&mut state, id);
        }
        self.settle(&mut state);
    }

    /// Like `remove`, but tells the user why.
    pub fn eject(&self, id: SessionId, reason: Refusal) {
        let mut state = self.lock();
        self.eject_locked(&mut state, id, reason);
        self.settle(&mut state);
    }

    /// Applies changes to accounts, permissions and channels to everyone connected.
    pub fn set_access(&self, new: Access) {
        if new.channels.is_empty() {
            tracing::error!("there are no channels left in the database, keeping the old ones");
            return;
        }
        let mut state = self.lock();
        let old = std::mem::replace(&mut state.access, new);
        state.stale = true;
        let access = state.access.clone();

        let name = state.server_name(&self.server_name);
        if old.server_name.as_deref().unwrap_or(&self.server_name) != name {
            self.broadcast(&mut state, &ServerMessage::ServerRenamed { name });
        }

        // Each is told their own limit if it changed. The media engine learns it with the routes
        // below.
        let configured = self.max_screen_kbps;
        let old_server = match configured {
            0 => 0,
            _ => old.max_screen_kbps.filter(|&k| k > 0).unwrap_or(configured),
        };
        let new_server = state.max_screen_kbps(configured);
        let changed: Vec<_> = state
            .sessions
            .iter()
            .filter_map(|(id, s)| {
                let account = s.user.account_id;
                let before = old.screen_kbps(account, old_server);
                let now = access.screen_kbps(account, new_server);
                (before != now).then_some((*id, now))
            })
            .collect();
        for (id, max_screen_kbps) in changed {
            let message = ServerMessage::ScreenLimit { max_screen_kbps };
            self.send(&mut state, &message, |u| u.session_id == id);
        }

        for id in access.channels.keys() {
            let Some(channel) = access.channel(*id) else { continue };
            let message = match old.channel(*id) {
                Some(before) if before == channel => continue,
                Some(_) => ServerMessage::ChannelChanged { channel },
                None => ServerMessage::ChannelCreated { channel },
            };
            self.broadcast(&mut state, &message);
        }
        // Whether a password leads into the temporary ones depends on the channel around them.
        let changed: Vec<_> = state
            .temporary
            .iter()
            .filter_map(|(id, temporary)| {
                let channel = temporary_channel(&access, *id, temporary);
                (channel != temporary_channel(&old, *id, temporary)).then_some(channel)
            })
            .collect();
        for channel in changed {
            self.broadcast(&mut state, &ServerMessage::ChannelChanged { channel });
        }
        let unwelcome: Vec<_> = state
            .sessions
            .iter()
            .filter_map(|(id, s)| {
                let account = s.user.account_id;
                // Whoever has the old key of a bot, perhaps because it leaked, is out at once.
                let renewed =
                    account.and_then(|a| Some((old.accounts.get(&a)?, access.accounts.get(&a)?)));
                // The same for a computer whose profile was handed over to another one.
                if renewed.is_some_and(|(before, now)| before.public_key != now.public_key) {
                    let reason = "this profile was handed over to another computer";
                    return Some((*id, refuse(ErrorCode::Kicked, reason)));
                }
                if renewed.is_some_and(|(before, now)| before.key_hash != now.key_hash) {
                    let reason =
                        refuse(ErrorCode::AuthenticationFailed, "the bot's key was renewed");
                    return Some((*id, reason));
                }
                if let Some(reason) = unwelcome(&access, account, Some(s.ip)) {
                    return Some((*id, reason));
                }
                // Whoever knows only the old password is out, as in the web interface.
                login_changed(&access, account, s.password_version).then_some((*id, LOGIN_CHANGED))
            })
            .collect();
        for (id, reason) in unwelcome {
            self.eject_locked(&mut state, id, reason);
        }
        let mut changed = Vec::new();
        for (id, session) in &mut state.sessions {
            let admin = access.administrator(session.user.account_id);
            let badges = access.badges(session.user.account_id);
            if session.user.admin != admin || session.user.badges != badges {
                session.user.admin = admin;
                session.user.badges.clone_from(&badges);
                changed.push(ServerMessage::UserBadges { session_id: *id, admin, badges });
            }
            // Those who are not heard any more, or again, get their new route below.
            let silenced = access.silenced(session.user.account_id);
            if session.user.silenced != silenced {
                session.user.silenced = silenced;
                changed.push(ServerMessage::UserSilenced { session_id: *id, silenced });
            }
        }
        for message in changed {
            self.broadcast(&mut state, &message);
        }
        // Whoever was moved somewhere without being allowed to join may stay. Only a
        // permission that has just been taken away has consequences. A new password has none for
        // those inside: they need it when they come back.
        let temporary = state.temporary.clone();
        let current = |id: &ChannelId, a: &Access| password_hash(a, &temporary, *id).cloned();
        let renewed: Opened = access
            .channels
            .keys()
            .filter(|id| current(id, &access) != current(id, &old))
            .filter_map(|id| Some((*id, current(id, &access)?)))
            .collect();
        self.evacuate(&mut state, |session| {
            let channel = session.user.channel_id;
            let place = place_of(&temporary, channel);
            let gone = place.is_some_and(|id| !access.channels.contains_key(&id));
            let mut opened = session.opened.clone();
            opened.extend(renewed.clone());
            let now = Visitor { opened: Some(&opened), ..session.visitor() };
            let joins = |access: &Access, who| {
                access.can(who, Permission::Join, place)
                    && temporary.get(&channel).is_none_or(|t| t.open_to(access, channel, who))
            };
            gone || joins(&old, session.visitor()) && !joins(&access, now)
        });
        for session in state.sessions.values_mut() {
            session.opened.retain(|id, hash| current(id, &access).as_ref() == Some(hash));
        }
        // Newer ones first, which usually means from the inside to the outside.
        for id in old.channels.keys().rev().filter(|id| !access.channels.contains_key(id)) {
            self.broadcast(&mut state, &ServerMessage::ChannelRemoved { channel_id: *id });
        }
        for id in state.sessions.keys() {
            self.update_route(&state, *id);
        }
        self.settle(&mut state);
    }

    fn update_route(&self, state: &State, id: SessionId) {
        if let Some(session) = state.sessions.get(&id) {
            self.media.set_route(id, state.route(session, self.max_screen_kbps));
        }
    }

    /// Moves users to the default channel.
    fn evacuate(&self, state: &mut State, who: impl Fn(&Session) -> bool) {
        let target = state.default_channel();
        let ids: Vec<_> =
            state.sessions.values().filter(|s| who(s)).map(|s| s.user.session_id).collect();
        for id in ids {
            self.place(state, id, target);
        }
    }

    fn place(&self, state: &mut State, id: SessionId, channel_id: ChannelId) {
        let Some(session) = state.sessions.get_mut(&id) else { return };
        if session.user.channel_id == channel_id {
            return;
        }
        // A screen is meant for those who were there when it was shared.
        session.watching.clear();
        self.change_sharing(state, id, false);
        self.change_camera(state, id, false);
        let Some(session) = state.sessions.get_mut(&id) else { return };
        session.user.channel_id = channel_id;
        session.back_to = None;
        self.update_route(state, id);
        self.broadcast(state, &ServerMessage::UserMoved { session_id: id, channel_id });
    }

    /// Counts a change everybody is told about. Whoever changes too often is disconnected,
    /// which tells the others once. False if the change must not go ahead.
    fn allow_change(&self, state: &mut State, id: SessionId) -> bool {
        let Ok(spent) = state.spent(id) else { return false };
        if allow(&mut spent.changes_until, CHANGE_RATE) {
            return true;
        }
        tracing::warn!(session = id, "too many changes, disconnected");
        self.eject_locked(state, id, TOO_MANY_CHANGES);
        self.settle(state);
        false
    }

    fn eject_locked(&self, state: &mut State, id: SessionId, reason: Refusal) {
        if let Some(session) = state.sessions.get(&id) {
            let _ = session.outbox.try_send(ServerMessage::Error {
                code: reason.code,
                message: reason.message.into_owned(),
                client: None,
            });
            // Files on their way end as well.
            if let Some(relay) = &self.relay {
                relay.revoke(holder(id, session));
            }
        }
        self.drop_session(state, id);
    }

    fn drop_session(&self, state: &mut State, id: SessionId) {
        if self.forget_session(state, id) {
            self.broadcast(state, &ServerMessage::UserLeft { session_id: id });
        }
    }

    /// Everything about the end of a session except telling the others. False if it had ended
    /// before.
    fn forget_session(&self, state: &mut State, id: SessionId) -> bool {
        let Some(session) = state.sessions.remove(&id) else { return false };
        self.media.disconnect(id);
        if let Some(relay) = &self.relay {
            let gone = holder(id, &session);
            // Unless they are still here from another computer.
            if !state.sessions.iter().any(|(id, s)| holder(*id, s) == gone) {
                relay.ended(gone);
            }
        }
        self.forget_screen_of(state, id);
        self.forget_screen_of(state, id | CAMERA);
        self.forget_offers_of(state, id);
        true
    }

    /// Ends every change: stops sharing screens where it is not allowed any more, removes
    /// temporary channels nobody is in, and tells users whose permissions or watchers are
    /// different now.
    fn settle(&self, state: &mut State) {
        let forbidden: Vec<_> = state
            .sessions
            .iter()
            .filter(|(id, s)| {
                let place = Some(s.user.channel_id);
                s.user.sharing && !state.can(**id, Permission::ShareScreen, place)
            })
            .map(|(id, _)| *id)
            .collect();
        for id in forbidden {
            self.change_sharing(state, id, false);
        }
        let forbidden: Vec<_> = state
            .sessions
            .iter()
            .filter(|(id, s)| {
                s.user.camera && !state.can(**id, Permission::Webcam, Some(s.user.channel_id))
            })
            .map(|(id, _)| *id)
            .collect();
        for id in forbidden {
            self.change_camera(state, id, false);
        }
        // Removing one can drop a stuck client and thereby empty another.
        while let Some(id) = state
            .temporary
            .keys()
            .copied()
            .find(|id| !state.sessions.values().any(|s| s.user.channel_id == *id))
        {
            state.temporary.remove(&id);
            for session in state.sessions.values_mut() {
                session.opened.remove(&id);
            }
            state.stale = true;
            self.broadcast(state, &ServerMessage::ChannelRemoved { channel_id: id });
        }
        let shown = |s: &Session| {
            s.user.sharing
                || s.user.camera
                || !s.watchers.is_empty()
                || !s.camera_watchers.is_empty()
        };
        let ids: Vec<_> =
            state.sessions.iter().filter(|(_, s)| shown(s)).map(|(id, _)| *id).collect();
        for id in ids {
            let watchers = state.watchers_of(id);
            let camera_watchers = state.watchers_of(id | CAMERA);
            // One encoder each, but receivers have one kind of decoder: either works for both.
            let h264 = watchers
                .iter()
                .chain(&camera_watchers)
                .all(|w| state.sessions.get(w).is_some_and(|s| s.h264));
            let Some(session) = state.sessions.get_mut(&id) else { continue };
            if session.watchers != watchers
                || session.camera_watchers != camera_watchers
                || session.watchers_h264 != h264
            {
                session.watchers.clone_from(&watchers);
                session.camera_watchers.clone_from(&camera_watchers);
                session.watchers_h264 = h264;
                let message = ServerMessage::Watchers {
                    session_ids: watchers,
                    camera_ids: camera_watchers,
                    h264,
                };
                let _ = session.outbox.try_send(message);
            }
        }
        // Every rule is looked at for every user and channel, so only when it can matter: after
        // changes of rules or channels, and for whoever has just come.
        let stale = std::mem::take(&mut state.stale);
        let access = &state.access;
        for session in state.sessions.values_mut().filter(|s| stale || s.permissions.is_none()) {
            let visitor = session.visitor();
            let server = access.permissions(visitor, None);
            let channels = access
                .exceptions(visitor)
                .into_iter()
                .chain(
                    (state.temporary.iter())
                        .filter_map(|(id, t)| t.exception(access, *id, visitor, &server)),
                )
                .collect();
            let message = ServerMessage::Permissions { server, channels };
            if session.permissions.as_ref() != Some(&message) {
                // If the queue is full, the next broadcast drops the client.
                let _ = session.outbox.try_send(message.clone());
                session.permissions = Some(message);
            }
        }
    }

    fn broadcast(&self, state: &mut State, message: &ServerMessage) {
        self.send(state, message, |_| true);
    }

    /// A client that does not keep up is dropped instead of slowing everyone down.
    fn send(&self, state: &mut State, message: &ServerMessage, to: impl Fn(&User) -> bool) {
        let mut stuck: Vec<_> = state
            .sessions
            .iter()
            .filter(|(_, s)| to(&s.user) && s.outbox.try_send(message.clone()).is_err())
            .map(|(id, _)| *id)
            .collect();
        while let Some(session_id) = stuck.pop() {
            if !self.forget_session(state, session_id) {
                continue;
            }
            let left = ServerMessage::UserLeft { session_id };
            let more =
                state.sessions.iter().filter(|(_, s)| s.outbox.try_send(left.clone()).is_err());
            stuck.extend(more.map(|(id, _)| *id));
        }
    }

    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

impl State {
    /// The session of the same person from before, if they log in again with the same name. With
    /// another one they may be there several times, such as on two computers. Never a bot: those
    /// connect again by themselves, and two with one key would throw each other out for ever.
    fn former(
        &self,
        nickname: &str,
        account_id: Option<AccountId>,
        fingerprint: Option<&str>,
    ) -> Option<SessionId> {
        let key = name_key(nickname);
        let same = |user: &User| {
            same_person(user, account_id, fingerprint) && name_key(&user.nickname) == key
        };
        self.sessions.values().map(|s| &s.user).find(|user| same(user)).map(|user| user.session_id)
    }

    /// What the person behind a session has used of the limits.
    fn spent(&mut self, id: SessionId) -> Result<&mut Spent, Refusal> {
        let who = Who::of(&self.sessions.get(&id).ok_or(UNKNOWN_USER)?.user);
        Ok(self.spent.entry(who).or_insert_with(|| Spent::nothing(Instant::now())))
    }

    fn default_channel(&self) -> ChannelId {
        *self.access.channels.keys().next().expect("checked whenever access is set")
    }

    fn has_channel(&self, id: ChannelId) -> bool {
        self.access.channels.contains_key(&id) || self.temporary.contains_key(&id)
    }

    fn channel_name(&self, id: ChannelId) -> String {
        let stored = self.access.channels.get(&id).map(|c| &c.name);
        stored.or(self.temporary.get(&id).map(|t| &t.name)).cloned().unwrap_or_default()
    }

    /// Whether somebody may create a temporary channel like this.
    fn check_temporary(
        &self,
        by: SessionId,
        name: &str,
        parent: Option<ChannelId>,
    ) -> Result<(), Refusal> {
        if let Some(parent) = parent {
            if self.temporary.contains_key(&parent) {
                let message = "temporary channels cannot have subchannels";
                return Err(refuse(ErrorCode::InvalidRequest, message));
            }
            if !self.has_channel(parent) {
                return Err(UNKNOWN_CHANNEL);
            }
        }
        if !self.can(by, Permission::CreateTemporaryChannels, None)
            || parent.is_some() && !self.can(by, Permission::Join, parent)
        {
            return Err(DENIED);
        }
        if !valid_name(name.trim()) {
            return Err(refuse(
                ErrorCode::InvalidRequest,
                "names have 1 to 32 printable characters",
            ));
        }
        Ok(())
    }

    /// The channel whose password this user has to enter next to get into `channel_id`, and its
    /// hash. None if they get in without, or not even with it. A temporary channel may need two:
    /// first that of the channel around it, then its own.
    fn lock_on(&self, id: SessionId, channel_id: ChannelId) -> Option<(ChannelId, String)> {
        let visitor = self.sessions.get(&id)?.visitor();
        let place = place_of(&self.temporary, channel_id);
        let join = |visitor| self.access.can(visitor, Permission::Join, place);
        if join(visitor) {
            let hash = self.temporary.get(&channel_id)?.password_hash.clone()?;
            return (!self.open_to(visitor, channel_id)).then_some((channel_id, hash));
        }
        let (lock, hash) = self.access.password_for(place?)?;
        let opened = Opened::from([(lock, hash.to_owned())]);
        join(Visitor { opened: Some(&opened), ..visitor }).then(|| (lock, hash.to_owned()))
    }

    /// Whether the own password of a temporary channel does not keep this visitor out.
    fn open_to(&self, who: Visitor, channel: ChannelId) -> bool {
        self.temporary.get(&channel).is_none_or(|t| t.open_to(&self.access, channel, who))
    }

    fn opened_by(&self, by: Mover) -> Option<&Opened> {
        let session = self.sessions.get(&by.session?)?;
        (session.user.account_id == by.account).then_some(&session.opened)
    }

    /// The user `id`, if `by` may move them to this channel.
    fn may_move(&self, by: Mover, id: SessionId, channel_id: ChannelId) -> Result<&User, Refusal> {
        if !self.has_channel(channel_id) {
            return Err(UNKNOWN_CHANNEL);
        }
        let user = &self.sessions.get(&id).ok_or(UNKNOWN_USER)?.user;
        let from = place_of(&self.temporary, user.channel_id);
        let to = place_of(&self.temporary, channel_id);
        let may = |opened| {
            let by = Visitor { account: by.account, opened };
            self.access.may_move(by, user.account_id, from, to)
                && self.open_to(by, user.channel_id)
                && self.open_to(by, channel_id)
        };
        if may(self.opened_by(by)) {
            return Ok(user);
        }
        // Says so if only a password is missing.
        let locks = [from, to].into_iter().flatten().filter_map(|c| self.access.password_for(c));
        let own = [user.channel_id, channel_id]
            .into_iter()
            .filter_map(|id| Some((id, self.temporary.get(&id)?.password_hash.clone()?)));
        let mut opened = self.opened_by(by).cloned().unwrap_or_default();
        opened.extend(locks.map(|(id, hash)| (id, hash.to_owned())).chain(own));
        Err(match by.session {
            _ if !may(Some(&opened)) => DENIED,
            Some(_) => MOVE_NEEDS_PASSWORD,
            None => MOVE_IGNORES_PASSWORD,
        })
    }

    fn channels(&self) -> Vec<Channel> {
        let stored = self.access.channels.keys().filter_map(|id| self.access.channel(*id));
        let temporary =
            self.temporary.iter().map(|(id, c)| temporary_channel(&self.access, *id, c));
        stored.chain(temporary).collect()
    }

    fn watchers_of(&self, sharer: SessionId) -> Vec<SessionId> {
        let mut ids: Vec<_> = self
            .sessions
            .iter()
            .filter(|(_, s)| s.watching.contains(&sharer))
            .map(|(id, _)| *id)
            .collect();
        ids.sort_unstable();
        ids
    }

    /// Checks a text message and returns what to deliver. Without channel it is private.
    fn accept_message(
        &mut self,
        by: SessionId,
        channel: Option<ChannelId>,
        text: &str,
    ) -> Result<String, Refusal> {
        if !self.can(by, Permission::Write, channel) {
            return Err(DENIED);
        }
        let text = clean_message(text)
            .ok_or(refuse(ErrorCode::InvalidRequest, "messages have 1 to 2000 characters"))?;
        self.spend(by)?;
        Ok(text)
    }

    /// Text messages and offered files come from the same allowance.
    fn spend(&mut self, by: SessionId) -> Result<(), Refusal> {
        let rate = self.access.message_rate();
        if !allow(&mut self.spent(by)?.messages_until, rate) {
            return Err(refuse(
                ErrorCode::TooManyMessages,
                "you are writing too quickly, wait a moment",
            ));
        }
        Ok(())
    }

    fn server_name(&self, configured: &str) -> String {
        self.access.server_name.clone().unwrap_or_else(|| configured.into())
    }

    fn max_users(&self, configured: usize) -> usize {
        self.access.max_users.unwrap_or(configured)
    }

    /// What the database says, unless screens were turned off when the server started.
    fn max_screen_kbps(&self, configured: u32) -> u32 {
        if configured == 0 {
            return 0;
        }
        self.access.max_screen_kbps.filter(|&k| k > 0).unwrap_or(configured)
    }

    fn can(&self, id: SessionId, permission: Permission, channel: Option<ChannelId>) -> bool {
        let place = channel.and_then(|id| place_of(&self.temporary, id));
        self.sessions.get(&id).is_some_and(|s| {
            self.access.can(s.visitor(), permission, place)
                && (!access::entering(permission)
                    || channel.is_none_or(|id| self.open_to(s.visitor(), id)))
        })
    }

    /// What a screen of this account may use; 0 if screens are turned off.
    fn screen_kbps_of(&self, account: Option<AccountId>, configured: u32) -> u32 {
        self.access.screen_kbps(account, self.max_screen_kbps(configured))
    }

    fn route(&self, session: &Session, configured_screen_kbps: u32) -> Route {
        let user = &session.user;
        let can = |permission, channel: Option<ChannelId>| {
            let place = channel.and_then(|id| place_of(&self.temporary, id));
            self.access.can(session.visitor(), permission, place)
        };
        let silent = user.muted || user.deafened || user.silenced;
        let whisper = session.whisper.as_ref().filter(|_| !silent).map(|w| {
            let mut allowed = w.clone();
            allowed.sessions.retain(|_| can(Permission::Whisper, None));
            allowed.channels.retain(|id| can(Permission::Whisper, Some(*id)));
            allowed
        });
        let may_speak = !silent && can(Permission::Speak, Some(user.channel_id));
        Route {
            channel: user.channel_id,
            may_speak,
            may_hear: !user.deafened,
            priority: may_speak && can(Permission::PrioritySpeaker, Some(user.channel_id)),
            whisper,
            sharing: user.sharing,
            camera: user.camera,
            screen_sound: user.sharing && !user.silenced,
            watching: session.watching.clone(),
            hear_screens: session.watch_sound && !user.deafened,
            screen_kbps: self.screen_kbps_of(user.account_id, configured_screen_kbps),
        }
    }
}

impl Session {
    /// Whom to ask for when it is about what they may do.
    fn visitor(&self) -> Visitor<'_> {
        Visitor { account: self.user.account_id, opened: Some(&self.opened) }
    }
}

fn temporary_channel(access: &Access, id: ChannelId, channel: &Temporary) -> Channel {
    Channel {
        id,
        name: channel.name.clone(),
        temporary: true,
        parent_id: channel.parent,
        afk: false,
        icon: None,
        password: channel.password_hash.is_some()
            || channel.parent.is_some_and(|c| access.password_for(c).is_some()),
    }
}

/// Of the channel's own password.
fn password_hash<'a>(
    access: &'a Access,
    temporary: &'a BTreeMap<ChannelId, Temporary>,
    channel: ChannelId,
) -> Option<&'a String> {
    let own = |t: &'a Temporary| t.password_hash.as_ref();
    let stored = access.channels.get(&channel).and_then(|c| c.password_hash.as_ref());
    stored.or_else(|| temporary.get(&channel).and_then(own))
}

/// Where the permissions of a channel come from: itself if it is stored, otherwise the
/// channel it is in, or the whole server.
fn place_of(temporary: &BTreeMap<ChannelId, Temporary>, channel: ChannelId) -> Option<ChannelId> {
    temporary.get(&channel).map_or(Some(channel), |t| t.parent)
}

/// Whether a user is this person, with whatever name. Never a bot, see [`State::former`].
fn same_person(user: &User, account_id: Option<AccountId>, fingerprint: Option<&str>) -> bool {
    match account_id {
        Some(_) => user.account_id == account_id && !user.bot,
        None => fingerprint.is_some() && user.fingerprint.as_deref() == fingerprint,
    }
}

/// Whose relays count together: those of an account also after connecting again.
fn holder(id: SessionId, session: &Session) -> Holder {
    session.user.account_id.map_or(Holder::Session(id), Holder::Account)
}

/// Why this account or address must not be on the server, if there is a reason.
pub(crate) fn unwelcome(
    access: &Access,
    account: Option<AccountId>,
    ip: Option<IpAddr>,
) -> Option<Refusal> {
    if let Some(id) = account
        && access.accounts.get(&id).is_none_or(|a| a.disabled)
    {
        return Some(refuse(ErrorCode::Banned, "this account is disabled"));
    }
    access.ban(account, ip).map(banned)
}

/// Whether the account got another password or authenticator app after the login with `version`.
/// A newer version is no change: the database can be ahead of `access` for a moment.
fn login_changed(access: &Access, account: Option<AccountId>, version: Option<i32>) -> bool {
    let account = account.and_then(|id| access.accounts.get(&id));
    account.zip(version).is_some_and(|(account, version)| version < account.password_version)
}

pub fn banned(ban: &Ban) -> Refusal {
    Refusal { code: ErrorCode::Banned, message: ban.reason.clone().into() }
}

/// The one address all people come from, if they are many and it belongs to a private network. Then
/// the server perhaps sees a router or proxy instead of them. A public address is nothing special,
/// as a whole party may come through one router.
fn shared(people: impl IntoIterator<Item = IpAddr>) -> Option<IpAddr> {
    let mut people = people.into_iter().map(|ip| ip.to_canonical());
    let first = people.next()?;
    let private = match first {
        IpAddr::V4(ip) => ip.is_private(),
        IpAddr::V6(ip) => ip.is_unique_local() || ip.is_unicast_link_local(),
    };
    let count = people.try_fold(1, |count, ip| (ip == first).then_some(count + 1))?;
    (private && count >= CROWD).then_some(first)
}

/// Whether a signal between clients is no larger than what they need to connect. Many of them may
/// wait for a receiver, and a list of small values takes far more memory than its text.
fn small(signal: &serde_json::Value) -> bool {
    use serde_json::Value;
    const MAX_VALUES: usize = 32;
    const MAX_BYTES: usize = 16 * 1024;
    let (mut values, mut bytes) = (0, 0);
    let mut left = vec![signal];
    while let Some(value) = left.pop() {
        values += 1;
        match value {
            Value::String(text) => bytes += text.len(),
            Value::Array(items) if items.len() <= MAX_VALUES => left.extend(items),
            Value::Object(fields) if fields.len() <= MAX_VALUES => {
                bytes += fields.keys().map(String::len).sum::<usize>();
                left.extend(fields.values());
            }
            Value::Array(_) | Value::Object(_) => return false,
            _ => {}
        }
        if values > MAX_VALUES || bytes > MAX_BYTES {
            return false;
        }
    }
    true
}

/// Whether one more fits into `rate`, given when all before are paid off; counts it if so.
pub(crate) fn allow(until: &mut Instant, rate: Rate) -> bool {
    if rate.count == 0 {
        return true;
    }
    let interval = Duration::from_secs(rate.seconds.into()) / rate.count;
    let now = Instant::now();
    let next = (*until).max(now) + interval;
    if next > now + interval * rate.count {
        return false;
    }
    *until = next;
    true
}

/// Forgives as much as it takes for one more to fit into `rate`.
fn leave_one(until: &mut Instant, rate: Rate) {
    if rate.count > 0 {
        let interval = Duration::from_secs(rate.seconds.into()) / rate.count;
        *until = (*until).min(Instant::now() + interval * (rate.count - 1));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn many_people_at_one_private_address_are_noticed() {
        let from = |ips: &[&str]| shared(ips.iter().map(|ip| ip.parse().unwrap()));
        let gateway: IpAddr = "172.17.0.1".parse().unwrap();
        assert_eq!(from(&["172.17.0.1"; 5]), Some(gateway));
        assert_eq!(from(&["::ffff:172.17.0.1"; 5]), Some(gateway));
        assert_eq!(from(&["fd00::1"; 5]), Some("fd00::1".parse().unwrap()));
        assert_eq!(from(&["172.17.0.1"; 4]), None, "too few to tell");
        assert_eq!(from(&["203.0.113.7"; 9]), None, "a party behind a router");
        assert_eq!(from(&["127.0.0.1"; 9]), None, "this computer");
        let lan = ["192.168.0.2", "192.168.0.2", "192.168.0.2", "192.168.0.2", "192.168.0.2"];
        assert_eq!(from(&[&lan[..], &["192.168.0.3"]].concat()), None);
        assert_eq!(from(&[]), None);
    }

    #[test]
    fn one_more_fits_after_coming_back() {
        for rate in [Rate { count: 1, seconds: 60 }, Rate { count: 5, seconds: 600 }] {
            let mut until = Instant::now();
            while allow(&mut until, rate) {}
            leave_one(&mut until, rate);
            assert!(allow(&mut until, rate));
            assert!(!allow(&mut until, rate));
        }
        // Whoever has used less keeps what is left.
        let rate = Rate { count: 5, seconds: 600 };
        let mut until = Instant::now();
        assert!(allow(&mut until, rate));
        leave_one(&mut until, rate);
        assert_eq!((0..9).filter(|_| allow(&mut until, rate)).count(), 4);
    }
}

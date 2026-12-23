//! Control-plane messages. The wire format is documented in `docs/protocol.md`;
//! every message is a JSON object `{"v": 2, "type": "...", "data": {...}}`.

use serde::{Deserialize, Serialize, de::DeserializeOwned};

/// Bumped on every incompatible change to a message.
pub const PROTOCOL_VERSION: u32 = 2;

/// The oldest OpenSpeak client that speaks [`PROTOCOL_VERSION`]. Raised with it, so that a
/// client that is too old can say which version to update to.
pub const OLDEST_CLIENT: &str = "0.1.1";

/// The first OpenSpeak client that encrypts every connection, which servers since then require.
pub const ENCRYPTED_CLIENT: &str = "0.1.6";

/// The first that signs which server it sees, see [`Identity::server`].
pub const BOUND_CLIENT: &str = "0.1.31";

/// RTP payload type of Opus. Fixed, so packets can be forwarded unmodified.
pub const OPUS_PAYLOAD_TYPE: u8 = 111;
/// The same for shared screens in VP9, which every client can show.
pub const VP9_PAYLOAD_TYPE: u8 = 98;
/// Shared screens in H.264, if everyone watching can show it. Encoded by graphics cards.
pub const H264_PAYLOAD_TYPE: u8 = 102;
/// Screens a client can watch at once, each in a video section of its own.
pub const MAX_WATCHED: usize = 4;
/// Video sections a client may receive in, screens and webcams together.
pub const MAX_VIEWS: usize = 10;
/// Audio sections a client may receive the sound of shared screens in, apart from voices:
/// one for each screen it can watch.
pub const SCREEN_SOUND_SLOTS: usize = MAX_WATCHED;
/// Marks the webcam of a session: in `Watch`, `Watchers` and as the CSRC of its pictures,
/// the session id with this bit set stands for its webcam rather than its screen.
pub const CAMERA: u32 = 0x8000_0000;

/// Second CSRC of packets that are whispered to the receiver.
pub const WHISPERED: u32 = 1;
/// Second CSRC of the sound of a shared screen, which the first CSRC is sharing.
pub const SCREEN_SOUND: u32 = 2;
/// Second CSRC of voice spoken with priority: while it is heard, the others are turned down.
pub const PRIORITY: u32 = 3;
/// What a client puts as the only CSRC on voice it wants to speak with priority, in place of a
/// whisper id. It is heard in the channel as usual, with priority if `priority_speaker` allows.
pub const PRIORITY_SPEECH: u32 = u32::MAX;

/// Identifies one connection. Also sent as the RTP CSRC of forwarded packets,
/// which is how receivers know who is speaking.
pub type SessionId = u32;
pub type ChannelId = u32;
pub type AccountId = u32;

/// Something a user may or may not do. How rules are combined is described in
/// `docs/permissions.md`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Permission {
    Join,
    Speak,
    /// Talking to chosen people or channels only: to a channel, or to single people if it is
    /// server-wide.
    Whisper,
    /// Text messages: in a channel, or to single people if it is server-wide.
    Write,
    ShareScreen,
    /// Showing one's webcam: in a channel, or everywhere if it is server-wide.
    Webcam,
    /// Offering files: in a channel, or to single people if it is server-wide.
    SendFiles,
    /// Speaking so that the others in the channel are turned down for those who hear it.
    PrioritySpeaker,
    CreateTemporaryChannels,
    ManageChannels,
    MoveUsers,
    Kick,
    Ban,
    ManageAccounts,
    ManagePermissions,
    ViewAuditLog,
    /// Keeping somebody from being heard until they reconnect.
    MuteUsers,
    /// Settings of the whole server, such as how many may connect, and backups.
    ManageServer,
}

impl Permission {
    pub const ALL: [Self; 18] = [
        Self::Join,
        Self::Speak,
        Self::Whisper,
        Self::Write,
        Self::ShareScreen,
        Self::Webcam,
        Self::SendFiles,
        Self::PrioritySpeaker,
        Self::CreateTemporaryChannels,
        Self::ManageChannels,
        Self::MoveUsers,
        Self::Kick,
        Self::Ban,
        Self::ManageAccounts,
        Self::ManagePermissions,
        Self::ViewAuditLog,
        Self::MuteUsers,
        Self::ManageServer,
    ];

    /// As in messages and in the database.
    pub fn name(self) -> String {
        match serde_json::to_value(self) {
            Ok(serde_json::Value::String(name)) => name,
            _ => unreachable!("permissions are names"),
        }
    }

    /// Whether rules for a single channel make sense. The others apply to the server.
    pub fn per_channel(self) -> bool {
        matches!(
            self,
            Self::Join
                | Self::Speak
                | Self::Whisper
                | Self::Write
                | Self::ShareScreen
                | Self::Webcam
                | Self::SendFiles
                | Self::PrioritySpeaker
                | Self::ManageChannels
                | Self::MoveUsers
        )
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", content = "data", rename_all = "snake_case")]
pub enum ClientMessage {
    /// Must be the first message on a connection, after the server's challenge.
    Hello {
        nickname: String,
        /// Password of the server, needed by profiles if the server has one.
        #[serde(default)]
        password: Option<String>,
        /// Who this is: a profile, which proves it holds its key.
        #[serde(default)]
        identity: Option<Identity>,
        /// Logs in to the account called `nickname` with its password instead.
        #[serde(default)]
        account_password: Option<String>,
        /// Logs in as the bot this key belongs to. `nickname` is ignored then.
        #[serde(default)]
        bot_key: Option<String>,
        /// Whether the client can show screens in H.264, besides VP9.
        #[serde(default, skip_serializing_if = "std::ops::Not::not")]
        h264: bool,
    },
    Join {
        channel_id: ChannelId,
        /// Of the channel, or the one around it that needs it. Once is enough for as long as the
        /// connection lasts and the password stays the same.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        password: Option<String>,
    },
    /// SDP offer for the one media session of this connection.
    MediaOffer {
        sdp: String,
        /// How many of the audio sections the client receives in are for the sound of screens:
        /// the first ones, before those for voices. At most what the welcome allows; older
        /// clients leave it out and hear it among the voices.
        #[serde(default, skip_serializing_if = "is_zero")]
        screen_sound_slots: u32,
    },
    /// Answered at once with a pong of the same `id`, so that clients can measure the time
    /// there and back. Only to servers that say `ping` in their welcome.
    Ping {
        id: u32,
    },
    SetState {
        muted: bool,
        deafened: bool,
        /// Nobody has used the computer for a while, or the user said so. Moves the user to the
        /// AFK channel, if there is one, and back afterwards.
        #[serde(default)]
        away: bool,
    },
    /// Who hears packets that carry `id` as CSRC, which are heard by nobody else. Replaces the
    /// previous choice, whose packets are dropped from then on. Empty lists end whispering.
    SetWhisper {
        id: u32,
        #[serde(default)]
        session_ids: Vec<SessionId>,
        /// Everyone who is in one of them at the time of speaking.
        #[serde(default)]
        channel_ids: Vec<ChannelId>,
    },
    /// Shows the own screen to whoever wants to see it in the channel. Ends when the user
    /// goes or is moved elsewhere.
    SetSharing {
        sharing: bool,
    },
    /// Shows the own webcam to whoever wants to see it in the channel, like the screen.
    SetCamera {
        camera: bool,
    },
    /// Whose screens to receive: `session_ids`, at most [`MAX_WATCHED`] of them, or with older
    /// clients `session_id` for one. Neither for none. With `sound`, their sound as well, if
    /// they share it. Webcams are ids with [`CAMERA`]; with them, at most [`MAX_VIEWS`] in all.
    Watch {
        #[serde(default)]
        session_id: Option<SessionId>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        session_ids: Option<Vec<SessionId>>,
        #[serde(default, skip_serializing_if = "std::ops::Not::not")]
        sound: bool,
    },
    /// Fails if the sender has just been moved elsewhere, so that nothing ends up in a
    /// channel it was not meant for.
    SendChannelMessage {
        channel_id: ChannelId,
        text: String,
    },
    SendPrivateMessage {
        session_id: SessionId,
        text: String,
    },
    /// Offers a file to everyone in the own channel, or with `session_id` to one person. The file
    /// itself goes directly between the clients, see `docs/protocol.md`.
    OfferFile {
        #[serde(default)]
        channel_id: Option<ChannelId>,
        #[serde(default)]
        session_id: Option<SessionId>,
        name: String,
        size: u64,
        /// Chosen by the sender, who gets it back in `FileOffered` to know which file is meant.
        #[serde(default)]
        token: u32,
        /// A folder with everything in it rather than one file; `size` is all of it together.
        #[serde(default)]
        folder: bool,
    },
    /// The receiver wants it. Both then get `FilePeer` and connect to each other.
    AcceptFile {
        offer_id: u32,
    },
    /// By the sender: nobody else can accept it any more. Running transfers go on.
    CancelFile {
        offer_id: u32,
    },
    /// Passed on to the other side of an accepted offer: what WebRTC needs to connect.
    FileSignal {
        offer_id: u32,
        session_id: SessionId,
        signal: serde_json::Value,
    },
    /// Temporary channels disappear with their last user, and the creator joins at once.
    CreateChannel {
        name: String,
        temporary: bool,
        /// Top level if missing.
        #[serde(default)]
        parent_id: Option<ChannelId>,
        /// What others need to join, besides being allowed to where it is. Only for temporary
        /// ones; none if missing or empty.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        password: Option<String>,
    },
    /// Includes all subchannels.
    DeleteChannel {
        channel_id: ChannelId,
    },
    MoveUser {
        session_id: SessionId,
        channel_id: ChannelId,
    },
    Kick {
        session_id: SessionId,
        #[serde(default)]
        reason: String,
    },
    Ban {
        session_id: SessionId,
        #[serde(default)]
        reason: String,
        /// Forever if missing.
        #[serde(default)]
        minutes: Option<u32>,
    },
    /// Keeps somebody from being heard, or lets them be heard again. Lasts until it is lifted, also
    /// after they connect again.
    MuteUser {
        session_id: SessionId,
        muted: bool,
    },
    /// Asks for the pictures of icons, each answered with `ChannelIcon` once per connection.
    GetChannelIcons {
        icons: Vec<String>,
    },
}

/// A profile's key for one server, and its signature of [`login_message`].
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Identity {
    /// Ed25519, 32 bytes in Base64.
    pub public_key: String,
    /// Ed25519, 64 bytes in Base64.
    pub signature: String,
    /// Which server the client sees; then the signature is of [`bound_login_message`]. Only for
    /// servers that ask for it in the challenge.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub server: Option<SeenServer>,
}

/// The server at the other end of the encrypted connection, as the client sees it.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SeenServer {
    /// SHA-256 of the public key in its certificate, as in links.
    pub key: String,
    /// The name the client connected to, in lower case. Only if an authority signed the certificate
    /// for that name, otherwise empty.
    #[serde(default)]
    pub host: String,
}

/// What a profile signs to log in to servers from before 0.1.31. A server that somebody visits
/// could get it signed for another one.
pub fn login_message(nonce: &str, server_id: &str) -> String {
    format!("openspeak login v1\n{nonce}\n{server_id}")
}

/// What a profile signs to log in: unique for this connection, this server and its certificate.
pub fn bound_login_message(nonce: &str, server_id: &str, seen: &SeenServer) -> String {
    format!("openspeak login v2\n{nonce}\n{server_id}\n{}\n{}", seen.key, seen.host)
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", content = "data", rename_all = "snake_case")]
pub enum ServerMessage {
    /// The first message on a connection. Profiles sign it in their hello.
    Challenge {
        /// Random, in Base64.
        nonce: String,
        /// Stays the same for this server. Clients derive the profile's key for this server
        /// from it, so that servers cannot recognize people from other servers.
        server_id: String,
        /// The server checks which certificate the client sees, see [`Identity::server`].
        #[serde(default, skip_serializing_if = "std::ops::Not::not")]
        bound: bool,
    },
    Welcome {
        session_id: SessionId,
        server_name: String,
        channels: Vec<Channel>,
        /// Everyone connected, including the receiver of this message.
        users: Vec<User>,
        /// Limit for a shared screen in kbit/s. 0 if screens cannot be shared here.
        #[serde(default)]
        max_screen_kbps: u32,
        /// Whether files can be sent here.
        #[serde(default)]
        files: bool,
        /// How many screens a client can watch at once. Missing from older servers, which
        /// allow one.
        #[serde(default)]
        max_watched: u32,
        /// Whether a second audio section in the media offer carries the sound of the own
        /// screen. Older servers would take it for voice.
        #[serde(default)]
        screen_sound: bool,
        /// How many screens and webcams a client can receive at once, if it offers that many
        /// video sections; 0 from servers without webcams.
        #[serde(default)]
        max_views: u32,
        /// How many audio sections the client may offer for the sound of screens, so that it
        /// takes no place of a voice; see `ClientMessage::MediaOffer`. 0 from older servers,
        /// which put it among the voices.
        #[serde(default)]
        screen_sound_slots: u32,
        /// Whether the server answers pings. Older servers would refuse them as unknown.
        #[serde(default)]
        ping: bool,
        /// Whether temporary channels can have a password. Older servers would ignore it, and let
        /// everybody in.
        #[serde(default)]
        temporary_passwords: bool,
    },
    MediaAnswer {
        sdp: String,
    },
    /// The answer to a ping.
    Pong {
        id: u32,
    },
    UserJoined {
        user: User,
    },
    UserLeft {
        session_id: SessionId,
    },
    UserMoved {
        session_id: SessionId,
        channel_id: ChannelId,
    },
    UserState {
        session_id: SessionId,
        muted: bool,
        deafened: bool,
        #[serde(default)]
        away: bool,
    },
    UserSharing {
        session_id: SessionId,
        sharing: bool,
    },
    UserCamera {
        session_id: SessionId,
        camera: bool,
    },
    /// Muted by a moderator: not heard, whatever the user does.
    UserSilenced {
        session_id: SessionId,
        silenced: bool,
    },
    /// The symbols next to somebody's name have changed.
    UserBadges {
        session_id: SessionId,
        admin: bool,
        badges: Vec<Badge>,
    },
    /// The server has a new name, given by an administrator.
    ServerRenamed {
        name: String,
    },
    /// The most a shared screen may use from now on, in kbit/s, when the administrator changes
    /// it. Never 0: whether screens can be shared at all does not change while connected.
    ScreenLimit {
        max_screen_kbps: u32,
    },
    /// Who is watching the screen of the receiver, after every change.
    Watchers {
        session_ids: Vec<SessionId>,
        /// Who is watching the webcam of the receiver.
        #[serde(default)]
        camera_ids: Vec<SessionId>,
        /// Whether all of them can show H.264, which then may be sent instead of VP9. True if
        /// nobody watches, false from servers that cannot forward it.
        #[serde(default)]
        h264: bool,
    },
    /// Goes to everyone in the channel, including the sender.
    ChannelMessage {
        /// 0 for a bot that is not connected, see `bot_name`.
        from: SessionId,
        channel_id: ChannelId,
        text: String,
        /// The bot that wrote through the HTTP API without being connected.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        bot_name: Option<String>,
        /// From those in charge to everybody, wherever they are. `bot_name` is the name of the
        /// server then, which older clients show.
        #[serde(default, skip_serializing_if = "std::ops::Not::not")]
        announcement: bool,
    },
    /// Goes to the receiver and, as a confirmation, to the sender.
    PrivateMessage {
        from: SessionId,
        to: SessionId,
        text: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        bot_name: Option<String>,
    },
    /// To the sender, as a confirmation, and to everyone it is for.
    FileOffered {
        offer_id: u32,
        from: SessionId,
        /// For everyone in it at the time of offering.
        #[serde(default)]
        channel_id: Option<ChannelId>,
        /// For this person.
        #[serde(default)]
        to: Option<SessionId>,
        name: String,
        size: u64,
        /// The one of `OfferFile`, only in the confirmation for the sender.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        token: Option<u32>,
        #[serde(default)]
        folder: bool,
    },
    /// The sender has withdrawn it, or left.
    FileCancelled {
        offer_id: u32,
    },
    /// To both sides when an offer is accepted: whom to connect to and how.
    FilePeer {
        offer_id: u32,
        session_id: SessionId,
        /// Sends the file if true, receives it otherwise.
        sending: bool,
        ice: Vec<IceServer>,
    },
    FileSignal {
        offer_id: u32,
        from: SessionId,
        signal: serde_json::Value,
    },
    ChannelCreated {
        channel: Channel,
    },
    ChannelChanged {
        channel: Channel,
    },
    /// Users in it have been moved before.
    ChannelRemoved {
        channel_id: ChannelId,
    },
    ChannelIcon {
        /// As in [`Channel::icon`] and [`Badge::icon`].
        icon: String,
        /// A PNG of 64 x 64 pixels in Base64.
        png: String,
    },
    /// What the receiver may do. Sent after `Welcome` and after every change.
    Permissions {
        server: Vec<Permission>,
        /// Only channels where the list differs from `server`.
        channels: Vec<ChannelPermissions>,
    },
    Error {
        code: ErrorCode,
        message: String,
        /// With `unsupported_version` and `profile_required`: [`OLDEST_CLIENT`]. Clients that do
        /// not speak this protocol still read it, to offer an update.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        client: Option<String>,
    },
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Channel {
    pub id: ChannelId,
    pub name: String,
    #[serde(default)]
    pub temporary: bool,
    /// The channel this one is in, if it is a subchannel. May come later in a list.
    #[serde(default)]
    pub parent_id: Option<ChannelId>,
    /// Where users who are away are moved to. At most one channel has it.
    #[serde(default)]
    pub afk: bool,
    /// Names its picture: the SHA-256 of the file in hexadecimal. See `GetChannelIcons`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub icon: Option<String>,
    /// A password leads into it, for those who may not join otherwise: its own, or that of the
    /// channel around it.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub password: bool,
}

/// A STUN server, and a TURN relay if `username` is given. Credentials expire after some hours.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct IceServer {
    /// IP address and UDP port.
    pub address: String,
    #[serde(default)]
    pub username: Option<String>,
    #[serde(default)]
    pub credential: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ChannelPermissions {
    pub channel_id: ChannelId,
    pub permissions: Vec<Permission>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct User {
    pub session_id: SessionId,
    pub nickname: String,
    /// Missing on servers without a database.
    #[serde(default)]
    pub account_id: Option<AccountId>,
    /// Of the profile's key, such as 7F3A-91C2-4B5D-0E11; tells apart people with the same
    /// name. Missing for accounts with a password and bots.
    #[serde(default)]
    pub fingerprint: Option<String>,
    pub channel_id: ChannelId,
    pub muted: bool,
    pub deafened: bool,
    #[serde(default)]
    pub sharing: bool,
    /// Shows the webcam.
    #[serde(default)]
    pub camera: bool,
    #[serde(default)]
    pub away: bool,
    /// A program, logged in with a key.
    #[serde(default)]
    pub bot: bool,
    /// Muted by a moderator.
    #[serde(default)]
    pub silenced: bool,
    /// May manage permissions, and with that get any right.
    #[serde(default)]
    pub admin: bool,
    /// Of their groups that have a picture.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub badges: Vec<Badge>,
}

/// A group that shows next to the names of its members.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Badge {
    pub name: String,
    /// Like [`Channel::icon`].
    pub icon: String,
    /// The group is what makes administrators, so its picture can stand for that.
    #[serde(default)]
    pub admin: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ErrorCode {
    UnsupportedVersion,
    BadMessage,
    NotAuthenticated,
    AuthenticationFailed,
    InvalidNickname,
    NicknameInUse,
    ServerFull,
    UnknownChannel,
    MediaFailed,
    /// The nickname belongs to an account, or to a profile with rights.
    AccountRequired,
    /// Only profiles, accounts and bots may log in; this client is too old.
    ProfileRequired,
    TooManyAttempts,
    /// The profile signed that it sees another server: somebody passes on the login, or a proxy in
    /// front of the server uses a certificate that the server does not know of.
    WrongServer,
    /// Text messages came too quickly; this one was not delivered.
    TooManyMessages,
    /// Far more of anything than people cause; the connection ends.
    Flooding,
    /// The user changed the channel too often in a short time and stays where they are.
    TooManyChannelChanges,
    /// Only after `Join`: the channel needs a password, and there was none or a wrong one.
    ChannelPassword,
    Kicked,
    Banned,
    PermissionDenied,
    InvalidRequest,
    NameTaken,
    NotFound,
    /// The database is missing or does not answer.
    Unavailable,
    /// Only in the HTTP API: the password is right, and the account also needs the code from
    /// its authenticator app.
    TwoFactorRequired,
}

#[derive(Debug, thiserror::Error)]
pub enum DecodeError {
    #[error("protocol version {0} is not supported, expected {PROTOCOL_VERSION}")]
    Version(u32),
    #[error("malformed message: {0}")]
    Malformed(#[from] serde_json::Error),
}

#[derive(Serialize)]
struct Envelope<'a, T> {
    v: u32,
    #[serde(flatten)]
    message: &'a T,
}

#[derive(Deserialize)]
struct VersionOnly {
    v: u32,
}

pub fn encode<T: Serialize>(message: &T) -> String {
    serde_json::to_string(&Envelope { v: PROTOCOL_VERSION, message })
        .expect("protocol messages always serialize")
}

/// The version is checked first, so a newer peer gets a version error rather
/// than a confusing complaint about an unknown message.
pub fn decode<T: DeserializeOwned>(text: &str) -> Result<T, DecodeError> {
    let VersionOnly { v } = serde_json::from_str(text)?;
    if v != PROTOCOL_VERSION {
        return Err(DecodeError::Version(v));
    }
    Ok(serde_json::from_str(text)?)
}

impl ClientMessage {
    /// To a channel that needs no password.
    pub fn join(channel_id: ChannelId) -> Self {
        Self::Join { channel_id, password: None }
    }

    /// For a temporary channel that needs no password.
    pub fn temporary_channel(name: &str, parent_id: Option<ChannelId>) -> Self {
        Self::CreateChannel { name: name.into(), temporary: true, parent_id, password: None }
    }
}

fn is_zero(n: &u32) -> bool {
    *n == 0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wire_format_is_stable() {
        let text = encode(&ClientMessage::join(3));
        assert_eq!(text, r#"{"v":2,"type":"join","data":{"channel_id":3}}"#);
        assert_eq!(decode::<ClientMessage>(&text).unwrap(), ClientMessage::join(3));
    }

    #[test]
    fn a_password_is_only_there_if_needed() {
        let join = ClientMessage::Join { channel_id: 3, password: Some("abc".into()) };
        let text = encode(&join);
        assert_eq!(text, r#"{"v":2,"type":"join","data":{"channel_id":3,"password":"abc"}}"#);
        assert_eq!(decode::<ClientMessage>(&text).unwrap(), join);
        // Servers from before there were any do not say so.
        let channel: Channel = serde_json::from_str(r#"{"id":1,"name":"Lobby"}"#).unwrap();
        assert!(!channel.password);
        assert!(!serde_json::to_string(&channel).unwrap().contains("password"));
    }

    #[test]
    fn older_clients_are_not_away() {
        let text = r#"{"v":2,"type":"set_state","data":{"muted":true,"deafened":false}}"#;
        assert_eq!(
            decode::<ClientMessage>(text).unwrap(),
            ClientMessage::SetState { muted: true, deafened: false, away: false }
        );
    }

    #[test]
    fn version_is_checked_before_content() {
        let err = decode::<ClientMessage>(r#"{"v":3,"type":"from_the_future"}"#).unwrap_err();
        assert!(matches!(err, DecodeError::Version(3)));
    }

    #[test]
    fn rejects_missing_version_and_unknown_type() {
        for text in [r#"{"type":"join","data":{"channel_id":3}}"#, r#"{"v":2,"type":"nope"}"#, "x"]
        {
            assert!(matches!(decode::<ClientMessage>(text), Err(DecodeError::Malformed(_))));
        }
    }
}

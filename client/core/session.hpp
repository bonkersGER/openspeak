#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/file_transfer.hpp"
#include "core/profile.hpp"

namespace openspeak {

class AudioEngine;
class ScreenEngine;
class ScreenSound;

/// A group that shows its picture next to the names of its members.
struct Badge {
    std::string name;
    std::string icon;  ///< Like Channel::icon.
    bool admin = false;  ///< The group makes administrators, so its picture stands for that.
};

struct User {
    std::uint32_t sessionId = 0;
    std::string nickname;
    std::optional<std::uint32_t> accountId;  ///< Missing on servers without a database.
    /// Of a profile's key, such as 7F3A-91C2-4B5D-0E11. Missing for accounts with a password and bots.
    std::string fingerprint;
    std::uint32_t channelId = 0;
    bool muted = false;
    bool deafened = false;
    bool sharing = false;  ///< Their screen can be watched by those in the same channel.
    bool away = false;  ///< Nobody has used their computer for a while, or they said so.
    bool bot = false;  ///< A program, logged in with a key.
    bool silenced = false;  ///< Muted by a moderator: not heard until they leave.
    bool camera = false;  ///< Their webcam can be watched by those in the same channel.
    bool admin = false;  ///< May manage permissions, and with that get any right.
    std::vector<Badge> badges;
};

/// The id of somebody's webcam in Session::watch and ScreenEngine::Viewer: their session id
/// with the highest bit set.
constexpr std::uint32_t kCamera = 0x8000'0000;

struct Channel {
    std::string name;
    bool temporary = false;  ///< Disappears with the last user in it.
    std::optional<std::uint32_t> parentId;  ///< The channel it is in, unless on the top level.
    bool afk = false;  ///< Where the server moves those who are away.
    /// Names its picture: the SHA-256 of the file in hexadecimal. Empty without one, see
    /// Session::requestIcons.
    std::string icon;
    /// Whoever may not join it gets in with a password, see Session::join.
    bool password = false;
};

/// Names of the protocol for what a user may do.
namespace permission {
inline constexpr const char* kJoin = "join";
inline constexpr const char* kSpeak = "speak";
/// Talking to chosen people only. Server-wide it covers single people.
inline constexpr const char* kWhisper = "whisper";
inline constexpr const char* kWrite = "write";  ///< Server-wide it covers private messages.
inline constexpr const char* kShareScreen = "share_screen";
inline constexpr const char* kWebcam = "webcam";
/// Server-wide it covers single people.
inline constexpr const char* kSendFiles = "send_files";
/// Speaking so that the others are turned down for those who hear it.
inline constexpr const char* kPrioritySpeaker = "priority_speaker";
inline constexpr const char* kCreateTemporaryChannels = "create_temporary_channels";
inline constexpr const char* kManageChannels = "manage_channels";
inline constexpr const char* kMoveUsers = "move_users";
inline constexpr const char* kKick = "kick";
inline constexpr const char* kBan = "ban";
inline constexpr const char* kMuteUsers = "mute_users";
}  // namespace permission

/// What we may do, as announced by the server. It decides; this is only for display.
struct Permissions {
    std::set<std::string> server;
    std::map<std::uint32_t, std::set<std::string>> channels;  ///< Where different.

    bool can(const std::string& permission) const { return server.contains(permission); }
    bool can(const std::string& permission, std::uint32_t channel) const {
        const auto it = channels.find(channel);
        return (it == channels.end() ? server : it->second).contains(permission);
    }
};

/// What the server told us, kept up to date while connected.
struct ServerState {
    /// Far above what servers have: their web interface takes at most 10,000 people as the limit,
    /// and channels are at most five deep. A session ends if a server announces more people or
    /// channels, which would only keep the window from answering.
    static constexpr std::size_t kMaxUsers = 10'000;
    static constexpr std::size_t kMaxChannels = 5'000;
    static constexpr int kMaxDepth = 16;

    std::uint32_t ownSessionId = 0;
    std::string serverName;
    std::map<std::uint32_t, Channel> channels;
    std::map<std::uint32_t, User> users;
    Permissions permissions;
    /// Limit for a shared screen. 0 if the server does not support it.
    int maxScreenKbps = 0;
    bool files = false;  ///< Whether files can be sent.
    /// Screens that can be watched at once; older servers allow one.
    int maxWatched = 1;
    bool screenSound = false;  ///< Whether the sound of screens can be shared and heard.
    /// Screens and webcams that can be watched at once; 0 if the server has no webcams.
    int maxViews = 0;
    /// Streams to receive the sound of screens on apart from voices; 0 from older servers,
    /// which send it among the voices.
    int screenSoundSlots = 0;
    bool ping = false;  ///< Whether the server answers Session::ping.
    bool temporaryPasswords = false;  ///< Whether temporary channels can have a password.

    /// All channels by the one they are directly in; those on the top level have none. Every
    /// channel is in exactly one place, even if its parent is not known. No more than kMaxDepth are
    /// inside each other: what is deeper is on the top level.
    std::map<std::optional<std::uint32_t>, std::vector<std::uint32_t>> channelTree() const;
    /// Those directly in `parent`, or on the top level.
    std::vector<std::uint32_t> channelsIn(std::optional<std::uint32_t> parent) const;
};

struct TextMessage {
    std::uint32_t from = 0;  ///< 0 for a bot that is not connected, see `botName`.
    std::optional<std::uint32_t> to;  ///< Missing if it is for everyone in our channel.
    std::string text;
    std::string botName;  ///< Of a bot that wrote through the HTTP API without being connected.
    bool announcement = false;  ///< To everybody, from those who run the server; `from` is 0.
};

/// A file somebody wants to send, to our channel or to one person.
struct FileOffer {
    std::uint32_t offerId = 0;
    std::uint32_t from = 0;
    std::optional<std::uint32_t> channelId;
    std::optional<std::uint32_t> to;
    std::string name;  ///< Without folders, but not necessarily valid on this system.
    std::uint64_t size = 0;
    /// Only in our own offers: what we passed to Session::offerFile.
    std::optional<std::uint32_t> token;
    /// A folder with everything in it; `size` is all of it together.
    bool folder = false;
};

/// Somebody has accepted our offer, or we theirs: connect to them.
struct FilePeer {
    std::uint32_t offerId = 0;
    std::uint32_t sessionId = 0;
    bool sending = false;
    std::vector<IceServer> ice;
};

enum class CloseReason {
    /// The server did not let us in or threw us out; `code` says why. "too_much" is our own, for
    /// more people or channels than ServerState takes.
    Refused,
    Unreachable,
    /// No secure connection. `code` says why if it is the certificate: "unknown_certificate"
    /// before we trust one, "certificate_changed" for another key than the one we trust, and
    /// "certificate_not_public" for one of the server's own where an authority signed it before,
    /// and "certificate_now_public" the other way round.
    /// "server_elsewhere" if it says it is a server we know from another place, see
    /// Session::Config::knownServers.
    Untrusted,
    ProtocolMismatch,
    VoiceFailed,       ///< Signaling works, but the UDP connection does not.
    ServerClosed,
};

struct Closed {
    CloseReason reason = CloseReason::ServerClosed;
    std::string code;     ///< Error code of the protocol if refused.
    std::string message;  ///< English description.
    std::string client;   ///< The oldest client version the server takes, if it said so.
    /// Of the key in the certificate that was not trusted, see keyFingerprint().
    std::string fingerprint;
    /// What the server said it is, with "server_elsewhere".
    std::string serverId;
};

/// What Session::Config::trustedKey says for certificates an authority signed for the name.
inline constexpr const char* kPublicCertificate = "public";

/// What identifies a server: SHA-256 of the public key in its certificate (DER), in Base64 for
/// URLs, as servers show it. Empty if it is no certificate.
std::string keyFingerprint(const std::vector<std::byte>& certificate);

/// Called on network threads, one call at a time. Implementations must not block
/// and must not destroy the session.
class SessionListener {
public:
    virtual ~SessionListener() = default;
    virtual void onWelcome(const ServerState&) {}
    /// Voice can be sent and received from now on.
    virtual void onVoiceConnected() {}
    virtual void onUserJoined(const User&) {}
    virtual void onUserLeft(const User&) {}
    virtual void onUserChanged(const User&) {}
    /// Who is watching our screen.
    virtual void onWatchersChanged(const std::set<std::uint32_t>&) {}
    /// Who is watching our webcam.
    virtual void onCameraWatchersChanged(const std::set<std::uint32_t>&) {}
    /// Includes what we have written ourselves.
    virtual void onMessage(const TextMessage&) {}
    /// Includes what we offer ourselves.
    virtual void onFileOffered(const FileOffer&) {}
    /// Nobody can accept it any more.
    virtual void onFileCancelled(std::uint32_t offerId) { (void)offerId; }
    virtual void onFilePeer(const FilePeer&) {}
    /// For the FileTransfer with `from` for this offer.
    virtual void onFileSignal(std::uint32_t offerId, std::uint32_t from, const std::string& json) {
        (void)offerId;
        (void)from;
        (void)json;
    }
    /// The answer to Session::ping came after this many milliseconds.
    virtual void onPong(double milliseconds) { (void)milliseconds; }
    /// The picture behind a Channel::icon or Badge::icon, as the server sent it: supposedly a PNG file in Base64.
    virtual void onChannelIcon(const std::string& icon, const std::string& png) {
        (void)icon;
        (void)png;
    }
    /// Channels or our permissions are different from before.
    virtual void onServerChanged(const ServerState&) {}
    /// Something we asked for did not work. `code` is empty for errors of our own.
    virtual void onError(const std::string& code, const std::string& message) {
        (void)code;
        (void)message;
    }
    /// The connection is over. Nothing is called after this.
    virtual void onClosed(const Closed&) {}
};

/// A connection to a server: signaling over WebSocket, voice over WebRTC.
class Session {
public:
    struct Config {
        std::string url;  ///< ws://host:port/ws or wss://...
        std::string nickname;
        /// Of the server, or of the account called `nickname` if `account` is set.
        std::string password;
        /// The password belongs to the account called `nickname`, not to the server.
        bool account = false;
        /// The certificate we trust: the keyFingerprint() of the one the server made for itself,
        /// kPublicCertificate for any an authority signed for its name, or empty if we have not
        /// trusted one yet. ws:// only goes to this computer and needs none.
        std::string trustedKey;
        /// Who we are. Servers only let in profiles, accounts and bots.
        std::optional<Profile> profile;
        /// Where we have met servers before, by the id they gave: the URLs, and the
        /// keyFingerprint() of their certificates. The profile only logs in to a known id at one
        /// of its URLs or with one of its keys. Otherwise the server we connect to could pass
        /// on the challenge of another one, and log in there as us with our answer.
        std::map<std::string, std::set<std::string>> knownServers;
    };
    struct Identity {
        /// What the server calls itself; empty before it did, and if we did not log in to that id.
        std::string id;
        std::string key;  ///< The keyFingerprint() of its certificate; empty on ws://.
    };

    /// Connects in the background. Engines and listener must outlive the session. Without
    /// `screen`, screens and webcams are neither sent nor received; without `camera`, our own
    /// webcam is not sent.
    /// Throws std::invalid_argument if the URL makes no sense, or is unencrypted to elsewhere.
    Session(Config config, AudioEngine& engine, SessionListener& listener,
            ScreenEngine* screen = nullptr, ScreenSound* sound = nullptr, ScreenEngine* camera = nullptr);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    /// What Config::trustedKey should be next time: kPublicCertificate or the fingerprint of
    /// the key the server showed. Empty before it showed one, and on ws://.
    std::string certificate() const;
    /// Who we are connected to, for Config::knownServers.
    Identity identity() const;

    /// `password` opens a channel that needs one, see Channel::password. The server remembers that it
    /// was right until the connection ends or the password changes.
    void join(std::uint32_t channelId, const std::string& password = {});
    /// Asks for the pictures behind Channel::icon and Badge::icon, see SessionListener::onChannelIcon. The server
    /// sends each only once per session.
    void requestIcons(const std::vector<std::string>& icons);
    /// Measures the time to the server and back, see SessionListener::onPong. Does nothing on
    /// servers that do not answer, see ServerState::ping. Pings without answer are forgotten
    /// after a while.
    void ping();
    /// Being away moves us to the AFK channel, if the server has one, and back afterwards.
    void setState(bool muted, bool deafened, bool away = false);
    /// Chooses who hears us while AudioEngine::setWhispering is on: these people and everyone
    /// in these channels. Nobody if both are empty.
    void setWhisper(const std::set<std::uint32_t>& users, const std::set<std::uint32_t>& channels);
    /// Lets others in our channel watch what ScreenEngine is given. Ends by itself when we
    /// change the channel, which User::sharing tells.
    void setSharing(bool sharing);
    /// Lets others in our channel watch what the camera engine is given. Ends by itself when
    /// we change the channel, which User::camera tells.
    void setCamera(bool on);
    /// Whose screens to receive, at most ServerState::maxWatched of them, and webcams as
    /// their session id | kCamera, at most ServerState::maxViews in all. Each ends when they
    /// stop, or one of us goes elsewhere.
    void watch(const std::vector<std::uint32_t>& sessionIds);
    /// Fails if we are not in that channel any more.
    void writeToChannel(std::uint32_t channelId, const std::string& text);
    void writeToUser(std::uint32_t sessionId, const std::string& text);
    /// To everyone in our channel, or to one person. `token` comes back in our FileOffer, so
    /// that we know which file it is about. A `folder` is offered as one, `size` being all of it.
    void offerFile(std::optional<std::uint32_t> channelId, std::optional<std::uint32_t> to,
                   const std::string& name, std::uint64_t size, std::uint32_t token, bool folder = false);
    void acceptFile(std::uint32_t offerId);
    /// Withdraws our offer. Running transfers go on.
    void cancelFile(std::uint32_t offerId);
    void sendFileSignal(std::uint32_t offerId, std::uint32_t to, const std::string& signal);
    /// `password` is what others need to join, only for temporary channels and only if
    /// ServerState::temporaryPasswords says so: other servers would let everybody in.
    void createChannel(const std::string& name, bool temporary,
                       std::optional<std::uint32_t> parent = std::nullopt, const std::string& password = {});
    /// Includes its subchannels.
    void deleteChannel(std::uint32_t channelId);
    void moveUser(std::uint32_t sessionId, std::uint32_t channelId);
    void kick(std::uint32_t sessionId, const std::string& reason);
    /// Keeps them from being heard until they leave, or lets them be heard again.
    void muteUser(std::uint32_t sessionId, bool muted);
    /// Forever without `minutes`.
    void ban(std::uint32_t sessionId, const std::string& reason, std::optional<std::uint32_t> minutes);
    ServerState state() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace openspeak

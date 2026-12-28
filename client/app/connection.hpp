#pragma once

#include <QHash>
#include <QImage>
#include <QElapsedTimer>
#include <QObject>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include "app/picture.hpp"
#include "app/audio.hpp"
#include "app/settings.hpp"
#include "core/file_transfer.hpp"
#include "core/screen_engine.hpp"
#include "core/screen_sound.hpp"
#include "core/session.hpp"

namespace openspeak::app {

/// A file or folder on its way to somebody or from somebody, for display.
struct Transfer {
    /// Waiting for one of the transfers at once that the settings allow, here or at the sender.
    enum class Status { Waiting, Connecting, Running, Done, Failed, Cancelled };
    std::uint64_t id = 0;
    std::uint32_t offerId = 0;
    std::uint32_t peer = 0;
    QString peerName;
    QString name;
    QString path;  ///< Where it is read from, or saved to.
    QString part;  ///< Where it is written until it is complete, next to `path`; made for it alone.
    bool sending = false;
    std::uint64_t size = 0;
    std::uint64_t bytes = 0;
    Status status = Status::Connecting;
    bool relayed = false;  ///< Through the server, as no direct connection was possible.
    bool folder = false;
    double bytesPerSecond = 0;  ///< Lately, 0 until known.
    QString error;              ///< English, for the log.

    /// Seconds until it is done at the current speed, if known.
    std::optional<double> secondsLeft() const {
        if (status != Status::Running || bytesPerSecond <= 0)
            return std::nullopt;
        return static_cast<double>(size - std::min(bytes, size)) / bytesPerSecond;
    }
};

/// The connection to a server as seen by the user interface: lives on its thread,
/// survives interruptions by connecting again, and keeps mute state, channel and
/// volumes across them.
class Connection : public QObject {
    Q_OBJECT

public:
    enum class State {
        Offline,
        Connecting,    ///< First attempt; failures end in Offline.
        Online,
        Reconnecting,  ///< Was online and is trying to get back.
    };

    explicit Connection(Audio& audio, QObject* parent = nullptr);
    ~Connection() override;

    /// Passwords of channels on one server.
    using ChannelPasswords = std::map<std::uint32_t, QString>;

    /// `password` is the server's, if it has one. The server recognizes us by `profile`. Goes to
    /// `channel` if that is still there. `channelPasswords` are known from earlier.
    void open(const ServerAddress& server, const QString& nickname, const QString& password,
              const Profile& profile, std::optional<std::uint32_t> channel = std::nullopt,
              const ChannelPasswords& channelPasswords = {});
    void close();
    /// After certificateUnknown(): trusts the certificate with this key from now on, and connects
    /// again as before. Does nothing if `server` is not the one of the last attempt any more, as a
    /// link may have led elsewhere while the user was asked.
    void trustAndRetry(const ServerAddress& server, const QString& fingerprint);
    /// After serverKnownElsewhere(): takes the server for that one from now on, and connects again.
    /// With the same limit.
    void acceptServerAndRetry(const ServerAddress& server, const QString& serverId);

    /// How loud somebody is for this user.
    struct Volume {
        int percent = 100;
        bool muted = false;
    };

    State state() const { return state_; }
    bool voiceReady() const { return voiceReady_; }
    const ServerState& server() const { return server_; }
    const User* self() const;

    /// A link that brings others here, see serverOfLink().
    QString invitation() const;
    /// Whether the server was reached by an address that works only on this computer.
    bool isLocal() const { return address_.isLocal(); }

    /// A channel that is locked() opens with `password`, or else with the one that worked before.
    /// Without any, or if it is wrong, channelPasswordNeeded() follows. With `keep` it is to be
    /// remembered for longer than until OpenSpeak quits, see channelPasswordWorked().
    void join(std::uint32_t channelId, const QString& password = {}, bool keep = false);
    enum class PasswordWanted {
        First,    ///< None is known.
        Wrong,    ///< The one just entered was wrong.
        Changed,  ///< The one that used to work does not any more.
    };
    /// Whether a password would let us into this channel, which is closed to us without it. Not
    /// while we are in it: we may stay when the password changes, or when others have moved us there.
    bool locked(std::uint32_t channelId) const;
    /// The same, and we do not know the password.
    bool needsPassword(std::uint32_t channelId) const;
    /// The channel whose password opens this one next. A temporary channel can have one of its own,
    /// but that of the channel around it comes first.
    std::uint32_t passwordChannel(std::uint32_t channelId) const;
    /// The picture of a channel, null without one or until it has arrived.
    QImage iconOf(const Channel& channel) const { return icons_.value(QByteArray::fromStdString(channel.icon)); }
    QImage iconOf(const Badge& badge) const { return icons_.value(QByteArray::fromStdString(badge.icon)); }
    bool muted() const { return muted_; }
    bool deafened() const { return deafened_; }
    void setMuted(bool muted);
    void setDeafened(bool deafened);
    /// Others see it, and the server may move us to its AFK channel and back.
    bool away() const { return away_; }
    void setAway(bool away);

    /// Whether we may speak with priority in the channel we are in.
    bool mayPrioritySpeak() const;

    /// Whether the server would let us do this, in a channel or in general.
    bool can(const char* permission) const { return server_.permissions.can(permission); }
    bool can(const char* permission, std::uint32_t channel) const {
        return server_.permissions.can(permission, channel);
    }
    /// Who hears us while Audio::whisperHeld. People and channels that disappear, or that we
    /// may not whisper to any more, are taken out.
    const std::set<std::uint32_t>& whisperUsers() const { return whisperUsers_; }
    const std::set<std::uint32_t>& whisperChannels() const { return whisperChannels_; }
    void setWhisperToUser(std::uint32_t sessionId, bool chosen);
    void setWhisperToChannel(std::uint32_t channelId, bool chosen);
    void clearWhisper();

    /// Where to submit pictures while sharing().
    ScreenEngine& screen() { return screen_; }
    bool screensSupported() const { return server_.maxScreenKbps > 0; }
    bool mayShare() const;
    /// Lets the others in our channel watch. Ends when we change the channel, are not allowed
    /// to any more, or lose the connection.
    /// With `sound`, the sound recorded into screenSound() is shared as well.
    void startSharing(const ScreenEngine::Quality& quality, bool sound = false);
    /// From now on, other pictures are shared, in this quality; whoever watches goes on watching.
    /// Nothing submitted before is sent after this.
    void changeSharing(const ScreenEngine::Quality& quality, bool sound);
    ScreenSound& screenSound() { return sound_; }
    /// How loud the sound of somebody's screen is played. Kept across connections.
    int screenVolumeOf(const User& user) const;
    bool screenMutedOf(const User& user) const;
    void setScreenVolumeOf(const User& user, int percent, bool muted);
    void stopSharing();
    bool sharing() const { return wantsToShare_; }
    const std::set<std::uint32_t>& watchers() const { return watchers_; }
    bool mayWatch(const User& user) const;

    /// Where to submit pictures of the webcam while cameraOn().
    ScreenEngine& camera() { return camera_; }
    bool camerasSupported() const { return server_.maxViews > 0; }
    bool mayShowCamera() const;
    /// Lets the others in our channel watch our webcam. Ends when we change the channel or are
    /// not allowed any more.
    void startCamera();
    void stopCamera();
    bool cameraOn() const { return wantsCamera_; }
    const std::set<std::uint32_t>& cameraWatchers() const { return cameraWatchers_; }
    bool mayWatchCamera(const User& user) const;
    /// Which webcams `purpose` wants to receive, the most important first. All purposes together
    /// get as many as the server allows next to the screens watched.
    void watchCameras(const QString& purpose, std::vector<std::uint32_t> sessionIds);
    /// The webcams we receive.
    const std::vector<std::uint32_t>& cameras() const { return cameras_; }
    bool isWatchingCamera(std::uint32_t sessionId) const { return std::ranges::find(cameras_, sessionId) != cameras_.end(); }
    /// How many webcams can be received next to the screens watched now.
    int cameraRoom() const;
    /// Whose screen to show. Ends by itself when it is not there any more.
    /// Adds a screen to those we watch. Over the limit of the server, the one watched longest
    /// makes way for it.
    void watch(std::uint32_t sessionId);
    void stopWatching(std::uint32_t sessionId);
    void stopWatching();
    /// In the order they were chosen.
    const std::vector<std::uint32_t>& watching() const { return watching_; }
    bool isWatching(std::uint32_t sessionId) const { return std::ranges::find(watching_, sessionId) != watching_.end(); }
    /// How many at once.
    int maxWatched() const { return server_.maxWatched; }

    /// Whether files can be sent on this server, and whether we may: to our channel, or to
    /// single people without `channel`.
    bool filesSupported() const { return server_.files; }
    bool maySendFiles(std::optional<std::uint32_t> channel) const;
    /// Offers the file or folder to everyone in our channel, or to one person. False if it cannot
    /// be read or is empty.
    enum class NotOffered { Unusable, Moved };
    /// `refused` is called if it cannot be sent, for a folder later, as that is read first: or if
    /// we have gone to another channel or connection meanwhile.
    void offerFile(const QString& path, std::optional<std::uint32_t> to, std::function<void(NotOffered)> refused);
    /// What somebody else offers that we can still accept.
    const FileOffer* offer(std::uint32_t offerId) const;
    /// Receives the file or folder into `path`, which is replaced once everything has arrived.
    void acceptFile(std::uint32_t offerId, const QString& path);
    /// How many files may go out and come in at once; the others wait.
    void setTransferLimits(int uploads, int downloads);
    const std::vector<Transfer>& transfers() const { return transfers_; }
    void cancelTransfer(std::uint64_t id);
    /// Forgets those that are over.
    void clearTransfers();
    /// For tests, which have no other way to try the relay of the server.
    void setRelayOnly(bool relayOnly) { relayOnly_ = relayOnly; }
    /// For tests, which do not wait that long.
    void setConnectTimeout(std::chrono::milliseconds timeout) { connectTimeout_ = timeout; }

    void writeToChannel(const QString& text);  ///< The one we are in.
    void writeTo(std::uint32_t sessionId, const QString& text);
    /// A temporary one can have a `password`, see ServerState::temporaryPasswords.
    void createChannel(const QString& name, bool temporary,
                       std::optional<std::uint32_t> parent = std::nullopt, const QString& password = {});
    void deleteChannel(std::uint32_t channelId);
    void move(const User& user, std::uint32_t channelId) { move(std::vector{user}, channelId); }
    /// Many are moved a part at a time, as the server disconnects whoever sends too much at once.
    void move(const std::vector<User>& users, std::uint32_t channelId);
    void kick(const User& user, const QString& reason);
    void muteUser(const User& user, bool muted);
    void ban(const User& user, const QString& reason, std::optional<std::uint32_t> minutes);

    /// How loud somebody is played, in percent. Kept across connections and restarts: by the
    /// key of their profile, and by nickname for when that is unknown.
    int volumeOf(const User& user) const;
    void setVolumeOf(const User& user, int percent);
    /// Muted for us alone: we do not hear them, the others still do. Kept like volumeOf().
    bool mutedForMe(const User& user) const;
    void setMutedForMe(const User& user, bool muted);

    /// Measures the time to the server and back; pinged() tells it. Only on servers that answer.
    void ping();
    bool pingSupported() const { return server_.ping; }

    /// Ends as if the server had ended it like that. For tests of what the window makes of it.
    void closeForTest(const Closed& closed) { onClosed(closed); }

Q_SIGNALS:
    void stateChanged();
    /// Users or channels are different from before.
    void serverChanged();
    /// The picture of a channel has arrived.
    void iconsChanged();
    void whisperChanged();
    /// Sharing has started or ended, or somebody else is watching.
    void sharingChanged();
    void watchingChanged();
    void pictureArrived(std::uint32_t sharer, const SharedPicture& picture);
    /// Our webcam was turned on or off, or somebody else watches it.
    void cameraChanged();
    /// Which webcams we receive.
    void camerasChanged();
    void cameraPictureArrived(std::uint32_t sessionId, const QImage& picture);
    /// Somebody else in our channel has turned their webcam on.
    void cameraShown(const openspeak::User& user);
    /// Somebody else in our channel has begun to.
    void screenShared(const openspeak::User& user);
    void userJoined(const openspeak::User& user);
    void userLeft(const openspeak::User& user);
    void userMoved(const openspeak::User& user, std::uint32_t fromChannel);
    /// We are now in a channel that we went to ourselves, instead of being moved there.
    void channelChosen(std::uint32_t channelId);
    /// To be asked for, and given to join().
    void channelPasswordNeeded(std::uint32_t channelId, openspeak::app::Connection::PasswordWanted why);
    /// It opened these channels and is to be kept, as wished for in join().
    void channelPasswordWorked(const std::vector<std::uint32_t>& channelIds, const QString& password);
    /// The one kept for this channel is not right any more.
    void channelPasswordOutdated(std::uint32_t channelId);
    void messageReceived(const openspeak::TextMessage& message);
    /// Includes our own.
    void fileOffered(const openspeak::FileOffer& offer);
    void fileCancelled(std::uint32_t offerId);
    void transfersChanged();
    /// The answer to ping() came after this many milliseconds.
    void pinged(double milliseconds);
    void problem(const QString& message);
    /// The last message was not sent, and why.
    void messageRefused(const QString& reason);
    /// The connection ended for good. `reason` is empty if the user wanted it.
    void closed(const QString& reason);
    /// The server needs at least this version of OpenSpeak.
    void updateNeeded(const QString& version);
    /// The server's certificate is not trusted yet; closed() comes first. The user may compare
    /// `fingerprint` with what the server shows, and trust it with trustAndRetry().
    void certificateUnknown(const ServerAddress& server, const QString& fingerprint);
    /// Instead of the key we trust, the server has a certificate of an authority; closed() comes
    /// first. trustAndRetry() with kPublicCertificate accepts it.
    void certificateNowPublic(const ServerAddress& server);
    /// The server says it is one we know, but from other places than this one; closed() comes
    /// first. If the user knows better, acceptServerAndRetry() goes on.
    void serverKnownElsewhere(const ServerAddress& server, const QString& serverId, const QStringList& hosts);

private:
    struct Listener;

    void start();
    void stop();
    void retry();
    bool mayRetry(const ServerAddress& server) const;
    void setState(State state);
    void sendState();
    void sendWhisper();
    void checkWhisper();
    void checkWatching();
    /// Asks for the pictures of channels that we do not have yet.
    void requestIcons();
    void onChannelIcon(const std::string& icon, const std::string& png);
    void endSharing();
    void endCamera();
    void applyScreenVolume(const User& user);
    void applyVolume(const User& user);
    void endScreens();
    void onPicture(std::uint32_t sharer, std::shared_ptr<Picture> picture);
    void onWelcome(const ServerState& server);
    void onFileOffered(const FileOffer& offer);
    void onFilePeer(const FilePeer& peer);
    void onFileSignal(std::uint32_t offerId, std::uint32_t from, const std::string& signal);
    Transfer* transfer(std::uint64_t id);
    /// Called on the thread of the window, with what FileTransfer reported.
    void onTransferEnded(std::uint64_t id, const std::string& error);
    void endTransfers();
    void onClosed(const Closed& closed);
    QString explain(const Closed& closed) const;
    /// Text for an error code of the server; `message` if there is none.
    QString describe(const std::string& code, const std::string& message) const;

    Audio& audio_;
    Session::Config config_;
    ServerAddress address_;
    State state_ = State::Offline;
    bool voiceReady_ = false;
    ServerState server_;
    std::optional<std::uint32_t> wantedChannel_;
    std::optional<std::uint32_t> chosenChannel_;  ///< By join(), until we are there.
    /// The last attempt to join a channel, until the server has answered.
    struct Entry {
        std::uint32_t channel = 0;
        std::uint32_t lock = 0;  ///< Whose password it was, see passwordChannel().
        QString password;        ///< Sent along; empty if none was.
        bool entered = false;    ///< The password has just been entered, and did not work before.
        bool keep = false;
        bool returning = false;  ///< Not chosen now, but where we were before.
    };
    std::optional<Entry> entry_;
    void enter(Entry entry);
    /// After our rights have changed from what they were `before`: whether the password was right.
    void checkEntry(const Permissions& before);
    void onEntryRefused();
    QString channelPassword(std::uint32_t channelId) const;
    /// Those that worked while OpenSpeak is running, by the URL of the server.
    std::map<std::string, ChannelPasswords> channelPasswords_;
    QString createdPassword_;  ///< Of the channel we are creating, until we are in it.
    bool muted_ = false;
    bool deafened_ = false;
    bool away_ = false;
    /// Read from the settings once, by the key of the profile or the name.
    mutable QHash<QString, Volume> volumes_;
    const Volume& volume(const User& user) const;
    void storeVolume(const User& user, const Volume& volume);
    QHash<QByteArray, QImage> icons_;  ///< By Channel::icon and Badge::icon.
    std::set<std::string> requestedIcons_;  ///< In this session.
    std::set<std::uint32_t> whisperUsers_;
    std::set<std::uint32_t> whisperChannels_;

    struct OwnFile {
        QString path;
        QString name;
        std::uint64_t size = 0;
        std::vector<FileTransfer::Item> items;  ///< What it consists of, for a folder many.
        bool folder = false;
    };
    bool offer(OwnFile file, std::optional<std::uint32_t> to);
    /// Ends what is left of a transfer that is over.
    void drop(Transfer& t);
    /// It connects from now on, and fails if that takes too long: the other side may never answer.
    void expectConnection(Transfer& t);
    void endTransfersWith(std::uint32_t peer);
    /// Starts a transfer, or lets it wait if as many are running as allowed.
    void begin(std::uint64_t id, FilePeer peer);
    void startWaiting();
    int running(bool sending) const;
    /// Removes what a receiver had written so far.
    static void discard(Transfer& t);
    /// Makes an empty file or folder for what arrives, or returns false.
    static bool reserve(Transfer& t);
    /// `path`, or one like it if another transfer is going to write there.
    QString freePath(const QString& path) const;
    /// The session this person has now, also after connecting again. Numbers of sessions may
    /// belong to somebody else later, so moderation must not rely on them alone.
    std::optional<std::uint32_t> sessionOf(const User& user) const;
    /// Whom to move where, as soon as the server takes it.
    std::deque<std::pair<User, std::uint32_t>> moves_;
    std::chrono::steady_clock::time_point movesPaidUntil_;
    QTimer moveTimer_;
    void sendMoves();
    /// Somebody else's transfers that wait for us, by transfer.
    std::map<std::uint64_t, FilePeer> waitingPeers_;
    /// Offers we have accepted but not yet asked the server for, oldest first.
    std::vector<std::uint32_t> waitingAccepts_;
    int maxUploads_ = 3;
    int maxDownloads_ = 3;
    /// For the speed: bytes and time of the last measurement, by transfer.
    std::map<std::uint64_t, std::pair<std::uint64_t, qint64>> measured_;
    QElapsedTimer clock_;
    std::map<std::uint32_t, OwnFile> pendingOffers_;  ///< By token, until the server confirms.
    std::uint32_t lastToken_ = 0;
    std::map<std::uint32_t, OwnFile> ownOffers_;      ///< By offer.
    std::map<std::uint32_t, FileOffer> offers_;       ///< Of others, by offer.
    std::vector<Transfer> transfers_;
    std::map<std::uint64_t, std::unique_ptr<FileTransfer>> running_;
    std::uint64_t lastTransfer_ = 0;
    bool relayOnly_ = false;
    std::chrono::milliseconds connectTimeout_{60'000};
    std::uint64_t lastExpectation_ = 0;
    std::map<std::uint64_t, std::uint64_t> expectations_;  ///< The latest of each transfer.
    std::uint64_t attempt_ = 0;  ///< Counts connections, whose sessions have numbers of their own.

    bool wantsToShare_ = false;
    bool shareRequested_ = false;  ///< But not confirmed by the server yet.
    ScreenEngine::Quality quality_;
    std::set<std::uint32_t> watchers_;
    std::vector<std::uint32_t> watching_;
    void sendWatching();
    bool wantsCamera_ = false;
    bool cameraRequested_ = false;  ///< But not confirmed by the server yet.
    std::set<std::uint32_t> cameraWatchers_;
    std::map<QString, std::vector<std::uint32_t>> cameraWishes_;
    std::vector<std::uint32_t> cameras_;
    /// What all purposes together may receive now.
    std::vector<std::uint32_t> wantedCameras() const;
    std::mutex pictureMutex_;
    /// On their way to the user interface, the newest of each screen.
    std::map<std::uint32_t, SharedPicture> pictures_;

    QTimer retry_;
    int attempts_ = 0;

    ScreenEngine screen_;
    ScreenSound sound_;
    ScreenEngine camera_;
    bool soundWanted_ = false;
    std::uint64_t listeners_ = 0;  ///< How many there have been.
    std::unique_ptr<Listener> listener_;
    std::unique_ptr<Session> session_;  // After the listener: it must go first.
    std::optional<Audio::Use> audioUse_;
    QThreadPool listing_;  ///< Reads folders. Last, so that it ends before what it uses.
};

}  // namespace openspeak::app

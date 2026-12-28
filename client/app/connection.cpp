#include "app/connection.hpp"

#include "app/chat.hpp"
#include "app/updates.hpp"

#include <QBuffer>
#include <QCryptographicHash>
#include <QImageReader>
#include <QSettings>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QThreadPool>
#include <QFile>
#include <QFileInfo>
#include <QUrl>

#include <algorithm>
#include <array>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/log.hpp"

namespace openspeak::app {

namespace {

/// Enough for a face; screens get the sharper pictures.
const ScreenEngine::Quality kCameraQuality{30, 1280, 720};

const char* nameOf(CloseReason reason) {
    switch (reason) {
    case CloseReason::Refused:
        return "refused";
    case CloseReason::Unreachable:
        return "unreachable";
    case CloseReason::Untrusted:
        return "untrusted";
    case CloseReason::ProtocolMismatch:
        return "protocol mismatch";
    case CloseReason::VoiceFailed:
        return "voice failed";
    case CloseReason::ServerClosed:
        return "closed by the server";
    }
    return "?";
}

/// Not through wide characters: outside of Windows, only names in English would survive that.
std::filesystem::path toPath(const QString& path) { return path.toStdU16String(); }

}  // namespace

/// Carries events from the network threads to the user interface. Events of a
/// session that has been replaced in the meantime are dropped there.
struct Connection::Listener : SessionListener {
    explicit Listener(Connection& c) : connection{c}, number{++c.listeners_} {}

    template <typename Handler>
    void post(Handler handler) {
        QMetaObject::invokeMethod(
            &connection,
            [number = number, &c = connection, handler = std::move(handler)] {
                // Not by its address, which the next one may get.
                if (c.listener_ && c.listener_->number == number)
                    handler(c);
            },
            Qt::QueuedConnection);
    }

    void onWelcome(const ServerState& server) override {
        post([server](Connection& c) { c.onWelcome(server); });
    }
    void onVoiceConnected() override {
        post([](Connection& c) {
            log::info("voice connected");
            c.voiceReady_ = true;
            Q_EMIT c.stateChanged();
        });
    }
    void onUserJoined(const User& user) override {
        post([user](Connection& c) {
            c.server_.users[user.sessionId] = user;
            c.requestIcons();
            c.applyVolume(user);
            c.applyScreenVolume(user);
            Q_EMIT c.serverChanged();
            Q_EMIT c.userJoined(user);
        });
    }
    void onUserLeft(const User& user) override {
        post([user](Connection& c) {
            c.server_.users.erase(user.sessionId);
            c.endTransfersWith(user.sessionId);
            c.checkWhisper();
            c.checkWatching();
            Q_EMIT c.serverChanged();
            Q_EMIT c.userLeft(user);
        });
    }
    void onUserChanged(const User& user) override {
        post([user](Connection& c) {
            const auto before = std::exchange(c.server_.users[user.sessionId], user);
            c.requestIcons();
            const bool self = user.sessionId == c.server_.ownSessionId;
            if (self && user.sharing && !before.sharing && c.wantsToShare_) {
                c.shareRequested_ = false;
                c.screen_.share(c.quality_);
                c.sound_.setSharing(c.soundWanted_);
            }
            // While another start is on its way, this is only the end of the previous one.
            if (self && !user.sharing && before.sharing && !c.shareRequested_)
                c.endSharing();
            if (self && user.camera && !before.camera && c.wantsCamera_) {
                c.cameraRequested_ = false;
                c.camera_.share(kCameraQuality);
            }
            if (self && !user.camera && before.camera && !c.cameraRequested_)
                c.endCamera();
            c.checkWatching();
            Q_EMIT c.serverChanged();
            if (user.sharing && !before.sharing && c.mayWatch(user))
                Q_EMIT c.screenShared(user);
            if (user.camera && !before.camera && c.mayWatchCamera(user))
                Q_EMIT c.cameraShown(user);
            if (before.channelId == user.channelId)
                return;
            // Where to go after a connection is lost. The server puts those who are away into a
            // channel of its own, and back when they return: not where they want to be.
            const auto channel = c.server_.channels.find(user.channelId);
            const bool put = c.away_ && c.chosenChannel_ != user.channelId &&
                             channel != c.server_.channels.end() && channel->second.afk;
            if (self && !put)
                c.wantedChannel_ = user.channelId;
            if (self) {
                c.entry_.reset();
                const auto created = std::exchange(c.createdPassword_, {});
                if (!created.isEmpty() && channel != c.server_.channels.end() && channel->second.temporary &&
                    channel->second.password)
                    c.channelPasswords_[c.config_.url][user.channelId] = created;
            }
            Q_EMIT c.userMoved(user, before.channelId);
            if (self && std::exchange(c.chosenChannel_, std::nullopt) == user.channelId)
                Q_EMIT c.channelChosen(user.channelId);
        });
    }
    void onPong(double milliseconds) override {
        post([milliseconds](Connection& c) { Q_EMIT c.pinged(milliseconds); });
    }
    void onChannelIcon(const std::string& icon, const std::string& png) override {
        post([icon, png](Connection& c) { c.onChannelIcon(icon, png); });
    }
    void onServerChanged(const ServerState& server) override {
        post([server](Connection& c) {
            const auto before = std::exchange(c.server_, server);
            c.checkEntry(before.permissions);
            c.requestIcons();
            c.checkWhisper();
            c.checkWatching();
            Q_EMIT c.serverChanged();
            Q_EMIT c.stateChanged();
        });
    }
    void onMessage(const TextMessage& message) override {
        post([message](Connection& c) { Q_EMIT c.messageReceived(message); });
    }
    void onFileOffered(const FileOffer& offer) override {
        post([offer](Connection& c) { c.onFileOffered(offer); });
    }
    void onFileCancelled(std::uint32_t offerId) override {
        post([offerId](Connection& c) {
            // A transfer that runs goes on. One that has not started never will: the server
            // connects both sides before it says that the offer has ended.
            c.offers_.erase(offerId);
            std::erase(c.waitingAccepts_, offerId);
            for (auto& t : c.transfers_)
                if (t.offerId == offerId && !t.sending && !c.running_.contains(t.id) &&
                    (t.status == Transfer::Status::Waiting || t.status == Transfer::Status::Connecting)) {
                    t.status = Transfer::Status::Failed;
                    t.error = QStringLiteral("the file is not offered any more");
                }
            Q_EMIT c.fileCancelled(offerId);
            Q_EMIT c.transfersChanged();
            c.startWaiting();
        });
    }
    void onFilePeer(const FilePeer& peer) override {
        post([peer](Connection& c) { c.onFilePeer(peer); });
    }
    void onFileSignal(std::uint32_t offerId, std::uint32_t from, const std::string& signal) override {
        post([offerId, from, signal](Connection& c) { c.onFileSignal(offerId, from, signal); });
    }
    void onWatchersChanged(const std::set<std::uint32_t>& watchers) override {
        post([watchers](Connection& c) {
            c.watchers_ = watchers;
            Q_EMIT c.sharingChanged();
        });
    }
    void onCameraWatchersChanged(const std::set<std::uint32_t>& watchers) override {
        post([watchers](Connection& c) {
            if (std::exchange(c.cameraWatchers_, watchers) != watchers)
                Q_EMIT c.cameraChanged();
        });
    }
    void onError(const std::string& code, const std::string& message) override {
        post([code, message](Connection& c) {
            log::warning("the server answered " + log::brief(code) + ": " + log::brief(message));
            if (c.shareRequested_ && (code == "permission_denied" || code == "unavailable"))
                c.endSharing();
            if (c.cameraRequested_ && (code == "permission_denied" || code == "unavailable"))
                c.endCamera();
            c.createdPassword_.clear();
            // It comes only after join(), and the last one counts.
            if (code == "channel_password" && c.entry_)
                return c.onEntryRefused();
            if (code == "too_many_attempts" || code == "permission_denied")
                c.entry_.reset();
            if (code == "too_many_messages")
                Q_EMIT c.messageRefused(c.describe(code, message));
            else
                Q_EMIT c.problem(c.describe(code, message));
        });
    }
    void onClosed(const Closed& closed) override {
        post([closed](Connection& c) { c.onClosed(closed); });
    }

    Connection& connection;
    const std::uint64_t number;
};

Connection::Connection(Audio& audio, QObject* parent) : QObject{parent}, audio_{audio} {
    clock_.start();
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, &Connection::start);
    moveTimer_.setSingleShot(true);
    connect(&moveTimer_, &QTimer::timeout, this, &Connection::sendMoves);
    screen_.setViewer([this](std::uint32_t sharer, VideoFrame frame) {
        onPicture(sharer, std::make_shared<Picture>(std::move(frame)));
    });
    screen_.setCardViewer([this](std::uint32_t sharer, std::shared_ptr<const GpuFrame> frame) {
        onPicture(sharer, std::make_shared<Picture>(std::move(frame)));
    });
}

Connection::~Connection() {
    screen_.setViewer({});
    screen_.setCardViewer({});
    stop();
}

void Connection::open(const ServerAddress& server, const QString& nickname,
                      const QString& password, const Profile& profile,
                      std::optional<std::uint32_t> channel, const ChannelPasswords& channelPasswords) {
    stop();
    address_ = server;
    config_.url = server.url().toStdString();
    config_.nickname = nickname.trimmed().toStdString();
    config_.password = password.toStdString();
    config_.profile = profile;
    // A link brings the key of the certificate the server made for itself, which counts for a
    // server not met before, and is remembered once it got us in: see onWelcome(). Another than the
    // one trusted must have been confirmed, see MainWindow::askToTrustLink().
    const auto known = trustedCertificate(server);
    config_.trustedKey = (known.isEmpty() ? server.fingerprint : known).toStdString();
    wantedChannel_ = channel;
    chosenChannel_.reset();
    // What was entered since is newer.
    channelPasswords_[config_.url].insert(channelPasswords.begin(), channelPasswords.end());
    attempts_ = 0;
    audioUse_.emplace(audio_);
    const auto& trusted = config_.trustedKey;
    log::info("connecting to " + config_.url +
              (trusted.empty()                   ? std::string{}
               : trusted == kPublicCertificate ? ", certificate of an authority expected"
                                                 : ", trusting the certificate with key " + trusted));
    setState(State::Connecting);
    start();
}

bool Connection::mayRetry(const ServerAddress& server) const {
    return state_ == State::Offline && !config_.url.empty() && server.sameServer(address_);
}

void Connection::trustAndRetry(const ServerAddress& server, const QString& fingerprint) {
    if (!mayRetry(server))
        return;
    trustCertificate(address_, fingerprint);
    config_.trustedKey = fingerprint.toStdString();
    log::info("trusting the certificate with key " + config_.trustedKey + " from now on");
    retry();
}

void Connection::acceptServerAndRetry(const ServerAddress& server, const QString& serverId) {
    if (!mayRetry(server))
        return;
    rememberServer(serverId.toStdString(), {config_.url});
    log::warning("taking " + config_.url + " for the known server " + log::brief(serverId.toStdString()) +
                 " from now on");
    retry();
}

QString Connection::invitation() const { return linkTo(address_, trustedCertificate(address_)); }

void Connection::retry() {
    attempts_ = 0;
    audioUse_.emplace(audio_);
    setState(State::Connecting);
    start();
}

void Connection::close() {
    if (state_ == State::Offline)
        return;
    log::info("disconnected by the user");
    stop();
    setState(State::Offline);
    Q_EMIT closed({});
}

const User* Connection::self() const {
    const auto it = server_.users.find(server_.ownSessionId);
    return it == server_.users.end() ? nullptr : &it->second;
}

void Connection::join(std::uint32_t channelId, const QString& password, bool keep) {
    if (password.isEmpty() && needsPassword(channelId)) {
        Q_EMIT channelPasswordNeeded(channelId, PasswordWanted::First);
        return;
    }
    // The server may refuse. Only without a connection it is noted right away.
    if (state_ != State::Online)
        wantedChannel_ = channelId;
    chosenChannel_ = channelId;
    enter({.channel = channelId, .password = password, .entered = !password.isEmpty(), .keep = keep});
}

void Connection::enter(Entry entry) {
    if (!session_)
        return;
    entry.lock = passwordChannel(entry.channel);
    if (!entry.entered && locked(entry.channel))
        entry.password = channelPassword(entry.lock);
    session_->join(entry.channel, entry.password.toStdString());
    entry_ = std::move(entry);
}

std::uint32_t Connection::passwordChannel(std::uint32_t channelId) const {
    const auto channel = server_.channels.find(channelId);
    if (channel == server_.channels.end() || !channel->second.temporary || !channel->second.parentId ||
        can(permission::kJoin, *channel->second.parentId))
        return channelId;
    return *channel->second.parentId;
}

bool Connection::locked(std::uint32_t channelId) const {
    const auto channel = server_.channels.find(channelId);
    // The one around a temporary channel may be closed for good.
    const auto lock = server_.channels.find(passwordChannel(channelId));
    const auto* user = self();
    return state_ == State::Online && channel != server_.channels.end() && channel->second.password &&
           lock != server_.channels.end() && lock->second.password && !can(permission::kJoin, channelId) &&
           !(user && user->channelId == channelId);
}

bool Connection::needsPassword(std::uint32_t channelId) const {
    return locked(channelId) && channelPassword(passwordChannel(channelId)).isEmpty();
}

QString Connection::channelPassword(std::uint32_t channelId) const {
    const auto server = channelPasswords_.find(config_.url);
    if (server == channelPasswords_.end())
        return {};
    const auto password = server->second.find(channelId);
    return password == server->second.end() ? QString{} : password->second;
}

void Connection::checkEntry(const Permissions& before) {
    if (!entry_ || !entry_->entered)
        return;
    // A password also opens the channels inside, or one around the channel that we chose. Temporary
    // ones without a password of their own go by the channel around them.
    std::vector<std::uint32_t> opened;
    for (const auto& [id, channel] : server_.channels)
        if (channel.password && can(permission::kJoin, id) && !before.can(permission::kJoin, id) &&
            (!channel.temporary || id == entry_->lock)) {
            channelPasswords_[config_.url][id] = entry_->password;
            opened.push_back(id);
        }
    if (opened.empty())
        return;
    entry_->entered = false;
    if (entry_->keep)
        Q_EMIT channelPasswordWorked(opened, entry_->password);
}

void Connection::onEntryRefused() {
    const auto entry = *std::exchange(entry_, std::nullopt);
    // The channel around it is open now, and it has a password of its own.
    const auto lock = passwordChannel(entry.channel);
    const bool further = lock != entry.lock;
    if (further && !channelPassword(lock).isEmpty())
        return enter({.channel = entry.channel, .returning = entry.returning});
    chosenChannel_.reset();
    const bool outdated = !further && !entry.entered && !entry.password.isEmpty();
    if (outdated) {
        channelPasswords_[config_.url].erase(lock);
        Q_EMIT channelPasswordOutdated(lock);
    }
    if (!entry.returning) {
        Q_EMIT channelPasswordNeeded(entry.channel, further         ? PasswordWanted::First
                                                    : entry.entered ? PasswordWanted::Wrong
                                                    : outdated      ? PasswordWanted::Changed
                                                                    : PasswordWanted::First);
        return;
    }
    // Nobody is waiting for a question now. We stay where we have arrived, also the next time.
    if (wantedChannel_ == entry.channel)
        wantedChannel_.reset();
    const auto channel = server_.channels.find(lock);
    if (channel == server_.channels.end())
        return;
    Q_EMIT problem((outdated ? tr("The channel “%1” has another password now. Double-click it to enter the new one.")
                             : tr("The channel “%1” needs a password. Double-click it to enter."))
                       .arg(QString::fromStdString(channel->second.name)));
}

void Connection::setWhisperToUser(std::uint32_t sessionId, bool chosen) {
    if (chosen)
        whisperUsers_.insert(sessionId);
    else
        whisperUsers_.erase(sessionId);
    sendWhisper();
}

void Connection::setWhisperToChannel(std::uint32_t channelId, bool chosen) {
    if (chosen)
        whisperChannels_.insert(channelId);
    else
        whisperChannels_.erase(channelId);
    sendWhisper();
}

void Connection::clearWhisper() {
    whisperUsers_.clear();
    whisperChannels_.clear();
    sendWhisper();
}

void Connection::sendWhisper() {
    if (session_)
        session_->setWhisper(whisperUsers_, whisperChannels_);
    Q_EMIT whisperChanged();
}

void Connection::checkWhisper() {
    const auto gone =
        std::erase_if(whisperUsers_, [this](std::uint32_t id) {
            return !server_.users.contains(id) || !can(permission::kWhisper);
        }) +
        std::erase_if(whisperChannels_, [this](std::uint32_t id) {
            return !server_.channels.contains(id) || !can(permission::kWhisper, id);
        });
    if (gone > 0)
        sendWhisper();
}

bool Connection::mayShare() const {
    const auto* user = self();
    return voiceReady_ && screensSupported() && user && can(permission::kShareScreen, user->channelId);
}

void Connection::startSharing(const ScreenEngine::Quality& quality, bool sound) {
    if (!session_ || !mayShare())
        return;
    quality_ = quality;
    soundWanted_ = sound && server_.screenSound;
    wantsToShare_ = shareRequested_ = true;
    session_->setSharing(true);
    Q_EMIT sharingChanged();
}

void Connection::changeSharing(const ScreenEngine::Quality& quality, bool sound) {
    if (!wantsToShare_)
        return;
    quality_ = quality;
    soundWanted_ = sound && server_.screenSound;
    // Otherwise it begins like this once the server has agreed.
    if (!shareRequested_) {
        screen_.share(quality_);
        sound_.setSharing(false);  // Forgets what was recorded before.
        sound_.setSharing(soundWanted_);
    }
    Q_EMIT sharingChanged();
}
void Connection::stopSharing() {
    if (session_ && wantsToShare_)
        session_->setSharing(false);
    endSharing();
}

void Connection::endSharing() {
    screen_.stopSharing();
    sound_.setSharing(false);
    soundWanted_ = false;
    shareRequested_ = false;
    watchers_.clear();
    if (std::exchange(wantsToShare_, false))
        Q_EMIT sharingChanged();
}

bool Connection::mayWatch(const User& user) const {
    const auto* own = self();
    return user.sharing && voiceReady_ && own && own->sessionId != user.sessionId &&
           own->channelId == user.channelId;
}

bool Connection::mayPrioritySpeak() const {
    const auto* user = self();
    return voiceReady_ && user && can(permission::kSpeak, user->channelId) &&
           can(permission::kPrioritySpeaker, user->channelId);
}

bool Connection::mayShowCamera() const {
    const auto* user = self();
    return voiceReady_ && camerasSupported() && user && !user->bot && can(permission::kWebcam, user->channelId);
}

void Connection::startCamera() {
    if (!session_ || !mayShowCamera() || wantsCamera_)
        return;
    wantsCamera_ = cameraRequested_ = true;
    session_->setCamera(true);
    Q_EMIT cameraChanged();
}

void Connection::stopCamera() {
    if (session_ && wantsCamera_)
        session_->setCamera(false);
    endCamera();
}

void Connection::endCamera() {
    camera_.stopSharing();
    cameraRequested_ = false;
    cameraWatchers_.clear();
    if (std::exchange(wantsCamera_, false))
        Q_EMIT cameraChanged();
}

bool Connection::mayWatchCamera(const User& user) const {
    const auto* own = self();
    return user.camera && voiceReady_ && camerasSupported() && own && own->sessionId != user.sessionId &&
           own->channelId == user.channelId;
}

int Connection::cameraRoom() const {
    return camerasSupported() ? std::max(0, server_.maxViews - static_cast<int>(watching_.size())) : 0;
}

std::vector<std::uint32_t> Connection::wantedCameras() const {
    std::vector<std::uint32_t> wanted;
    const auto room = static_cast<std::size_t>(cameraRoom());
    // Round by round, so that every purpose gets its most important ones.
    for (std::size_t round = 0; wanted.size() < room; ++round) {
        bool more = false;
        for (const auto& [purpose, ids] : cameraWishes_) {
            if (round >= ids.size())
                continue;
            more = true;
            const auto id = ids[round];
            const auto user = server_.users.find(id);
            if (wanted.size() < room && user != server_.users.end() && mayWatchCamera(user->second) &&
                std::ranges::find(wanted, id) == wanted.end())
                wanted.push_back(id);
        }
        if (!more)
            break;
    }
    return wanted;
}

void Connection::watchCameras(const QString& purpose, std::vector<std::uint32_t> sessionIds) {
    if (sessionIds.empty())
        cameraWishes_.erase(purpose);
    else
        cameraWishes_[purpose] = std::move(sessionIds);
    // Another order alone is nothing the server needs to know.
    if (!std::ranges::is_permutation(wantedCameras(), cameras_))
        sendWatching();
}

void Connection::watch(std::uint32_t sessionId) {
    if (isWatching(sessionId))
        return;
    while (!watching_.empty() && static_cast<int>(watching_.size()) >= std::max(1, server_.maxWatched))
        watching_.erase(watching_.begin());
    watching_.push_back(sessionId);
    sendWatching();
}

void Connection::stopWatching(std::uint32_t sessionId) {
    if (std::erase(watching_, sessionId) > 0)
        sendWatching();
}

void Connection::stopWatching() {
    if (!watching_.empty()) {
        watching_.clear();
        sendWatching();
    }
}

void Connection::sendWatching() {
    auto cameras = wantedCameras();
    auto all = watching_;
    for (const auto id : cameras)
        all.push_back(id | kCamera);
    if (session_)
        session_->watch(all);
    const bool camerasChanged = cameras != cameras_;
    cameras_ = std::move(cameras);
    Q_EMIT watchingChanged();
    if (camerasChanged)
        Q_EMIT this->camerasChanged();
}

/// Notices what the server has already ended.
void Connection::checkWatching() {
    const auto ended = std::erase_if(watching_, [this](std::uint32_t id) {
        const auto user = server_.users.find(id);
        return user == server_.users.end() || !mayWatch(user->second);
    });
    if (ended > 0 || !std::ranges::is_permutation(wantedCameras(), cameras_))
        sendWatching();
}

void Connection::endScreens() {
    endSharing();
    endCamera();
    if (!watching_.empty()) {
        watching_.clear();
        Q_EMIT watchingChanged();
    }
    if (!cameras_.empty()) {
        cameras_.clear();
        Q_EMIT camerasChanged();
    }
}

/// Called on another thread. Pictures that the user interface has no time for are skipped.
void Connection::onPicture(std::uint32_t sharer, std::shared_ptr<Picture> picture) {
    // Screens are converted by whoever draws them, on the graphics card if it can. Webcams are
    // small and shown as images, converted here and not in the user interface.
    if ((sharer & kCamera) != 0 && picture->image().isNull())
        return;
    const std::lock_guard lock{pictureMutex_};
    const bool underway = !pictures_.empty();
    pictures_[sharer] = std::move(picture);
    if (underway)
        return;
    QMetaObject::invokeMethod(
        this,
        [this] {
            std::map<std::uint32_t, SharedPicture> pictures;
            {
                const std::lock_guard taking{pictureMutex_};
                pictures = std::exchange(pictures_, {});
            }
            for (const auto& [sharer, picture] : pictures)
                if ((sharer & kCamera) != 0 && isWatchingCamera(sharer & ~kCamera))
                    Q_EMIT cameraPictureArrived(sharer & ~kCamera, picture->image());
                else if ((sharer & kCamera) == 0 && isWatching(sharer))
                    Q_EMIT pictureArrived(sharer, picture);
        },
        Qt::QueuedConnection);
}

void Connection::writeToChannel(const QString& text) {
    if (const auto* user = self(); user && session_)
        session_->writeToChannel(user->channelId, text.toStdString());
}

void Connection::writeTo(std::uint32_t sessionId, const QString& text) {
    if (session_)
        session_->writeToUser(sessionId, text.toStdString());
}

bool Connection::maySendFiles(std::optional<std::uint32_t> channel) const {
    return filesSupported() && (channel ? can(permission::kSendFiles, *channel) : can(permission::kSendFiles));
}

void Connection::offerFile(const QString& path, std::optional<std::uint32_t> to, std::function<void(NotOffered)> refused) {
    QFileInfo info{path};
    // What a shortcut leads to is meant, not the tiny file it is.
    if (info.isShortcut())
        info.setFile(info.symLinkTarget());
    const auto* me = self();
    if (!session_ || !me || !info.isReadable())
        return refused(NotOffered::Unusable);
    OwnFile file{info.absoluteFilePath(), info.fileName(), 0, {}, info.isDir()};
    const auto local = toPath(file.path);
    if (!file.folder) {
        if (info.isFile())
            file.items = {{{}, local, static_cast<std::uint64_t>(info.size())}};
        if (!offer(std::move(file), to))
            refused(NotOffered::Unusable);
        return;
    }
    // Thousands of files take a while, above all on another computer.
    listing_.start([this, file = std::move(file), local, to, refused = std::move(refused), session = me->sessionId,
                    channel = me->channelId, attempt = attempt_]() mutable {
        try {
            file.items = FileTransfer::listFolder(local);
        } catch (const std::exception& e) {
            log::warning(std::string{"a folder cannot be sent: "} + e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, file = std::move(file), to, refused = std::move(refused), session, channel, attempt]() mutable {
                // Meant for those who were there when it was chosen.
                const auto* me = self();
                if (!session_ || !me || attempt != attempt_ || me->sessionId != session ||
                    (!to && me->channelId != channel))
                    return refused(NotOffered::Moved);
                if (!offer(std::move(file), to))
                    refused(NotOffered::Unusable);
            },
            Qt::QueuedConnection);
    });
}

bool Connection::offer(OwnFile file, std::optional<std::uint32_t> to) {
    const auto* me = self();
    for (const auto& item : file.items)
        file.size += item.size;
    if (!session_ || !me || file.size == 0)
        return false;
    const auto token = ++lastToken_;
    session_->offerFile(to ? std::nullopt : std::optional{me->channelId}, to, file.name.toStdString(), file.size,
                        token, file.folder);
    pendingOffers_[token] = std::move(file);
    return true;
}

void Connection::setTransferLimits(int uploads, int downloads) {
    maxUploads_ = std::max(1, uploads);
    maxDownloads_ = std::max(1, downloads);
    startWaiting();
}

int Connection::running(bool sending) const {
    // Downloads also while the server connects us, before they run here, but not those that
    // wait for a busy sender, which would keep others from coming meanwhile.
    return static_cast<int>(std::ranges::count_if(transfers_, [&](const Transfer& t) {
        return t.sending == sending && t.status != Transfer::Status::Waiting &&
               (running_.contains(t.id) || (!sending && t.status == Transfer::Status::Connecting));
    }));
}

const FileOffer* Connection::offer(std::uint32_t offerId) const {
    const auto it = offers_.find(offerId);
    return it == offers_.end() ? nullptr : &it->second;
}

void Connection::acceptFile(std::uint32_t offerId, const QString& path) {
    const auto offer = offers_.find(offerId);
    if (!session_ || offer == offers_.end())
        return;
    // Shown at once, and the server asked when there is room.
    Transfer transfer;
    transfer.id = ++lastTransfer_;
    transfer.offerId = offerId;
    transfer.peer = offer->second.from;
    const auto user = server_.users.find(transfer.peer);
    transfer.peerName = user != server_.users.end() ? QString::fromStdString(user->second.nickname) : QString{};
    transfer.name = QString::fromStdString(offer->second.name);
    transfer.path = freePath(path);
    transfer.size = offer->second.size;
    transfer.folder = offer->second.folder;
    transfer.status = Transfer::Status::Waiting;
    transfers_.push_back(transfer);
    waitingAccepts_.push_back(offerId);
    startWaiting();
    Q_EMIT transfersChanged();
}

void Connection::startWaiting() {
    if (!session_)
        return;
    // Downloads: the server connects both sides once asked.
    std::erase_if(waitingAccepts_, [this](std::uint32_t offerId) {
        // The same thing twice comes one after the other: both sides only tell them apart by offer.
        if (running(false) >= maxDownloads_ || std::ranges::any_of(transfers_, [&](const Transfer& t) {
                return t.offerId == offerId && !t.sending &&
                       (running_.contains(t.id) || t.status == Transfer::Status::Connecting);
            }))
            return false;
        const auto t = std::ranges::find_if(transfers_, [&](const Transfer& t) {
            return t.offerId == offerId && !t.sending && t.status == Transfer::Status::Waiting && !running_.contains(t.id);
        });
        if (t == transfers_.end())
            return true;
        if (!offers_.contains(offerId)) {
            t->status = Transfer::Status::Failed;
            t->error = QStringLiteral("the file is not offered any more");
            Q_EMIT transfersChanged();
            return true;
        }
        expectConnection(*t);
        session_->acceptFile(offerId);
        Q_EMIT transfersChanged();
        return true;
    });
    // Uploads that somebody has accepted.
    while (!waitingPeers_.empty() && running(true) < maxUploads_) {
        auto node = waitingPeers_.extract(waitingPeers_.begin());
        begin(node.key(), std::move(node.mapped()));
    }
}

void Connection::onFileOffered(const FileOffer& offer) {
    if (offer.from == server_.ownSessionId) {
        if (!offer.token)
            return;
        const auto pending = pendingOffers_.find(*offer.token);
        if (pending == pendingOffers_.end())
            return;
        ownOffers_[offer.offerId] = pending->second;
        pendingOffers_.erase(pending);
    } else {
        offers_[offer.offerId] = offer;
    }
    Q_EMIT fileOffered(offer);
}

void Connection::onFilePeer(const FilePeer& peer) {
    const auto user = server_.users.find(peer.sessionId);
    const auto peerName = user != server_.users.end() ? QString::fromStdString(user->second.nickname) : QString{};
    if (peer.sending) {
        const auto own = ownOffers_.find(peer.offerId);
        if (own == ownOffers_.end())
            return;
        // Asked again before the two were connected: the new attempt takes the place of the old one,
        // which would keep others waiting.
        const auto before = std::ranges::find_if(transfers_, [&](const Transfer& t) {
            return t.sending && t.offerId == peer.offerId && t.peer == peer.sessionId &&
                   (t.status == Transfer::Status::Waiting || t.status == Transfer::Status::Connecting);
        });
        if (before != transfers_.end()) {
            drop(*before);
            transfers_.erase(before);
        }
        Transfer transfer;
        transfer.id = ++lastTransfer_;
        transfer.offerId = peer.offerId;
        transfer.peer = peer.sessionId;
        transfer.peerName = peerName;
        transfer.sending = true;
        transfer.name = own->second.name;
        transfer.path = own->second.path;
        transfer.size = own->second.size;
        transfer.folder = own->second.folder;
        transfer.status = Transfer::Status::Waiting;
        transfers_.push_back(transfer);
        if (running(true) >= maxUploads_) {
            // The receiver waits for us, and should know why.
            if (session_)
                session_->sendFileSignal(peer.offerId, peer.sessionId, R"({"waiting":true})");
            waitingPeers_[transfer.id] = peer;
            Q_EMIT transfersChanged();
            return;
        }
        begin(transfer.id, peer);
        return;
    }
    // What we asked for, unless it was cancelled meanwhile.
    const auto t = std::ranges::find_if(transfers_, [&](const Transfer& t) {
        return t.offerId == peer.offerId && !t.sending && !running_.contains(t.id) &&
               t.status == Transfer::Status::Connecting;
    });
    if (t == transfers_.end())
        return;
    t->peer = peer.sessionId;
    t->peerName = peerName;
    begin(t->id, peer);
}

void Connection::discard(Transfer& t) {
    // Only what this transfer made itself.
    if (t.part.isEmpty())
        return;
    if (t.folder)
        QDir{t.part}.removeRecursively();
    else
        QFile::remove(t.part);
    t.part.clear();
}

bool Connection::reserve(Transfer& t) {
    discard(t);
    QDir{}.mkpath(QFileInfo{t.path}.path());
    for (int n = 1; n < 1000; ++n) {
        const auto part = t.path + (n == 1 ? QStringLiteral(".part") : QStringLiteral(".%1.part").arg(n));
        QFile file{part};
        if (t.folder ? QDir{}.mkdir(part) : file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            t.part = part;
            return true;
        }
        if (!QFileInfo::exists(part))
            return false;  // Not taken, so nothing can be written here.
    }
    return false;
}

QString Connection::freePath(const QString& path) const {
    const auto taken = [&](const QString& wanted) {
        return std::ranges::any_of(transfers_, [&](const Transfer& t) {
            return !t.sending &&
                   (t.status == Transfer::Status::Waiting || t.status == Transfer::Status::Connecting ||
                    t.status == Transfer::Status::Running) &&
                   QDir::cleanPath(t.path).compare(QDir::cleanPath(wanted), Qt::CaseInsensitive) == 0;
        });
    };
    if (!taken(path))
        return path;
    const QFileInfo info{path};
    const auto end = info.suffix().isEmpty() ? QString{} : u'.' + info.suffix();
    for (int n = 2;; ++n) {
        const auto other = info.dir().filePath(info.completeBaseName() + QStringLiteral(" (%1)").arg(n) + end);
        if (!taken(other) && !QFileInfo::exists(other))
            return other;
    }
}

void Connection::begin(std::uint64_t id, FilePeer peer) {
    auto* t = transfer(id);
    if (!t)
        return;
    expectConnection(*t);
    // Events come from network threads. Once the transfer is destroyed, none come any more,
    // and those still queued find nothing.
    const auto later = [this, id](auto handler) {
        return [this, id, handler](auto... args) {
            QMetaObject::invokeMethod(
                this,
                [this, id, handler, args...] {
                    if (auto* t = this->transfer(id); t && running_.contains(id))
                        handler(*t, args...);
                },
                Qt::QueuedConnection);
        };
    };
    FileTransfer::Events events;
    events.signal = later([this](Transfer& t, const std::string& signal) {
        if (session_)
            session_->sendFileSignal(t.offerId, t.peer, signal);
    });
    events.connected = later([this](Transfer& t, bool relayed) {
        log::info("file transfer " + std::to_string(t.id) + (relayed ? " goes through the relay" : " is direct"));
        t.status = Transfer::Status::Running;
        t.relayed = relayed;
        measured_[t.id] = {t.bytes, clock_.elapsed()};
        Q_EMIT transfersChanged();
    });
    events.progress = later([this](Transfer& t, std::uint64_t bytes) {
        // The speed of the last seconds, smoothed so that it does not jump about.
        const auto now = clock_.elapsed();
        auto& [before, at] = measured_[t.id];
        if (now - at >= 500) {
            const double recent = static_cast<double>(bytes - std::min(before, bytes)) * 1000.0 / static_cast<double>(now - at);
            t.bytesPerSecond = t.bytesPerSecond > 0 ? 0.7 * t.bytesPerSecond + 0.3 * recent : recent;
            before = bytes;
            at = now;
        }
        t.bytes = bytes;
        Q_EMIT transfersChanged();
    });
    events.finished = later([this](Transfer& t, const std::string& error) { onTransferEnded(t.id, error); });

    FileTransfer::Files files;
    if (t->sending) {
        const auto own = ownOffers_.find(t->offerId);
        if (own != ownOffers_.end())
            files.items = own->second.items;
    } else {
        // Into a folder next to the target, which takes its place at the end.
        // If nothing can be written there, the transfer finds out as well, and tells the sender.
        const auto part = reserve(*t) ? t->part : t->path + QStringLiteral(".part");
        const bool folder = t->folder;
        files.place = [part, folder, placed = QSet<QString>{}](const std::string& path) mutable -> std::filesystem::path {
            if (!folder)
                return path.empty() ? toPath(part) : std::filesystem::path{};
            QString inside;
            for (const auto& name : QString::fromStdString(path).split(u'/')) {
                if (name.isEmpty())
                    return {};
                inside += u'/' + safeFileName(name, true);
            }
            // Two that are the same here would overwrite each other.
            if (const auto same = inside.toCaseFolded(); placed.contains(same))
                return {};
            else
                placed.insert(same);
            return inside.isEmpty() ? std::filesystem::path{} : toPath(part + inside);
        };
    }
    try {
        running_[id] = std::make_unique<FileTransfer>(
            t->sending ? FileTransfer::Direction::Send : FileTransfer::Direction::Receive, std::move(files), t->size,
            peer.ice, std::move(events), relayOnly_);
        log::info("file transfer " + std::to_string(id) + (t->sending ? " sends " : " receives ") +
                  std::to_string(t->size) + " bytes" + (t->folder ? " in a folder" : ""));
    } catch (const std::exception& e) {
        log::error("file transfer " + std::to_string(id) + " could not start: " + e.what());
        t->status = Transfer::Status::Failed;
        t->error = QString::fromUtf8(e.what());
        discard(*t);
    }
    Q_EMIT transfersChanged();
}

void Connection::onFileSignal(std::uint32_t offerId, std::uint32_t from, const std::string& signal) {
    const auto content = QJsonDocument::fromJson(QByteArray::fromStdString(signal)).object();
    for (auto it = transfers_.rbegin(); it != transfers_.rend(); ++it)
        // Not one that has ended, or whose turn has not come yet.
        if (it->offerId == offerId && it->peer == from &&
            (running_.contains(it->id) || it->status == Transfer::Status::Connecting ||
             (it->sending && it->status == Transfer::Status::Waiting))) {
            // Before the two were connected; afterwards the connection between them ends.
            if (content.value(QLatin1StringView{"cancelled"}).toBool()) {
                if (it->status == Transfer::Status::Connecting || it->status == Transfer::Status::Waiting) {
                    it->status = Transfer::Status::Failed;
                    it->error = QStringLiteral("the other side cancelled");
                    drop(*it);
                    Q_EMIT transfersChanged();
                    startWaiting();
                }
                return;
            }
            // The sender has as many going as it allows, and comes back to us later.
            if (content.value(QLatin1StringView{"waiting"}).toBool()) {
                if (it->status == Transfer::Status::Connecting) {
                    it->status = Transfer::Status::Waiting;
                    Q_EMIT transfersChanged();
                    startWaiting();
                }
                return;
            }
            if (const auto running = running_.find(it->id); running != running_.end()) {
                if (it->status == Transfer::Status::Waiting) {
                    expectConnection(*it);
                    Q_EMIT transfersChanged();
                }
                running->second->signal(signal);
            }
            return;
        }
}

Transfer* Connection::transfer(std::uint64_t id) {
    const auto it = std::find_if(transfers_.begin(), transfers_.end(), [id](const Transfer& t) { return t.id == id; });
    return it == transfers_.end() ? nullptr : &*it;
}

void Connection::onTransferEnded(std::uint64_t id, const std::string& error) {
    auto* t = transfer(id);
    if (!t)
        return;
    if (!t->sending && error.empty()) {
        // The person agreed to replace an existing file when choosing the name. A folder gets a
        // name of its own instead, see Chat::save().
        bool saved = false;
        if (t->folder) {
            saved = !QFileInfo::exists(t->path) && QDir{}.rename(t->part, t->path);
        } else {
            // In one step, so that the file there before is only gone once the new one is there.
            std::error_code failed;
            std::filesystem::rename(toPath(t->part), toPath(t->path), failed);
            saved = !failed;
        }
        if (!saved) {
            // Everything has arrived, so it stays under the other name.
            t->status = Transfer::Status::Failed;
            t->error = QStringLiteral("the file cannot be saved there, it is in %1").arg(QFileInfo{t->part}.fileName());
        }
        t->part.clear();
    } else {
        discard(*t);
    }
    measured_.erase(id);
    expectations_.erase(id);
    if (error.empty())
        log::info("file transfer " + std::to_string(id) + " is done");
    else
        log::warning("file transfer " + std::to_string(id) + " failed: " + error);
    if (t->status != Transfer::Status::Failed) {
        t->status = error.empty() ? Transfer::Status::Done : Transfer::Status::Failed;
        t->error = QString::fromStdString(error);
        if (error.empty())
            t->bytes = t->size;
    }
    // The receiver's answer still has to reach the sender.
    if (auto node = running_.extract(id))
        QTimer::singleShot(5000, this, [transfer = std::shared_ptr<FileTransfer>(std::move(node.mapped()))] {});
    Q_EMIT transfersChanged();
    startWaiting();
}

void Connection::cancelTransfer(std::uint64_t id) {
    auto* t = transfer(id);
    if (!t)
        return;
    const bool waiting = t->status == Transfer::Status::Waiting;
    if (!waiting && t->status != Transfer::Status::Connecting && t->status != Transfer::Status::Running)
        return;
    log::info("file transfer " + std::to_string(id) + " cancelled");
    if (waiting && !t->sending && !running_.contains(id)) {
        // The server was not asked yet, and nobody knows of it.
        if (const auto it = std::ranges::find(waitingAccepts_, t->offerId); it != waitingAccepts_.end())
            waitingAccepts_.erase(it);
    } else if (t->status != Transfer::Status::Running && session_ && state_ == State::Online) {
        session_->sendFileSignal(t->offerId, t->peer, R"({"cancelled":true})");
    }
    t->status = Transfer::Status::Cancelled;
    drop(*t);
    Q_EMIT transfersChanged();
    startWaiting();
}

void Connection::drop(Transfer& t) {
    running_.erase(t.id);
    waitingPeers_.erase(t.id);
    measured_.erase(t.id);
    expectations_.erase(t.id);
    discard(t);
}

void Connection::expectConnection(Transfer& t) {
    t.status = Transfer::Status::Connecting;
    const auto expectation = expectations_[t.id] = ++lastExpectation_;
    QTimer::singleShot(connectTimeout_, this, [this, id = t.id, expectation] {
        auto* t = transfer(id);
        const auto latest = expectations_.find(id);
        if (!t || t->status != Transfer::Status::Connecting || latest == expectations_.end() ||
            latest->second != expectation)
            return;
        log::warning("file transfer " + std::to_string(id) + " failed: no connection in time");
        if (session_ && state_ == State::Online)
            session_->sendFileSignal(t->offerId, t->peer, R"({"cancelled":true})");
        t->status = Transfer::Status::Failed;
        t->error = QStringLiteral("no connection to the other side");
        drop(*t);
        Q_EMIT transfersChanged();
        startWaiting();
    });
}

void Connection::endTransfersWith(std::uint32_t peer) {
    bool ended = false;
    for (auto& t : transfers_)
        // Those that are connected go on by themselves.
        if (t.peer == peer && (t.status == Transfer::Status::Waiting || t.status == Transfer::Status::Connecting)) {
            t.status = Transfer::Status::Failed;
            t.error = QStringLiteral("the other side has left");
            drop(t);
            ended = true;
        }
    if (!ended)
        return;
    Q_EMIT transfersChanged();
    startWaiting();
}

void Connection::clearTransfers() {
    std::erase_if(transfers_, [](const Transfer& t) {
        return t.status == Transfer::Status::Done || t.status == Transfer::Status::Failed ||
               t.status == Transfer::Status::Cancelled;
    });
    Q_EMIT transfersChanged();
}

void Connection::endTransfers() {
    for (auto& t : transfers_)
        if (running_.contains(t.id) || t.status == Transfer::Status::Waiting || t.status == Transfer::Status::Connecting) {
            t.status = Transfer::Status::Failed;
            t.error = QStringLiteral("the connection to the server ended");
            discard(t);
        }
    running_.clear();
    waitingPeers_.clear();
    waitingAccepts_.clear();
    measured_.clear();
    expectations_.clear();
    pendingOffers_.clear();
    ownOffers_.clear();
    offers_.clear();
    Q_EMIT transfersChanged();
}

void Connection::createChannel(const QString& name, bool temporary,
                               std::optional<std::uint32_t> parent, const QString& password) {
    if (!session_)
        return;
    createdPassword_ = server_.temporaryPasswords && temporary ? password : QString{};
    session_->createChannel(name.trimmed().toStdString(), temporary, parent, createdPassword_.toStdString());
}

void Connection::deleteChannel(std::uint32_t channelId) {
    if (session_)
        session_->deleteChannel(channelId);
}

std::optional<std::uint32_t> Connection::sessionOf(const User& user) const {
    const auto same = [&](const User& other) {
        if (!user.fingerprint.empty() || !other.fingerprint.empty())
            return user.fingerprint == other.fingerprint;
        return user.accountId == other.accountId && (user.accountId || user.nickname == other.nickname);
    };
    if (const auto it = server_.users.find(user.sessionId); it != server_.users.end() && same(it->second))
        return user.sessionId;
    // One profile can be there twice, on servers without a database. Then the name decides, and
    // nobody is better than the wrong one.
    std::vector<std::uint32_t> found;
    for (const auto& [id, other] : server_.users)
        if (same(other)) {
            if (other.nickname == user.nickname)
                return id;
            found.push_back(id);
        }
    if (found.size() == 1)
        return found.front();
    log::info("somebody to be moderated has left in the meantime");
    return std::nullopt;
}

void Connection::move(const std::vector<User>& users, std::uint32_t channelId) {
    for (const auto& user : users)
        moves_.emplace_back(user, channelId);
    sendMoves();
}

void Connection::sendMoves() {
    // The server disconnects whoever sends 200 messages within 10 seconds, see MESSAGE_RATE in its
    // session.rs. Half of that leaves enough for everything else.
    constexpr int kAtOnce = 100;
    constexpr std::chrono::milliseconds kEach{100};
    if (!session_ || state_ != State::Online)
        return moves_.clear();
    const auto now = std::chrono::steady_clock::now();
    movesPaidUntil_ = std::max(movesPaidUntil_, now);
    for (; !moves_.empty() && movesPaidUntil_ < now + kAtOnce * kEach; moves_.pop_front()) {
        const auto& [user, channelId] = moves_.front();
        const auto id = sessionOf(user);
        if (!id)
            continue;
        session_->moveUser(*id, channelId);
        movesPaidUntil_ += kEach;
    }
    if (!moves_.empty())
        moveTimer_.start(kEach);
}

void Connection::muteUser(const User& user, bool muted) {
    if (const auto id = sessionOf(user); session_ && id)
        session_->muteUser(*id, muted);
}

void Connection::kick(const User& user, const QString& reason) {
    if (const auto id = sessionOf(user); session_ && id)
        session_->kick(*id, reason.toStdString());
}

void Connection::ban(const User& user, const QString& reason, std::optional<std::uint32_t> minutes) {
    if (const auto id = sessionOf(user); session_ && id)
        session_->ban(*id, reason.toStdString(), minutes);
}

void Connection::setMuted(bool muted) {
    muted_ = muted;
    // Whoever turns the microphone on wants to take part in the conversation.
    deafened_ = deafened_ && muted;
    sendState();
}

void Connection::setDeafened(bool deafened) {
    deafened_ = deafened;
    sendState();
}

void Connection::setAway(bool away) {
    away_ = away;
    sendState();
}

namespace {
/// Where to find what was set for somebody. The key of a profile stays the same when they change
/// their nickname, and tells them apart from others with that name.
QString volumeKey(const User& user) {
    return user.fingerprint.empty() ? QString{} : QStringLiteral("/key-") + QString::fromStdString(user.fingerprint);
}

/// Accounts with a password and bots have no key, and servers without a database derive other keys
/// after each restart. Only there the nickname counts; empty otherwise.
QString volumeName(const User& user) {
    if (!user.fingerprint.empty() && user.accountId)
        return {};
    return QStringLiteral("/name-") + QString::fromStdString(user.nickname).toUtf8().toHex();
}

Connection::Volume readVolume(const QString& group, const User& user) {
    const QSettings settings;
    for (const auto& id : {volumeKey(user), volumeName(user)})
        if (!id.isEmpty() && settings.contains(group + id + QStringLiteral("/percent")))
            return {settings.value(group + id + QStringLiteral("/percent"), 100).toInt(),
                    settings.value(group + id + QStringLiteral("/muted"), false).toBool()};
    return {};
}

void writeVolume(const QString& group, const User& user, const Connection::Volume& v) {
    QSettings settings;
    for (const auto& id : {volumeKey(user), volumeName(user)}) {
        if (id.isEmpty())
            continue;
        settings.setValue(group + id + QStringLiteral("/percent"), v.percent);
        settings.setValue(group + id + QStringLiteral("/muted"), v.muted);
    }
}

const auto kUserVolumes = QStringLiteral("userVolumes");
const auto kScreenVolumes = QStringLiteral("screenVolumes");
}  // namespace

const Connection::Volume& Connection::volume(const User& user) const {
    const auto key = volumeKey(user);
    const auto cacheKey = key.isEmpty() ? volumeName(user) : key;
    if (const auto it = volumes_.constFind(cacheKey); it != volumes_.cend())
        return *it;
    return *volumes_.insert(cacheKey, readVolume(kUserVolumes, user));
}

int Connection::volumeOf(const User& user) const { return volume(user).percent; }

bool Connection::mutedForMe(const User& user) const { return volume(user).muted; }

void Connection::storeVolume(const User& user, const Volume& v) {
    const auto key = volumeKey(user);
    const auto name = volumeName(user);
    volumes_[key.isEmpty() ? name : key] = v;
    writeVolume(kUserVolumes, user, v);
    // Others with the name may have been read before.
    if (!key.isEmpty())
        volumes_.remove(name);
    applyVolume(user);
}

void Connection::setVolumeOf(const User& user, int percent) {
    auto v = volume(user);
    v.percent = percent;
    storeVolume(user, v);
}

void Connection::setMutedForMe(const User& user, bool muted) {
    auto v = volume(user);
    v.muted = muted;
    storeVolume(user, v);
}

void Connection::applyVolume(const User& user) {
    const auto& v = volume(user);
    audio_.engine().setUserVolume(user.sessionId, v.muted ? 0.0f : static_cast<float>(v.percent) / 100);
}

int Connection::screenVolumeOf(const User& user) const { return readVolume(kScreenVolumes, user).percent; }

bool Connection::screenMutedOf(const User& user) const { return readVolume(kScreenVolumes, user).muted; }

void Connection::setScreenVolumeOf(const User& user, int percent, bool muted) {
    writeVolume(kScreenVolumes, user, {percent, muted});
    applyScreenVolume(user);
}

void Connection::applyScreenVolume(const User& user) {
    const float volume = screenMutedOf(user) ? 0.0f : static_cast<float>(screenVolumeOf(user)) / 100;
    audio_.engine().setScreenVolume(user.sessionId, volume);
}

void Connection::start() {
    session_.reset();
    entry_.reset();
    createdPassword_.clear();
    clearWhisper();  // Ids only mean something within one connection.
    // So do offers. Transfers that are connected already go on without the server.
    pendingOffers_.clear();
    ownOffers_.clear();
    offers_.clear();
    waitingAccepts_.clear();
    // Those not connected yet would need the server, which does not know of them any more.
    for (auto& t : transfers_)
        if (t.status == Transfer::Status::Waiting || t.status == Transfer::Status::Connecting) {
            t.status = Transfer::Status::Failed;
            t.error = QStringLiteral("the connection to the server ended");
            drop(t);
        }
    Q_EMIT transfersChanged();
    ++attempt_;
    config_.knownServers = knownServers();
    listener_ = std::make_unique<Listener>(*this);
    try {
        session_ = std::make_unique<Session>(config_, audio_.engine(), *listener_, &screen_, &sound_, &camera_);
    } catch (const std::exception& e) {
        onClosed({CloseReason::Unreachable, {}, e.what()});
    }
}

void Connection::stop() {
    retry_.stop();
    session_.reset();
    listener_.reset();
    audioUse_.reset();
    voiceReady_ = false;
    server_ = {};
    clearWhisper();
    endScreens();
    endTransfers();
}

void Connection::setState(State state) {
    state_ = state;
    Q_EMIT stateChanged();
}

void Connection::sendState() {
    audio_.engine().setMuted(muted_);
    audio_.engine().setDeafened(deafened_);
    if (session_ && state_ == State::Online)
        session_->setState(muted_, deafened_, away_);
    Q_EMIT stateChanged();
}

void Connection::onWelcome(const ServerState& server) {
    server_ = server;
    // Remembered once it got us in: a key, or that an authority vouches for this server.
    if (const auto certificate = QString::fromStdString(session_ ? session_->certificate() : std::string{});
        !certificate.isEmpty() && certificate != trustedCertificate(address_)) {
        trustCertificate(address_, certificate);
        config_.trustedKey = certificate.toStdString();
    }
    // Without a certificate it is a server on this computer.
    if (const auto identity = session_ ? session_->identity() : Session::Identity{}; !identity.key.empty())
        rememberServer(identity.id, {config_.url, identity.key});
    log::info("welcome from \"" + log::brief(server.serverName) + "\": " + std::to_string(server.users.size()) +
              " user(s), " + std::to_string(server.channels.size()) + " channel(s)");
    attempts_ = 0;
    requestedIcons_.clear();
    requestIcons();
    for (const auto& [id, user] : server_.users) {
        applyVolume(user);
        applyScreenVolume(user);
    }
    setState(State::Online);
    Q_EMIT serverChanged();
    // Before we are away, or the server would take us out of the first channel, and back there.
    if (wantedChannel_ && server_.channels.contains(*wantedChannel_))
        enter({.channel = *wantedChannel_, .returning = true});
    if (muted_ || deafened_ || away_)
        sendState();
}

void Connection::requestIcons() {
    std::set<QByteArray> used;
    std::vector<std::string> missing;
    const auto need = [&](const std::string& icon) {
        if (icon.empty())
            return;
        auto key = QByteArray::fromStdString(icon);
        if (!icons_.contains(key) && requestedIcons_.insert(icon).second)
            missing.push_back(icon);
        used.insert(std::move(key));
    };
    for (const auto& [id, channel] : server_.channels)
        need(channel.icon);
    for (const auto& [id, user] : server_.users)
        for (const auto& badge : user.badges)
            need(badge.icon);
    // Those the server has sent in this session stay, as it would not send them again.
    icons_.removeIf([&](const auto& it) {
        return !used.contains(it.key()) && !requestedIcons_.contains(it.key().toStdString());
    });
    if (!missing.empty() && session_)
        session_->requestIcons(missing);
}

void Connection::onChannelIcon(const std::string& icon, const std::string& png) {
    const auto key = QByteArray::fromStdString(icon);
    if (!requestedIcons_.contains(icon) || icons_.contains(key))
        return;
    auto file = QByteArray::fromBase64(QByteArray::fromStdString(png));
    if (QCryptographicHash::hash(file, QCryptographicHash::Sha256).toHex() != key) {
        log::warning("the server sent another picture than the one asked for");
        return;
    }
    // The size is checked before anything is unpacked: a small file can hold a huge picture.
    QBuffer buffer{&file};
    QImageReader reader{&buffer, "png"};
    const QImage image = reader.size() == QSize{64, 64} ? reader.read() : QImage{};
    if (image.isNull()) {
        log::warning("the picture of a channel or group cannot be read");
        return;
    }
    icons_.insert(key, image);
    Q_EMIT iconsChanged();
}

void Connection::onClosed(const Closed& closed) {
    constexpr std::array kDelaysMs{1000, 2000, 5000, 10000, 30000};
    voiceReady_ = false;
    // While reconnecting, the server may still consider the old connection alive and the
    // nickname taken, or not be fully up yet. Every other refusal is final. Without a code, the
    // encrypted connection broke off while it was being set up, which says nothing about trust.
    const bool temporary = (closed.reason != CloseReason::Untrusted || closed.code.empty()) &&
                           closed.reason != CloseReason::ProtocolMismatch &&
                           (closed.reason != CloseReason::Refused ||
                            closed.code == "nickname_in_use" || closed.code == "server_full" ||
                            closed.code == "too_many_attempts" || closed.code == "unavailable");
    log::warning(std::string{"connection ended: "} + nameOf(closed.reason) +
                 (closed.code.empty() ? "" : " (" + log::brief(closed.code) + ")") +
                 (closed.message.empty() ? "" : ": " + log::brief(closed.message)));
    if (state_ != State::Connecting && temporary) {
        const auto step = std::min<std::size_t>(static_cast<std::size_t>(attempts_++), kDelaysMs.size() - 1);
        log::info("trying again in " + std::to_string(kDelaysMs[step]) + " ms");
        server_.users.clear();
        clearWhisper();
        endScreens();
        setState(State::Reconnecting);
        Q_EMIT serverChanged();
        retry_.start(kDelaysMs[step]);
        return;
    }
    const auto reason = explain(closed);
    // A copy, as the questions stay open while a link may lead elsewhere.
    const auto server = address_;
    stop();
    setState(State::Offline);
    Q_EMIT this->closed(reason);
    if (closed.reason == CloseReason::Untrusted && closed.code == "unknown_certificate" &&
        !closed.fingerprint.empty())
        Q_EMIT certificateUnknown(server, QString::fromStdString(closed.fingerprint));
    if (closed.reason == CloseReason::Untrusted && closed.code == "certificate_now_public")
        Q_EMIT certificateNowPublic(server);
    if (closed.reason == CloseReason::Untrusted && closed.code == "server_elsewhere") {
        QStringList hosts;
        for (const auto& place : config_.knownServers[closed.serverId])
            if (const QUrl url{QString::fromStdString(place)}; !url.host().isEmpty())
                hosts << url.authority();
        Q_EMIT serverKnownElsewhere(server, QString::fromStdString(closed.serverId), hosts);
    }
    const auto client = QString::fromStdString(closed.client);
    if (isNewer(client, QStringLiteral(OPENSPEAK_VERSION)))
        Q_EMIT updateNeeded(client);
}

QString Connection::explain(const Closed& closed) const {
    // Servers that turn away a client of another version say which one they need.
    const auto client = QString::fromStdString(closed.client);
    if (!client.isEmpty() && (closed.reason == CloseReason::ProtocolMismatch || closed.code == "unsupported_version" ||
                              closed.code == "profile_required")) {
        if (isNewer(client, QStringLiteral(OPENSPEAK_VERSION)))
            return tr("This server needs OpenSpeak %1 or newer. You have %2.").arg(client, QStringLiteral(OPENSPEAK_VERSION));
        return tr("This server is older than your OpenSpeak. Whoever runs it has to update it.");
    }
    switch (closed.reason) {
    case CloseReason::Refused:
        return describe(closed.code, closed.message);
    case CloseReason::Unreachable:
        return tr("The server cannot be reached. Check the address, and whether the server is "
                  "running.");
    case CloseReason::Untrusted:
        if (closed.code == "unknown_certificate")
            return tr("This server's certificate is not trusted yet.");
        if (closed.code == "certificate_changed")
            return tr("Warning: this server's certificate has changed. Somebody may be trying to "
                      "listen in. Connect only with a new link from whoever runs the server.");
        if (closed.code == "certificate_not_public")
            return tr("Warning: this server used to have a certificate of an authority, and now "
                      "has one it made itself. Somebody may be trying to listen in. Connect only "
                      "with a new link from whoever runs the server.");
        if (closed.code == "certificate_now_public")
            return tr("Warning: this server used to have the key you trust, and now has a certificate of an "
                      "authority with another key.");
        if (closed.code == "server_elsewhere")
            return tr("Warning: this server claims to be another one that you know. It may be trying to log in "
                      "there as you.");
        return tr("No secure connection is possible: the server does not use encryption, or its "
                  "certificate is not valid.");
    case CloseReason::ProtocolMismatch:
        return tr("Server and client versions do not fit together.");
    case CloseReason::VoiceFailed:
        return tr("The server answers, but voice does not get through. Its UDP port may be "
                  "blocked by a firewall.");
    case CloseReason::ServerClosed:
        return tr("The server closed the connection.");
    }
    return {};
}

QString Connection::describe(const std::string& code, const std::string& message) const {
    const auto reason = QString::fromStdString(message);
    if (code == "authentication_failed")
        return config_.password.empty() ? tr("This server needs a password.") : tr("The password is wrong.");
    if (code == "wrong_server")
        return tr("The login was refused, as you do not see the server's own certificate. Either somebody is in "
                  "between, or whoever runs the server has to name its address with --public-host.");
    if (code == "account_required")
        return tr("This name belongs to somebody else on this server. Choose another one.");
    if (code == "channel_password")
        return tr("This channel needs a password.");
    if (code == "too_many_attempts")
        return tr("Too many failed attempts. Wait a minute.");
    if (code == "too_many_messages")
        return tr("You are writing too quickly. Your last message was not sent.");
    if (code == "flooding")
        return tr("The server disconnected you because far too much came from you in a short time.");
    if (code == "too_many_channel_changes")
        return tr("You are changing channels too quickly. Wait a moment.");
    if (code == "invalid_nickname")
        return tr("The server does not accept this nickname. Use 1 to 32 characters.");
    if (code == "nickname_in_use")
        return tr("Somebody on the server already uses this nickname.");
    // See `admit` in the server's hub.rs.
    if (code == "server_full" && reason == QStringLiteral("you are connected too many times already, with other names"))
        return tr("You are connected to this server too many times already, with other names.");
    if (code == "server_full" && reason == QStringLiteral("too many are connected from your address already"))
        return tr("Too many people are connected to this server from your address already.");
    if (code == "server_full")
        return tr("The server is full.");
    if (code == "too_much")
        return tr("The server announces more people or channels than OpenSpeak can show.");
    if (code == "unsupported_version")
        return tr("Server and client versions do not fit together.");
    // Not by a moderator, see REPLACED in the server's hub.rs.
    if (code == "kicked" && reason == QStringLiteral("you have connected again, maybe on another computer"))
        return tr("You have connected again with this name, maybe on another computer. That ended this connection.");
    if (code == "kicked")
        return reason.isEmpty() ? tr("You were removed from the server.")
                                : tr("You were removed from the server: %1").arg(reason);
    if (code == "banned")
        return reason.isEmpty() ? tr("You are banned from this server.")
                                : tr("You are banned from this server: %1").arg(reason);
    if (code == "permission_denied")
        return tr("You are not allowed to do this.");
    if (code == "not_found" || code == "unknown_channel")
        return tr("This does not exist any more.");
    if (code == "unavailable")
        return tr("The server cannot do this right now.");
    return reason;
}

void Connection::ping() {
    if (session_ && state_ == State::Online)
        session_->ping();
}

}  // namespace openspeak::app

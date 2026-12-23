#include "core/session.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <rtc/rtc.hpp>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/audio_engine.hpp"
#include "core/rtp.hpp"
#include "core/screen_engine.hpp"
#include "core/screen_sound.hpp"

namespace openspeak {
namespace {

using nlohmann::json;

constexpr int kProtocolVersion = 2;
/// Screens watched at once, as many as the server knows at most.
constexpr int kMaxWatched = 4;
/// Screens and webcams together.
constexpr int kMaxViews = 10;
/// Enough for a sharp face; the server allows at most 2500.
constexpr int kCameraKbps = 1500;

std::vector<Badge> parseBadges(const json& j) {
    std::vector<Badge> badges;
    if (const auto list = j.find("badges"); list != j.end() && list->is_array())
        for (const auto& b : *list)
            badges.push_back({b.at("name").get<std::string>(), b.at("icon").get<std::string>(), b.value("admin", false)});
    return badges;
}

User parseUser(const json& j) {
    User user;
    user.sessionId = j.at("session_id");
    user.nickname = j.at("nickname");
    if (const auto account = j.find("account_id"); account != j.end() && !account->is_null())
        user.accountId = account->get<std::uint32_t>();
    user.channelId = j.at("channel_id");
    user.muted = j.at("muted");
    user.deafened = j.at("deafened");
    user.sharing = j.value("sharing", false);
    user.away = j.value("away", false);
    user.bot = j.value("bot", false);
    user.silenced = j.value("silenced", false);
    user.camera = j.value("camera", false);
    user.admin = j.value("admin", false);
    user.badges = parseBadges(j);
    if (const auto it = j.find("fingerprint"); it != j.end() && it->is_string())
        user.fingerprint = *it;
    return user;
}

Channel parseChannel(const json& j) {
    Channel channel{j.at("name"), j.value("temporary", false), std::nullopt, j.value("afk", false), {}};
    if (const auto parent = j.find("parent_id"); parent != j.end() && !parent->is_null())
        channel.parentId = parent->get<std::uint32_t>();
    if (const auto icon = j.find("icon"); icon != j.end() && icon->is_string())
        channel.icon = *icon;
    channel.password = j.value("password", false);
    return channel;
}

/// Errors that end a connection which had been accepted.
bool isFinal(const std::string& code) { return code == "kicked" || code == "banned"; }

}  // namespace

std::map<std::optional<std::uint32_t>, std::vector<std::uint32_t>> ServerState::channelTree() const {
    // Whoever does not reach the top, because something is missing, in a loop or too deep, is there.
    const auto parentOf = [this](const Channel& channel) -> std::optional<std::uint32_t> {
        const auto* current = &channel;
        for (int steps = 0; steps < kMaxDepth; ++steps) {
            if (!current->parentId)
                return channel.parentId;
            const auto it = channels.find(*current->parentId);
            if (it == channels.end())
                return current == &channel ? std::nullopt : channel.parentId;
            current = &it->second;
        }
        return std::nullopt;
    };
    std::map<std::optional<std::uint32_t>, std::vector<std::uint32_t>> tree;
    for (const auto& [id, channel] : channels)
        tree[parentOf(channel)].push_back(id);
    return tree;
}

std::vector<std::uint32_t> ServerState::channelsIn(std::optional<std::uint32_t> parent) const {
    auto tree = channelTree();
    return std::move(tree[parent]);
}

std::string keyFingerprint(const std::vector<std::byte>& certificate) {
    const auto* data = reinterpret_cast<const unsigned char*>(certificate.data());
    X509* parsed = d2i_X509(nullptr, &data, static_cast<long>(certificate.size()));
    if (!parsed)
        return {};
    unsigned char* key = nullptr;
    const int length = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(parsed), &key);
    X509_free(parsed);
    if (length <= 0)
        return {};
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int size = 0;
    const bool hashed = EVP_Digest(key, static_cast<std::size_t>(length), digest, &size, EVP_sha256(), nullptr) == 1;
    OPENSSL_free(key);
    if (!hashed)
        return {};
    // Base64 for URLs, without padding.
    unsigned char text[64];
    const int written = EVP_EncodeBlock(text, digest, static_cast<int>(size));
    std::string encoded{reinterpret_cast<const char*>(text), static_cast<std::size_t>(written)};
    std::ranges::replace(encoded, '+', '-');
    std::ranges::replace(encoded, '/', '_');
    while (!encoded.empty() && encoded.back() == '=')
        encoded.pop_back();
    return encoded;
}

namespace {

/// Whether a URL may be used: with encryption, or without it on this computer.
bool allowed(std::string_view url) {
    const bool encrypted = url.starts_with("wss://");
    if (!encrypted && !url.starts_with("ws://"))
        return false;
    auto host = url.substr(encrypted ? 6 : 5);
    host = host.substr(0, host.find_first_of("/?#"));
    // What stands before an @ only looks like the host.
    if (host.empty() || host.find_first_of("@\\") != std::string_view::npos)
        return false;
    if (encrypted)
        return true;
    if (const auto colon = host.rfind(':'); colon != std::string_view::npos && host.back() != ']') {
        if (host.find_first_not_of("0123456789", colon + 1) != std::string_view::npos)
            return false;
        host = host.substr(0, colon);
    }
    // All of 127.x.x.x is this computer, but a name could start like that.
    const bool loopback = host.starts_with("127.") && std::ranges::count(host, '.') == 3 &&
                          host.find_first_not_of("0123456789.") == std::string_view::npos;
    return loopback || host == "localhost" || host == "[::1]";
}

/// The name in a URL, in lower case as in certificates, without port and brackets.
std::string hostOf(std::string_view url) {
    url = url.substr(url.find("://") + 3);
    url = url.substr(0, url.find_first_of("/?#"));
    if (url.starts_with('['))
        url = url.substr(1, url.find(']') - 1);
    else
        url = url.substr(0, url.rfind(':'));
    std::string host{url};
    std::ranges::transform(host, host.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    return host;
}

}  // namespace

struct Session::Impl : std::enable_shared_from_this<Impl> {
    Impl(Config c, AudioEngine& e, SessionListener& l, ScreenEngine* s, ScreenSound* sound, ScreenEngine* camera)
        : config{std::move(c)}, engine{e}, screen{s}, sound{sound}, camera{s ? camera : nullptr}, listener{&l} {}

    void start() {
        if (!allowed(config.url))
            throw std::invalid_argument{"connections to other computers are encrypted"};
        // Callbacks hold weak references, or the object would keep itself alive.
        const auto weak = weak_from_this();
        rtc::WebSocket::Configuration wsConfig;
        wsConfig.verifyCertificate = [weak](const rtc::binary& certificate, bool trusted) {
            const auto self = weak.lock();
            return self && self->checkCertificate(certificate, trusted);
        };
        wsConfig.connectionTimeout = std::chrono::seconds{10};
        wsConfig.pingInterval = std::chrono::seconds{15};
        wsConfig.maxOutstandingPings = 2;
        // The welcome names everybody and every channel, which is long on a large server.
        wsConfig.maxMessageSize = 8 * 1024 * 1024;
        ws = std::make_shared<rtc::WebSocket>(wsConfig);

        // The server starts with a challenge, which the hello answers.
        ws->onMessage([](const rtc::binary&) {},
                      [weak](const std::string& text) {
                          if (const auto self = weak.lock())
                              self->onText(text);
                      });
        ws->onError([weak](const std::string& error) {
            if (const auto self = weak.lock())
                self->finish(error.find("TLS") != std::string::npos ? CloseReason::Untrusted
                                                                    : CloseReason::Unreachable,
                             error);
        });
        ws->onClosed([weak] {
            if (const auto self = weak.lock())
                self->finish(CloseReason::ServerClosed, "the server closed the connection");
        });
        ws->open(config.url);
    }

    void stop() {
        engine.setSink(nullptr);
        engine.setWhisperTarget(0);
        endScreens();
        {
            // Waits for a running listener call; none starts afterwards.
            const std::lock_guard lock{listenerMutex};
            listener = nullptr;
        }
        ws->resetCallbacks();
        // The network thread may be setting up voice right now; afterwards it does not any more.
        Media current;
        {
            const std::lock_guard lock{mediaMutex};
            stopped = true;
            current = media;
        }
        for (const auto& track : current.receiving)
            track->resetCallbacks();
        for (const auto& track : current.viewTracks)
            track->resetCallbacks();
        for (const auto& track : {current.microphone, current.screenTrack, current.cameraTrack})
            if (track)
                track->resetCallbacks();
        if (current.pc) {
            current.pc->resetCallbacks();
            current.pc->close();
        }
        // The connection may have come up in between and handed out its tracks.
        engine.setSink(nullptr);
        endScreens();
        ws->close();
    }

    void endScreens() {
        if (sound) {
            sound->setSharing(false);
            sound->setWatched(false);
            sound->setSink({});
        }
        if (camera) {
            camera->stopSharing();
            camera->setWatched(false);
            camera->setSinks({}, {});
        }
        if (!screen)
            return;
        screen->stopSharing();
        screen->setWatched(false);
        screen->setSinks({}, {});
    }

    template <typename Call>
    void notify(Call&& call) {
        const std::lock_guard lock{listenerMutex};
        if (listener && !finished)
            call(*listener);
    }

    void finish(CloseReason reason, const std::string& message) {
        engine.setSink(nullptr);
        endScreens();
        const std::lock_guard lock{listenerMutex};
        if (listener && !std::exchange(finished, true))
            listener->onClosed(refusal ? *refusal : Closed{reason, {}, message});
    }

    /// During the TLS handshake. `trusted`: an authority signed it for the name we connect to.
    bool checkCertificate(const rtc::binary& certificate, bool trusted) {
        const auto key = keyFingerprint(certificate);
        const auto& wanted = config.trustedKey;
        std::string problem, message;
        if (trusted) {
            // An authority vouches for the name only. Whoever trusted a key wanted this very
            // server, so another one needs the user's word, as any other change.
            if (!wanted.empty() && wanted != kPublicCertificate && wanted != key) {
                problem = "certificate_now_public";
                message = "the server's certificate used to be its own, now an authority signed another one";
            }
        } else if (key.empty()) {
            problem = "unknown_certificate";
            message = "the server's certificate makes no sense";
        } else if (wanted.empty()) {
            problem = "unknown_certificate";
            message = "the server's certificate is not known yet";
        } else if (wanted == kPublicCertificate) {
            problem = "certificate_not_public";
            message = "the server's certificate used to be signed by an authority, now it is not";
        } else if (wanted != key) {
            problem = "certificate_changed";
            message = "the server's certificate has another key than before";
        }
        const std::lock_guard lock{listenerMutex};
        if (!problem.empty()) {
            refusal = Closed{CloseReason::Untrusted, problem, message, {}, key};
            return false;
        }
        shownCertificate = trusted && wanted != key ? std::string{kPublicCertificate} : key;
        identity.key = key;
        seen = SeenServer{key, trusted ? hostOf(config.url) : std::string{}};
        return true;
    }

    /// Before we prove who we are, see Config::knownServers. ws:// only goes to this computer.
    bool checkServer(const std::string& id) {
        const std::lock_guard lock{listenerMutex};
        const auto known = config.knownServers.find(id);
        if (!config.profile || identity.key.empty() || known == config.knownServers.end() ||
            known->second.contains(config.url) || known->second.contains(identity.key)) {
            // Only now, as the id is remembered for this address and key after the welcome.
            identity.id = id;
            return true;
        }
        refusal = Closed{CloseReason::Untrusted, "server_elsewhere",
                         "the server says it is one that we know from another address, with another key", {},
                         identity.key, id};
        return false;
    }

    /// Ends the session if the server announces more than any has. False if it does not.
    bool tooMuch(std::size_t users, std::size_t channels) {
        if (users <= ServerState::kMaxUsers && channels <= ServerState::kMaxChannels)
            return false;
        {
            const std::lock_guard lock{listenerMutex};
            refusal = Closed{CloseReason::Refused, "too_much",
                             "the server announces more people or channels than OpenSpeak can show"};
        }
        finish(CloseReason::Refused, {});
        return true;
    }

    void send(const char* type, json data) {
        const auto text = json{{"v", kProtocolVersion}, {"type", type}, {"data", std::move(data)}}.dump();
        try {
            if (ws->isOpen())
                ws->send(text);
        } catch (const std::runtime_error&) {
            // Closed in the meantime, which is reported separately.
        }
    }

    /// `bound`: the server wants to know which certificate we see.
    void hello(const std::string& nonce, const std::string& serverId, bool bound) {
        json data{{"nickname", config.nickname}};
        if (config.account) {
            data["account_password"] = config.password;
        } else {
            if (!config.password.empty())
                data["password"] = config.password;
            if (config.profile) {
                std::optional<SeenServer> server;
                if (bound) {
                    const std::lock_guard lock{listenerMutex};
                    server = seen;
                }
                const auto login = signLogin(*config.profile, nonce, serverId, server);
                data["identity"] = {{"public_key", login.publicKey}, {"signature", login.signature}};
                if (server)
                    data["identity"]["server"] = {{"key", server->key}, {"host", server->host}};
            }
        }
        // Then those sharing may send it, if everyone watching can show it.
        if (screen && ScreenEngine::canShowH264())
            data["h264"] = true;
        send("hello", std::move(data));
    }

    bool isFinished() {
        const std::lock_guard lock{listenerMutex};
        return finished;
    }

    void onText(const std::string& text) {
        // The connection may stay open for a moment, but nothing the server says counts any more.
        if (isFinished())
            return;
        try {
            const auto message = json::parse(text);
            if (message.at("v") != kProtocolVersion) {
                // Servers say in their refusal which client version they need.
                std::string client;
                if (message.value("type", "") == "error" && message.contains("data") &&
                    message.at("data").is_object())
                    client = message.at("data").value("client", "");
                {
                    const std::lock_guard lock{listenerMutex};
                    refusal = Closed{CloseReason::ProtocolMismatch, {},
                                     "the server speaks a different protocol version", client};
                }
                finish(CloseReason::ProtocolMismatch, {});
                return;
            }
            handle(message.at("type"), message.at("data"));
        } catch (const std::exception& e) {
            notify([&](auto& l) { l.onError({}, std::string{"unexpected server message: "} + e.what()); });
        }
    }

    void handle(const std::string& type, const json& data) {
        if (type == "challenge") {
            // One login per connection: more would only serve somebody who collects them.
            if (std::exchange(challenged, true))
                return;
            const std::string id = data.at("server_id");
            if (checkServer(id))
                hello(data.at("nonce"), id, data.value("bound", false));
            else
                finish(CloseReason::Untrusted, {});
        } else if (type == "welcome") {
            // What is remembered about the server with it must have been checked first.
            if (!challenged)
                throw std::runtime_error{"a welcome before the login"};
            if (tooMuch(data.at("users").size(), data.at("channels").size()))
                return;
            ServerState snapshot;
            {
                const std::lock_guard lock{stateMutex};
                state = {};
                state.ownSessionId = data.at("session_id");
                state.serverName = data.at("server_name");
                state.maxScreenKbps = data.value("max_screen_kbps", 0);
                state.files = data.value("files", false);
                state.maxWatched = std::clamp(data.value("max_watched", 1), 1, kMaxWatched);
                state.screenSound = data.value("screen_sound", false);
                state.maxViews = std::clamp(data.value("max_views", 0), 0, kMaxViews);
                state.screenSoundSlots = std::clamp(data.value("screen_sound_slots", 0), 0,
                                                    static_cast<int>(AudioEngine::kScreenSoundSlots));
                state.ping = data.value("ping", false);
                state.temporaryPasswords = data.value("temporary_passwords", false);
                for (const auto& c : data.at("channels"))
                    state.channels[c.at("id")] = parseChannel(c);
                for (const auto& u : data.at("users"))
                    state.users[u.at("session_id")] = parseUser(u);
                snapshot = state;
            }
            notify([&](auto& l) { l.onWelcome(snapshot); });
            startMedia();
        } else if (type == "pong") {
            const std::uint32_t id = data.at("id");
            std::optional<double> ms;
            {
                const std::lock_guard lock{pingMutex};
                if (const auto it = pings.find(id); it != pings.end()) {
                    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - it->second).count();
                    pings.erase(it);
                }
            }
            if (ms)
                notify([&](auto& l) { l.onPong(*ms); });
        } else if (type == "media_answer") {
            const auto pc = currentMedia().pc;
            if (!pc)
                throw std::runtime_error{"an answer for voice without an offer"};
            pc->setRemoteDescription({data.at("sdp").get<std::string>(), rtc::Description::Type::Answer});
        } else if (type == "user_joined") {
            const auto user = parseUser(data.at("user"));
            std::size_t users = 0;
            {
                const std::lock_guard lock{stateMutex};
                state.users[user.sessionId] = user;
                users = state.users.size();
            }
            if (tooMuch(users, 0))
                return;
            notify([&](auto& l) { l.onUserJoined(user); });
        } else if (type == "user_left") {
            std::optional<User> user;
            {
                const std::lock_guard lock{stateMutex};
                if (auto node = state.users.extract(data.at("session_id").get<std::uint32_t>()))
                    user = std::move(node.mapped());
            }
            if (user)
                notify([&](auto& l) { l.onUserLeft(*user); });
        } else if (type == "user_moved") {
            changeUser(data, [&](User& u) { u.channelId = data.at("channel_id"); });
        } else if (type == "user_state") {
            changeUser(data, [&](User& u) {
                u.muted = data.at("muted");
                u.deafened = data.at("deafened");
                u.away = data.value("away", false);
            });
        } else if (type == "user_silenced") {
            changeUser(data, [&](User& u) { u.silenced = data.at("silenced"); });
        } else if (type == "user_badges") {
            changeUser(data, [&](User& u) {
                u.admin = data.at("admin");
                u.badges = parseBadges(data);
            });
        } else if (type == "user_sharing") {
            const bool sharing = data.at("sharing");
            if (screen && !sharing && data.at("session_id") == ownSessionId())
                screen->stopSharing();
            changeUser(data, [&](User& u) { u.sharing = sharing; });
        } else if (type == "user_camera") {
            const bool on = data.at("camera");
            if (camera && !on && data.at("session_id") == ownSessionId())
                camera->stopSharing();
            changeUser(data, [&](User& u) { u.camera = on; });
        } else if (type == "server_renamed") {
            ServerState snapshot;
            {
                const std::lock_guard lock{stateMutex};
                state.serverName = data.at("name");
                snapshot = state;
            }
            notify([&](auto& l) { l.onServerChanged(snapshot); });
        } else if (type == "screen_limit") {
            // Only a new limit: whether screens can be shared was settled on connecting.
            const int kbps = data.at("max_screen_kbps");
            ServerState snapshot;
            {
                const std::lock_guard lock{stateMutex};
                if (state.maxScreenKbps <= 0 || kbps <= 0)
                    return;
                state.maxScreenKbps = kbps;
                snapshot = state;
            }
            if (screen)
                screen->setMaxKbps(kbps);
            if (camera)
                camera->setMaxKbps(std::min(kbps, kCameraKbps));
            notify([&](auto& l) { l.onServerChanged(snapshot); });
        } else if (type == "watchers") {
            const auto watchers = data.at("session_ids").get<std::set<std::uint32_t>>();
            if (screen) {
                screen->setH264Watchers(data.value("h264", false));
                screen->setWatched(!watchers.empty());
            }
            if (sound)
                sound->setWatched(!watchers.empty());
            std::set<std::uint32_t> cameraWatchers;
            if (const auto it = data.find("camera_ids"); it != data.end() && it->is_array())
                cameraWatchers = it->get<std::set<std::uint32_t>>();
            if (camera) {
                camera->setH264Watchers(data.value("h264", false));
                camera->setWatched(!cameraWatchers.empty());
            }
            notify([&](auto& l) { l.onWatchersChanged(watchers); });
            notify([&](auto& l) { l.onCameraWatchersChanged(cameraWatchers); });
        } else if (type == "channel_message" || type == "private_message") {
            TextMessage message{data.at("from"), std::nullopt, data.at("text")};
            if (type == "private_message")
                message.to = data.at("to").get<std::uint32_t>();
            if (const auto bot = data.find("bot_name"); bot != data.end() && bot->is_string())
                message.botName = bot->get<std::string>();
            message.announcement = data.value("announcement", false);
            notify([&](auto& l) { l.onMessage(message); });
        } else if (type == "file_offered") {
            FileOffer offer{data.at("offer_id"), data.at("from"), std::nullopt, std::nullopt,
                            data.at("name"), data.at("size")};
            if (const auto channel = data.find("channel_id"); channel != data.end() && !channel->is_null())
                offer.channelId = channel->get<std::uint32_t>();
            if (const auto to = data.find("to"); to != data.end() && !to->is_null())
                offer.to = to->get<std::uint32_t>();
            if (const auto token = data.find("token"); token != data.end() && !token->is_null())
                offer.token = token->get<std::uint32_t>();
            offer.folder = data.value("folder", false);
            notify([&](auto& l) { l.onFileOffered(offer); });
        } else if (type == "file_cancelled") {
            const std::uint32_t id = data.at("offer_id");
            notify([&](auto& l) { l.onFileCancelled(id); });
        } else if (type == "file_peer") {
            FilePeer peer{data.at("offer_id"), data.at("session_id"), data.at("sending"), {}};
            for (const auto& server : data.at("ice")) {
                const auto text = [&](const char* key) {
                    const auto it = server.find(key);
                    return it != server.end() && it->is_string() ? it->get<std::string>() : std::string{};
                };
                peer.ice.push_back({text("address"), text("username"), text("credential")});
            }
            notify([&](auto& l) { l.onFilePeer(peer); });
        } else if (type == "file_signal") {
            const std::uint32_t id = data.at("offer_id"), from = data.at("from");
            const auto signal = data.at("signal").get<std::string>();
            notify([&](auto& l) { l.onFileSignal(id, from, signal); });
        } else if (type == "channel_created" || type == "channel_changed") {
            const auto& channel = data.at("channel");
            std::size_t channels = 0;
            changeServer([&] {
                state.channels[channel.at("id")] = parseChannel(channel);
                channels = state.channels.size();
            });
            tooMuch(0, channels);
        } else if (type == "channel_removed") {
            changeServer([&] { state.channels.erase(data.at("channel_id").get<std::uint32_t>()); });
        } else if (type == "channel_icon") {
            const std::string icon = data.at("icon"), png = data.at("png");
            notify([&](auto& l) { l.onChannelIcon(icon, png); });
        } else if (type == "permissions") {
            Permissions permissions;
            permissions.server = data.at("server").get<std::set<std::string>>();
            for (const auto& c : data.at("channels"))
                permissions.channels[c.at("channel_id")] =
                    c.at("permissions").get<std::set<std::string>>();
            changeServer([&] { state.permissions = std::move(permissions); });
        } else if (type == "error") {
            const std::string code = data.at("code"), text = data.at("message");
            bool welcomed = false;
            {
                const std::lock_guard lock{stateMutex};
                welcomed = state.ownSessionId != 0;
            }
            if (welcomed && !isFinal(code))
                notify([&](auto& l) { l.onError(code, text); });
            else {  // The server closes the connection next; report this as the reason.
                const std::lock_guard lock{listenerMutex};
                refusal = Closed{CloseReason::Refused, code, text, data.value("client", "")};
            }
        }
        // Unknown types are additions of a newer server and safe to ignore.
    }

    std::uint32_t ownSessionId() const {
        const std::lock_guard lock{stateMutex};
        return state.ownSessionId;
    }

    template <typename Change>
    void changeServer(Change&& change) {
        ServerState snapshot;
        {
            const std::lock_guard lock{stateMutex};
            change();
            snapshot = state;
        }
        notify([&](auto& l) { l.onServerChanged(snapshot); });
    }

    template <typename Change>
    void changeUser(const json& data, Change&& change) {
        User changed;
        {
            const std::lock_guard lock{stateMutex};
            const auto it = state.users.find(data.at("session_id").get<std::uint32_t>());
            if (it == state.users.end())
                return;
            change(it->second);
            changed = it->second;
        }
        notify([&](auto& l) { l.onUserChanged(changed); });
    }

    /// What carries voice and screens. Set up once, on the network thread, and read elsewhere.
    struct Media {
        std::shared_ptr<rtc::PeerConnection> pc;
        std::shared_ptr<rtc::Track> microphone;
        std::vector<std::shared_ptr<rtc::Track>> receiving;
        std::shared_ptr<rtc::Track> screenTrack;
        std::vector<std::shared_ptr<rtc::Track>> viewTracks;
        std::shared_ptr<rtc::Track> soundTrack;
        std::shared_ptr<rtc::Track> cameraTrack;
        /// How many of `receiving`, the first ones, are for the sound of screens.
        int screenSoundSlots = 0;
    };

    Media currentMedia() const {
        const std::lock_guard lock{mediaMutex};
        return media;
    }

    /// One stream for the microphone and a fixed set to receive speakers on. Only after the first
    /// welcome, and not once the session is being stopped.
    void startMedia() {
        {
            const std::lock_guard lock{mediaMutex};
            if (stopped || media.pc)
                return;
        }
        const auto weak = weak_from_this();
        Media built;
        auto& pc = built.pc;
        pc = std::make_shared<rtc::PeerConnection>(rtc::Configuration{});
        pc->onStateChange([weak](rtc::PeerConnection::State s) {
            const auto self = weak.lock();
            if (!self)
                return;
            if (s == rtc::PeerConnection::State::Connected)
                self->onMediaConnected();
            else if (s == rtc::PeerConnection::State::Failed)
                self->finish(CloseReason::VoiceFailed,
                             "the voice connection failed; is the server's UDP port reachable?");
        });
        pc->onGatheringStateChange([weak](rtc::PeerConnection::GatheringState s) {
            const auto self = weak.lock();
            if (!self || s != rtc::PeerConnection::GatheringState::Complete)
                return;
            const auto current = self->currentMedia();
            if (current.pc)
                if (const auto offer = current.pc->localDescription()) {
                    json message{{"sdp", std::string(*offer)}};
                    if (current.screenSoundSlots > 0)
                        message["screen_sound_slots"] = current.screenSoundSlots;
                    self->send("media_offer", message);
                }
        });

        rtc::Description::Audio mic{"mic", rtc::Description::Direction::SendOnly};
        mic.addOpusCodec(kOpusPayloadType);
        mic.addSSRC(engine.ssrc(), "openspeak");
        built.microphone = pc->addTrack(mic);
        // The server's reports on what arrived of our voice.
        built.microphone->onMessage(
            [weak](const rtc::binary& packet) {
                if (const auto self = weak.lock())
                    self->engine.receiveFeedback(packet);
            },
            [](const std::string&) {});

        // The server takes the first ones for the sound of screens, if it said it can, so that
        // it takes no place of a voice.
        {
            const std::lock_guard lock{stateMutex};
            built.screenSoundSlots = state.screenSoundSlots;
        }
        for (int i = 0; i < built.screenSoundSlots; ++i) {
            rtc::Description::Audio section{"screenin" + std::to_string(i),
                                            rtc::Description::Direction::RecvOnly};
            section.addOpusCodec(kOpusPayloadType);
            auto track = pc->addTrack(section);
            track->onMessage(
                [weak, i](const rtc::binary& packet) {
                    if (const auto self = weak.lock())
                        self->engine.receiveScreenSound(static_cast<std::size_t>(i), packet);
                },
                [](const std::string&) {});
            built.receiving.push_back(std::move(track));
        }
        for (std::size_t i = 0; i < engine.slots(); ++i) {
            rtc::Description::Audio slot{"slot" + std::to_string(i),
                                         rtc::Description::Direction::RecvOnly};
            slot.addOpusCodec(kOpusPayloadType);
            auto track = pc->addTrack(slot);
            track->onMessage(
                [weak, i](const rtc::binary& packet) {
                    if (const auto self = weak.lock())
                        self->engine.receive(i, packet);
                },
                [](const std::string&) {});
            built.receiving.push_back(std::move(track));
        }
        addScreens(built);
        {
            const std::lock_guard lock{mediaMutex};
            if (stopped) {
                pc->resetCallbacks();
                pc->close();
                return;
            }
            media = built;
        }
        try {
            pc->setLocalDescription(rtc::Description::Type::Offer);
        } catch (const std::exception&) {
            // Closed by stop() in the meantime.
        }
    }

    /// One stream for our screen, one for our webcam, and one for each that we can watch at once.
    void addScreens(Media& built) {
        int maxKbps = 0, views = 1;
        bool withSound = false, cameras = false;
        {
            const std::lock_guard lock{stateMutex};
            maxKbps = state.maxScreenKbps;
            views = state.maxWatched;
            withSound = state.screenSound;
            // The server takes the second video we send for the webcam.
            cameras = state.maxViews > 0;
            if (cameras)
                views = state.maxViews;
        }
        if (!screen || maxKbps <= 0)
            return;
        // After the microphone: the server takes the first audio we send for voice.
        if (sound && withSound) {
            rtc::Description::Audio audio{"screensound", rtc::Description::Direction::SendOnly};
            audio.addOpusCodec(kOpusPayloadType);
            audio.addSSRC(sound->ssrc(), "openspeak");
            built.soundTrack = built.pc->addTrack(audio);
        }
        screen->setMaxKbps(maxKbps);
        const auto add = [this, &built](const char* name, rtc::Description::Direction direction, auto&& receive,
                                        std::uint32_t ssrc = 0) {
            rtc::Description::Video video{name, direction};
            video.addVP9Codec(kVp9PayloadType, "profile-id=0");
            video.addRtxCodec(kVp9RepairPayloadType, kVp9PayloadType, 90000);
            // Servers that cannot forward it leave it out of their answer.
            video.addH264Codec(kH264PayloadType, kH264Format);
            video.addRtxCodec(kH264RepairPayloadType, kH264PayloadType, 90000);
            if (direction == rtc::Description::Direction::SendOnly)
                video.addSSRC(ssrc ? ssrc : screen->ssrc(), "openspeak");
            auto track = built.pc->addTrack(video);
            track->onMessage(std::forward<decltype(receive)>(receive), [](const std::string&) {});
            return track;
        };
        const auto weak = weak_from_this();
        built.screenTrack = add("screen", rtc::Description::Direction::SendOnly, [weak](const rtc::binary& packet) {
            if (const auto self = weak.lock())
                self->screen->receiveFeedback(packet);
        });
        if (cameras) {
            // Also without a camera of our own: the server counts on it being there.
            const auto ssrc = camera ? camera->ssrc() : screen->ssrc() ^ 0x5a5a5a5a;
            if (camera)
                camera->setMaxKbps(std::min(maxKbps, kCameraKbps));
            built.cameraTrack = add("camera", rtc::Description::Direction::SendOnly, [weak](const rtc::binary& packet) {
                if (const auto self = weak.lock(); self && self->camera)
                    self->camera->receiveFeedback(packet);
            }, ssrc);
        }
        for (int i = 0; i < views; ++i) {
            const auto name = i == 0 ? std::string{"view"} : "view" + std::to_string(i);
            built.viewTracks.push_back(add(name.c_str(), rtc::Description::Direction::RecvOnly,
                                           [weak, i](const rtc::binary& packet) {
                                               if (const auto self = weak.lock())
                                                   self->screen->receiveVideo(static_cast<std::size_t>(i), packet);
                                           }));
        }
    }

    static std::function<void(const std::vector<std::byte>&)> sinkOf(std::shared_ptr<rtc::Track> track) {
        return [track = std::move(track)](const std::vector<std::byte>& packet) {
            try {
                if (track->isOpen())
                    track->send(packet.data(), packet.size());
            } catch (const std::exception&) {
                // Closed in the meantime, which is reported separately.
            }
        };
    }

    void onMediaConnected() {
        Media current;
        {
            const std::lock_guard lock{mediaMutex};
            if (stopped)
                return;
            current = media;
        }
        engine.setSink(sinkOf(current.microphone));
        if (current.screenTrack) {
            std::vector<std::function<void(const std::vector<std::byte>&)>> views;
            for (const auto& track : current.viewTracks)
                views.push_back(sinkOf(track));
            screen->setSinks(sinkOf(current.screenTrack), std::move(views));
        }
        if (camera)
            camera->setSinks(current.cameraTrack ? sinkOf(current.cameraTrack) : ScreenEngine::PacketSink{}, {});
        if (sound)
            sound->setSink(current.soundTrack ? sinkOf(current.soundTrack) : ScreenSound::PacketSink{});
        notify([](auto& l) { l.onVoiceConnected(); });
    }

    const Config config;
    AudioEngine& engine;
    ScreenEngine* const screen;
    ScreenSound* const sound;
    ScreenEngine* const camera;

    std::recursive_mutex listenerMutex;  // Listeners may call back into the session.
    SessionListener* listener;
    bool finished = false;
    std::optional<Closed> refusal;
    /// What to trust next time, once the certificate was accepted.
    std::string shownCertificate;
    Identity identity;
    /// For the login; empty on ws://, where there is no certificate.
    std::optional<SeenServer> seen;
    bool challenged = false;  // Only on the thread of the WebSocket.

    std::atomic<std::uint32_t> lastWhisper{0};

    mutable std::mutex stateMutex;
    ServerState state;
    std::mutex pingMutex;
    std::uint32_t lastPing = 0;
    /// When those without answer yet were sent, by id.
    std::map<std::uint32_t, std::chrono::steady_clock::time_point> pings;

    std::shared_ptr<rtc::WebSocket> ws;
    mutable std::mutex mediaMutex;
    Media media;
    bool stopped = false;
};

Session::Session(Config config, AudioEngine& engine, SessionListener& listener, ScreenEngine* screen,
                 ScreenSound* sound, ScreenEngine* camera)
    : impl_{std::make_shared<Impl>(std::move(config), engine, listener, screen, sound, camera)} {
    impl_->start();
}

Session::~Session() { impl_->stop(); }

std::string Session::certificate() const {
    const std::lock_guard lock{impl_->listenerMutex};
    return impl_->shownCertificate;
}

Session::Identity Session::identity() const {
    const std::lock_guard lock{impl_->listenerMutex};
    return impl_->identity;
}

void Session::requestIcons(const std::vector<std::string>& icons) {
    // Servers take messages of at most 64 KB.
    constexpr std::size_t kAtOnce = 200;
    for (std::size_t i = 0; i < icons.size(); i += kAtOnce) {
        const auto begin = icons.begin() + static_cast<std::ptrdiff_t>(i);
        const auto end = begin + static_cast<std::ptrdiff_t>(std::min(kAtOnce, icons.size() - i));
        impl_->send("get_channel_icons", {{"icons", std::vector<std::string>(begin, end)}});
    }
}

void Session::ping() {
    {
        const std::lock_guard lock{impl_->stateMutex};
        if (!impl_->state.ping)
            return;
    }
    std::uint32_t id = 0;
    {
        const std::lock_guard lock{impl_->pingMutex};
        // Lost answers must not pile up.
        while (impl_->pings.size() >= 8)
            impl_->pings.erase(impl_->pings.begin());
        id = ++impl_->lastPing;
        impl_->pings[id] = std::chrono::steady_clock::now();
    }
    impl_->send("ping", {{"id", id}});
}

void Session::join(std::uint32_t channelId, const std::string& password) {
    json data{{"channel_id", channelId}};
    if (!password.empty())
        data["password"] = password;
    impl_->send("join", std::move(data));
}

void Session::setState(bool muted, bool deafened, bool away) {
    impl_->engine.setMuted(muted);
    impl_->engine.setDeafened(deafened);
    impl_->send("set_state", {{"muted", muted}, {"deafened", deafened}, {"away", away}});
}

void Session::setWhisper(const std::set<std::uint32_t>& users,
                         const std::set<std::uint32_t>& channels) {
    // A new id every time: what is on its way to the previous people must not reach others.
    const auto id = ++impl_->lastWhisper;
    impl_->engine.setWhisperTarget(users.empty() && channels.empty() ? 0 : id);
    impl_->send("set_whisper", {{"id", id}, {"session_ids", users}, {"channel_ids", channels}});
}

void Session::setSharing(bool sharing) {
    if (impl_->screen && !sharing)
        impl_->screen->stopSharing();
    if (impl_->sound && !sharing)
        impl_->sound->setSharing(false);
    impl_->send("set_sharing", {{"sharing", sharing}});
}

void Session::setCamera(bool on) {
    if (impl_->camera && !on)
        impl_->camera->stopSharing();
    impl_->send("set_camera", {{"camera", on}});
}

void Session::watch(const std::vector<std::uint32_t>& sessionIds) {
    int most = 1;
    bool sound = false;
    {
        const std::lock_guard lock{impl_->stateMutex};
        most = impl_->state.maxWatched;
        sound = impl_->state.screenSound;
    }
    // Older servers know only one.
    if (most <= 1)
        impl_->send("watch", {{"session_id", sessionIds.empty() ? json{} : json(sessionIds.front())}});
    else if (sound)
        impl_->send("watch", {{"session_ids", sessionIds}, {"sound", true}});
    else
        impl_->send("watch", {{"session_ids", sessionIds}});
}

void Session::writeToChannel(std::uint32_t channelId, const std::string& text) {
    impl_->send("send_channel_message", {{"channel_id", channelId}, {"text", text}});
}

void Session::writeToUser(std::uint32_t sessionId, const std::string& text) {
    impl_->send("send_private_message", {{"session_id", sessionId}, {"text", text}});
}

void Session::offerFile(std::optional<std::uint32_t> channelId, std::optional<std::uint32_t> to,
                        const std::string& name, std::uint64_t size, std::uint32_t token, bool folder) {
    impl_->send("offer_file", {{"channel_id", channelId ? json(*channelId) : json{}},
                               {"session_id", to ? json(*to) : json{}},
                               {"name", name},
                               {"size", size},
                               {"token", token},
                               {"folder", folder}});
}

void Session::acceptFile(std::uint32_t offerId) { impl_->send("accept_file", {{"offer_id", offerId}}); }

void Session::cancelFile(std::uint32_t offerId) { impl_->send("cancel_file", {{"offer_id", offerId}}); }

void Session::sendFileSignal(std::uint32_t offerId, std::uint32_t to, const std::string& signal) {
    // As a string: the server passes it on without looking inside.
    impl_->send("file_signal", {{"offer_id", offerId}, {"session_id", to}, {"signal", signal}});
}

void Session::createChannel(const std::string& name, bool temporary,
                            std::optional<std::uint32_t> parent, const std::string& password) {
    json data{{"name", name}, {"temporary", temporary}, {"parent_id", parent ? json(*parent) : json{}}};
    if (!password.empty())
        data["password"] = password;
    impl_->send("create_channel", std::move(data));
}

void Session::deleteChannel(std::uint32_t channelId) {
    impl_->send("delete_channel", {{"channel_id", channelId}});
}

void Session::moveUser(std::uint32_t sessionId, std::uint32_t channelId) {
    impl_->send("move_user", {{"session_id", sessionId}, {"channel_id", channelId}});
}

void Session::muteUser(std::uint32_t sessionId, bool muted) {
    impl_->send("mute_user", {{"session_id", sessionId}, {"muted", muted}});
}

void Session::kick(std::uint32_t sessionId, const std::string& reason) {
    impl_->send("kick", {{"session_id", sessionId}, {"reason", reason}});
}

void Session::ban(std::uint32_t sessionId, const std::string& reason,
                  std::optional<std::uint32_t> minutes) {
    impl_->send("ban", {{"session_id", sessionId},
                        {"reason", reason},
                        {"minutes", minutes ? json(*minutes) : json{}}});
}

ServerState Session::state() const {
    const std::lock_guard lock{impl_->stateMutex};
    return impl_->state;
}

}  // namespace openspeak

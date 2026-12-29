#include "core/file_transfer.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <rtc/rtc.hpp>
#include <stdexcept>
#include <utility>

#include "core/log.hpp"

namespace openspeak {
namespace {

using nlohmann::json;

/// Small enough for every implementation of data channels.
constexpr std::size_t kChunk = 16 * 1024;
/// Reading stops while this much waits to be sent, and goes on below the lower mark.
constexpr std::size_t kHighWater = 1024 * 1024;
constexpr std::size_t kLowWater = 256 * 1024;
/// Progress is reported this often.
constexpr std::uint64_t kProgressStep = 256 * 1024;
/// What the receiver answers when everything has arrived, and when it has not arrived intact.
const std::string kDone = "done";
const std::string kDamaged = "damaged";
/// Followed by the reason, when one side gives up.
const std::string kFailed = "failed ";
/// Texts of the sender: the list of files first, the checksum at the end.
const std::string kManifest = "manifest ";
/// Before that, all but the end of a list that is too long for one message. Older receivers do not
/// know it and refuse the rest of the list.
const std::string kManifestPart = "manifest-part ";
constexpr std::size_t kManifestPiece = 48 * 1024;
constexpr std::size_t kMaxManifest = 64 * 1024 * 1024;
/// How deep a list goes, and how many objects, arrays and commas it has. Ours goes three deep and
/// has three of them for each file, so there is room for what later versions add.
constexpr int kMaxManifestDepth = 8;
constexpr std::size_t kMaxManifestParts = 8 * FileTransfer::kMaxItems;
const std::string kChecksum = "sha256 ";
/// The kind of data channel of clients that send these. Older ones send the bare file.
const std::string kProtocol = "openspeak-file/2";
/// Of what the other side gives as its reason, which ends up on the screen.
constexpr std::size_t kMaxReason = 200;

/// The reason of the other side: without control characters, and cut after about kMaxReason
/// bytes, between whole characters of UTF-8.
std::string peerText(const std::string& text) {
    std::string result;
    for (const unsigned char c : text) {
        if (result.size() >= kMaxReason && (c & 0xC0) != 0x80)
            break;
        if (c >= 0x20 && c != 0x7F)
            result += static_cast<char>(c);
    }
    return result;
}

/// Whether a text can be a list of files. Looked at before it is taken apart: every bracket and
/// every value then takes many times the memory it has as text, which would be gigabytes for a list
/// that is made for that.
bool looksLikeManifest(const std::string& text) {
    int depth = 0;
    std::size_t parts = 0;
    bool quoted = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\')
                ++i;  // What follows does not end the string.
            else if (c == '"')
                quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '[' || c == '{') {
            ++parts;
            if (++depth > kMaxManifestDepth)
                return false;
        } else if (c == ']' || c == '}') {
            --depth;
        } else if (c == ',') {
            ++parts;
        }
        if (parts > kMaxManifestParts)
            return false;
    }
    return true;
}

/// SHA-256 of everything that is sent, one piece after the other.
class Checksum {
public:
    Checksum() : ctx_{EVP_MD_CTX_new()} {
        if (!ctx_ || EVP_DigestInit_ex(ctx_, EVP_sha256(), nullptr) != 1)
            throw std::runtime_error{"cannot compute checksums"};
    }
    ~Checksum() { EVP_MD_CTX_free(ctx_); }
    Checksum(const Checksum&) = delete;
    Checksum& operator=(const Checksum&) = delete;

    void add(const void* data, std::size_t size) { EVP_DigestUpdate(ctx_, data, size); }

    /// In lowercase hexadecimal. Only once.
    std::string hex() {
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int length = 0;
        EVP_DigestFinal_ex(ctx_, digest.data(), &length);
        static constexpr char kDigits[] = "0123456789abcdef";
        std::string text;
        for (unsigned int i = 0; i < length; ++i) {
            text += kDigits[digest[i] >> 4];
            text += kDigits[digest[i] & 15];
        }
        return text;
    }

private:
    EVP_MD_CTX* ctx_;
};

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.generic_u8string();
    return {text.begin(), text.end()};
}

/// Notes on Windows that the file came from somebody else, as browsers do: then Windows asks before
/// it starts an unknown program, and Office opens documents protected. Disks that cannot keep the
/// note, such as those with FAT, get the file without it.
void markAsReceived([[maybe_unused]] const std::filesystem::path& file) {
#ifdef _WIN32
    auto note = file;
    note += L":Zone.Identifier";
    std::ofstream out{note, std::ios::binary | std::ios::trunc};
    out << "[ZoneTransfer]\r\nZoneId=3\r\n";
#endif
}

const char* nameOf(rtc::Candidate::Type type) {
    switch (type) {
    case rtc::Candidate::Type::Host:
        return "host";
    case rtc::Candidate::Type::ServerReflexive:
        return "public address";
    case rtc::Candidate::Type::PeerReflexive:
        return "address seen by the peer";
    case rtc::Candidate::Type::Relayed:
        return "relay";
    case rtc::Candidate::Type::Unknown:
        break;
    }
    return "unknown";
}

rtc::IceServer toRtc(const IceServer& server) {
    const auto colon = server.address.rfind(':');
    if (colon == std::string::npos)
        throw std::invalid_argument{"no port in " + server.address};
    auto host = server.address.substr(0, colon);
    if (host.size() > 2 && host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);
    const auto port = static_cast<std::uint16_t>(std::stoi(server.address.substr(colon + 1)));
    if (server.username.empty())
        return {host, port};
    return {host, port, server.username, server.credential, rtc::IceServer::RelayType::TurnUdp};
}

}  // namespace

/// Windows takes paths of 260 letters and more only in this form.
static std::filesystem::path longPath(const std::filesystem::path& path) {
#ifdef _WIN32
    const auto& text = path.native();
    if (text.starts_with(LR"(\\)") && !text.starts_with(LR"(\\?\)") && !text.starts_with(LR"(\\.\)"))
        return LR"(\\?\UNC\)" + std::filesystem::path{text}.lexically_normal().make_preferred().native().substr(2);
    if (path.is_absolute() && path.has_root_name() && !text.starts_with(LR"(\\)")) {
        auto clean = path.lexically_normal();
        return LR"(\\?\)" + clean.make_preferred().native();
    }
#endif
    return path;
}

std::vector<FileTransfer::Item> FileTransfer::listFolder(const std::filesystem::path& chosen, std::size_t maxItems) {
    namespace fs = std::filesystem;
    std::vector<Item> items;
    try {
        // Links are left out: they may lead anywhere, also back into the folder.
        const auto folder = longPath(chosen);
        for (fs::recursive_directory_iterator it{folder}, end; it != end; ++it) {
            if (it->is_symlink()) {
                if (it->is_directory())
                    it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file())
                continue;
            if (items.size() == maxItems)
                throw std::runtime_error{"the folder has too many files"};
            items.push_back({utf8(it->path().lexically_relative(folder)), it->path(), it->file_size()});
        }
    } catch (const fs::filesystem_error& e) {
        throw std::runtime_error{std::string{"the folder cannot be read: "} + e.what()};
    }
    std::ranges::sort(items, {}, &Item::path);
    return items;
}

struct FileTransfer::Impl : std::enable_shared_from_this<Impl> {
    Impl(Direction d, Files f, std::uint64_t s, Events e)
        : direction{d}, files{std::move(f)}, size{s}, events{std::move(e)} {}

    void start(const std::vector<IceServer>& ice, bool relayOnly) {
        rtc::Configuration config;
        for (const auto& server : ice)
            config.iceServers.push_back(toRtc(server));
        if (relayOnly)
            config.iceTransportPolicy = rtc::TransportPolicy::Relay;
        pc = std::make_shared<rtc::PeerConnection>(config);

        // Callbacks hold weak references, or the object would keep itself alive.
        const auto weak = weak_from_this();
        pc->onLocalDescription([weak](const rtc::Description& description) {
            if (const auto self = weak.lock())
                self->emitSignal({{"type", description.typeString()}, {"sdp", std::string{description}}});
        });
        pc->onLocalCandidate([weak](const rtc::Candidate& candidate) {
            if (const auto self = weak.lock())
                self->emitSignal({{"candidate", std::string{candidate}}, {"mid", candidate.mid()}});
        });
        pc->onStateChange([weak](rtc::PeerConnection::State state) {
            if (const auto self = weak.lock(); self && state == rtc::PeerConnection::State::Failed)
                self->finish("no connection to the other side");
        });
        if (direction == Direction::Send) {
            rtc::DataChannelInit init;
            init.reliability.unordered = false;
            init.protocol = kProtocol;
            attach(pc->createDataChannel("file", init));
        } else {
            pc->onDataChannel([weak](std::shared_ptr<rtc::DataChannel> channel) {
                if (const auto self = weak.lock())
                    self->attach(std::move(channel));
            });
        }
    }

    void attach(std::shared_ptr<rtc::DataChannel> channel) {
        {
            const std::lock_guard lock{mutex};
            if (dc || finished)
                return;
            dc = channel;
            // A receiver tells by the kind of channel whether a list and a checksum come.
            checked = direction == Direction::Send || channel->protocol() == kProtocol;
            if (!checked)
                written = {files.place ? files.place({}) : std::filesystem::path{}};
        }
        const auto weak = weak_from_this();
        channel->setBufferedAmountLowThreshold(kLowWater);
        channel->onOpen([weak] {
            if (const auto self = weak.lock())
                self->opened();
        });
        channel->onBufferedAmountLow([weak] {
            if (const auto self = weak.lock())
                self->pump();
        });
        channel->onMessage(
            [weak](rtc::binary data) {
                if (const auto self = weak.lock())
                    self->received(data);
            },
            [weak](const std::string& text) {
                if (const auto self = weak.lock())
                    self->text(text);
            });
        channel->onClosed([weak] {
            if (const auto self = weak.lock())
                self->closed();
        });
        // Opening may have happened before the callback was there.
        if (channel->isOpen())
            opened();
    }

    static std::string endpoint(const rtc::Candidate& candidate) {
        return candidate.address().value_or("") + " " + std::to_string(candidate.port().value_or(0));
    }

    /// Learns whether the connection goes through the relay; true when that became known now.
    /// The channel can open before the pair is chosen on this side. And the other side's address
    /// may be known only from its checks at first, before its candidate arrives and tells that
    /// it is a relay. Called with the lock held.
    bool learnPath() {
        using Type = rtc::Candidate::Type;
        rtc::Candidate local, remote;
        if (pathKnown || !pc || !pc->getSelectedCandidatePair(&local, &remote))
            return false;
        auto remoteType = remote.type();
        if (remoteType == Type::PeerReflexive)
            if (const auto signaled = remoteTypes.find(endpoint(remote)); signaled != remoteTypes.end())
                remoteType = signaled->second;
        relayed = local.type() == Type::Relayed || remoteType == Type::Relayed;
        pathKnown = relayed || remoteType != Type::PeerReflexive;
        if (pathKnown)
            log::info(std::string{"file transfer path: "} + (direction == Direction::Send ? "sending" : "receiving") +
                      " from " + nameOf(local.type()) + " to " + nameOf(remoteType));
        return pathKnown;
    }

    void opened() {
        bool through = false;
        {
            const std::lock_guard lock{mutex};
            if (std::exchange(open, true))
                return;
            learnPath();
            through = relayed;
        }
        emit(&Events::connected, through);
        if (direction == Direction::Send) {
            if (!sendManifest()) {
                finish("the list of files could not be sent");
                return;
            }
            pump();
        }
    }

    bool sendManifest() {
        std::string text;
        try {
            json list = json::array();
            for (const auto& item : files.items)
                list.push_back({{"path", item.path}, {"size", item.size}});
            // Only ASCII, so that it can be cut anywhere.
            text = json{{"files", std::move(list)}}.dump(-1, ' ', true);
        } catch (const std::exception&) {
            return false;  // A name that is no text.
        }
        std::size_t at = 0;
        for (; text.size() - at > kManifestPiece; at += kManifestPiece)
            if (!sendText(kManifestPart + text.substr(at, kManifestPiece)))
                return false;
        return sendText(kManifest + text.substr(at));
    }

    /// False if it cannot be sent, which mostly means that the connection ends.
    bool sendText(const std::string& text) {
        std::shared_ptr<rtc::DataChannel> channel;
        {
            const std::lock_guard lock{mutex};
            channel = dc;
        }
        try {
            if (!channel)
                return false;
            channel->send(text);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }

    /// What the other side says in words.
    void text(const std::string& text) {
        if (text.starts_with(kFailed)) {
            finish("the other side stopped: " + peerText(text.substr(kFailed.size())));
            return;
        }
        if (direction == Direction::Send) {
            if (text == kDone)
                finish({});
            else if (text == kDamaged)
                finish("the file arrived damaged");
            return;
        }
        if (text.starts_with(kManifest))
            manifest(text.substr(kManifest.size()));
        else if (text.starts_with(kManifestPart))
            manifestPart(text.substr(kManifestPart.size()));
        else if (text.starts_with(kChecksum))
            verify(text.substr(kChecksum.size()));
    }

    void manifestPart(const std::string& text) {
        {
            const std::lock_guard lock{mutex};
            if (finished || !checked || !written.empty())
                return;
            if (listed.size() + text.size() <= kMaxManifest) {
                listed += text;
                return;
            }
        }
        finish("the list of files is too long");
    }

    /// Where every file goes, before any of them arrives.
    void manifest(const std::string& text) {
        std::string error;
        {
            const std::lock_guard lock{mutex};
            if (finished || !checked || !written.empty())
                return;
            try {
                const auto whole = std::exchange(listed, {}) + text;
                if (!looksLikeManifest(whole))
                    throw std::runtime_error{"it is nested too deeply or too long"};
                const auto message = json::parse(whole);
                const auto& list = message.at("files");
                if (!list.is_array() || list.empty() || list.size() > kMaxItems)
                    throw std::runtime_error{"too many files"};
                std::uint64_t total = 0;
                for (const auto& entry : list) {
                    const std::string path = entry.at("path");
                    const std::uint64_t bytes = entry.at("size");
                    // A lone file has no path, and those of a folder all have one.
                    if (path.empty() != (list.size() == 1 && path.empty()))
                        throw std::runtime_error{"a file without a name"};
                    auto file = files.place ? files.place(path) : std::filesystem::path{};
                    if (file.empty())
                        throw std::runtime_error{"a name that cannot be used: " + path};
                    total += bytes;
                    written.push_back(std::move(file));
                    sizes.push_back(bytes);
                }
                if (total != size)
                    throw std::runtime_error{"the files do not add up to what was announced"};
            } catch (const std::exception& e) {
                // It may quote the other side, whose names can have any length.
                error = "the list of files makes no sense: " + peerText(e.what());
            }
            if (error.empty())
                error = openEmpty();
        }
        if (!error.empty())
            finish(error);
    }

    /// Creates the files that are next and empty, which no data will open. Called with the lock held.
    std::string openEmpty() {
        while (!out.is_open() && current < sizes.size() && sizes[current] == 0) {
            if (!create(written[current]) || !close())
                return "the file cannot be written";
            ++current;
        }
        return {};
    }

    /// The last of it is only written now, which fails if the disk is full.
    bool close() {
        out.close();
        return !out.fail();
    }

    bool create(const std::filesystem::path& wanted) {
        const auto file = longPath(wanted);
        std::error_code ignored;
        if (file.has_parent_path())
            std::filesystem::create_directories(file.parent_path(), ignored);
        out.open(file, std::ios::binary | std::ios::trunc);
        left = current < sizes.size() ? sizes[current] : size;
        if (!out.is_open())
            return false;
        // From the start, so that no moment and no early end leaves a file without it. Not before
        // opening, which would remove it again. It stays when the file gets its final name.
        markAsReceived(file);
        return true;
    }

    void verify(const std::string& expected) {
        bool intact = false;
        {
            const std::lock_guard lock{mutex};
            if (finished || !checked || bytes != size)
                return;
            intact = checksum.hex() == expected;
        }
        sendText(intact ? kDone : kDamaged);
        finish(intact ? std::string{} : std::string{"the file arrived damaged"});
    }

    /// Sends as much as fits into the buffer.
    void pump() {
        // Sending can report a buffer that has run low at once, on this thread, which would
        // come back here while the lock is held. The loop below goes on by itself then.
        thread_local bool pumping = false;
        if (pumping)
            return;
        pumping = true;
        struct Done {
            bool& flag;
            ~Done() { flag = false; }
        } done_{pumping};
        std::string error;
        bool report = false, learned = false;
        std::uint64_t done = 0;
        {
            const std::lock_guard lock{mutex};
            if (finished || !dc || direction != Direction::Send)
                return;
            rtc::binary chunk(kChunk);
            while (bytes < size && dc->bufferedAmount() < kHighWater) {
                // The next file, past those that are empty.
                while (!in.is_open() && current < files.items.size()) {
                    left = files.items[current].size;
                    // Its beginning alone would arrive as if it were the whole file.
                    std::error_code unreadable;
                    const auto now = std::filesystem::file_size(longPath(files.items[current].file), unreadable);
                    if (!unreadable && now != left) {
                        error = "the file has changed since it was offered";
                        break;
                    }
                    if (left > 0) {
                        in.open(longPath(files.items[current].file), std::ios::binary);
                        if (!in.is_open())
                            break;
                    } else {
                        ++current;
                    }
                }
                if (!in.is_open()) {
                    if (error.empty())
                        error = "the file cannot be read any more";
                    break;
                }
                const auto wanted = static_cast<std::streamsize>(std::min<std::uint64_t>(kChunk, left));
                in.read(reinterpret_cast<char*>(chunk.data()), wanted);
                if (in.gcount() != wanted) {
                    error = "the file cannot be read any more";
                    break;
                }
                chunk.resize(static_cast<std::size_t>(wanted));
                checksum.add(chunk.data(), chunk.size());
                try {
                    dc->send(chunk);
                } catch (const std::exception&) {
                    error = "the connection ended";
                    break;
                }
                bytes += static_cast<std::uint64_t>(wanted);
                left -= static_cast<std::uint64_t>(wanted);
                if (left == 0) {
                    in.close();
                    ++current;
                }
                chunk.resize(kChunk);
            }
            if (bytes == size && error.empty() && !std::exchange(summed, true)) {
                try {
                    dc->send(kChecksum + checksum.hex());
                } catch (const std::exception&) {
                    error = "the connection ended";
                }
            }
            done = bytes;
            report = done == size || done >= reported + kProgressStep;
            if (report)
                reported = done;
            learned = report && learnPath() && relayed;
        }
        if (learned)
            emit(&Events::connected, true);
        if (report)
            emit(&Events::progress, done);
        if (!error.empty())
            finish(error);
    }

    void received(const rtc::binary& data) {
        std::string error;
        bool complete = false, report = false, learned = false;
        std::uint64_t done = 0;
        {
            const std::lock_guard lock{mutex};
            if (finished || direction != Direction::Receive)
                return;
            if (bytes + data.size() > size) {
                error = "more arrived than was announced";
            } else if (written.empty()) {
                error = "the list of files did not come first";
            } else {
                checksum.add(data.data(), data.size());
                std::size_t at = 0;
                while (error.empty() && at < data.size()) {
                    if (!out.is_open() && (current >= written.size() || !create(written[current]))) {
                        error = "the file cannot be written";
                        break;
                    }
                    const auto piece = static_cast<std::size_t>(std::min<std::uint64_t>(left, data.size() - at));
                    out.write(reinterpret_cast<const char*>(data.data() + at), static_cast<std::streamsize>(piece));
                    if (!out.good())
                        error = "the file cannot be written";
                    at += piece;
                    left -= piece;
                    if (left == 0) {
                        if (!close() && error.empty())
                            error = "the file cannot be written";
                        ++current;
                        if (error.empty())
                            error = openEmpty();
                    }
                }
                bytes += data.size();
                complete = bytes == size && error.empty();
            }
            done = bytes;
            report = complete || done >= reported + kProgressStep;
            if (report)
                reported = done;
            learned = report && learnPath() && relayed;
            // Newer senders follow with a checksum, which decides.
            if (checked)
                complete = false;
            if (complete && error.empty() && dc) {
                try {
                    dc->send(kDone);
                } catch (const std::exception&) {
                    // Everything is here anyway.
                }
            }
        }
        if (learned)
            emit(&Events::connected, true);
        if (report)
            emit(&Events::progress, done);
        if (!error.empty())
            finish(error);
        else if (complete)
            finish({});
    }

    void closed() {
        // Even if everything was sent, only the receiver knows whether it arrived.
        bool sent = false;
        {
            const std::lock_guard lock{mutex};
            sent = direction == Direction::Send && bytes == size;
        }
        finish(sent ? "the receiver did not confirm that it arrived" : "the connection ended");
    }

    void emitSignal(const json& message) {
        {
            const std::lock_guard lock{mutex};
            if (finished)
                return;
        }
        emit(&Events::signal, message.dump());
    }

    void finish(const std::string& error) {
        std::shared_ptr<rtc::DataChannel> channel;
        {
            const std::lock_guard lock{mutex};
            if (std::exchange(finished, true))
                return;
            if (out.is_open())
                out.close();
            if (in.is_open())
                in.close();
            // Tells the other side why, or it would wait for what never comes. Not to an older
            // sender, which does not know the words.
            if (!error.empty() && checked)
                channel = dc;
        }
        if (channel) {
            try {
                if (channel->isOpen())
                    channel->send(kFailed + error);
                channel->close();
            } catch (const std::exception&) {
                // It ends either way.
            }
        }
        emit(&Events::finished, error);
    }

    void signal(const std::string& text) {
        std::shared_ptr<rtc::PeerConnection> connection;
        {
            const std::lock_guard lock{mutex};
            if (finished)
                return;
            connection = pc;
        }
        try {
            const auto message = json::parse(text);
            if (message.contains("sdp")) {
                rtc::Description description{message.at("sdp").get<std::string>(), message.at("type").get<std::string>()};
                // Only the channel for the files: whoever offers sound or pictures here wants to
                // reach code that no transfer needs.
                if (description.mediaCount() == 1 && description.hasApplication())
                    connection->setRemoteDescription(std::move(description));
            } else if (message.contains("candidate"))
                addCandidate(*connection, {message.at("candidate").get<std::string>(), message.value("mid", std::string{})});
        } catch (const std::exception&) {
            // Nonsense from the other side; ICE fails by itself if nothing useful comes.
        }
    }

    /// Also remembers what kind of address it is, which may tell the path afterwards.
    void addCandidate(rtc::PeerConnection& connection, rtc::Candidate candidate) {
        connection.addRemoteCandidate(candidate);
        bool learned = false;
        if (candidate.resolve(rtc::Candidate::ResolveMode::Simple)) {
            const std::lock_guard lock{mutex};
            remoteTypes[endpoint(candidate)] = candidate.type();
            learned = open && !finished && learnPath() && relayed;
        }
        if (learned)
            emit(&Events::connected, true);
    }

    void stop() {
        std::shared_ptr<rtc::DataChannel> channel;
        std::shared_ptr<rtc::PeerConnection> connection;
        {
            const std::lock_guard lock{mutex};
            finished = true;
            channel = std::move(dc);
            connection = std::move(pc);
            if (out.is_open())
                out.close();
        }
        if (channel)
            channel->close();
        if (connection)
            connection->close();
    }

    /// Calls one of the events, unless the transfer has been destroyed.
    template <typename Member, typename... Args>
    void emit(Member Events::* member, Args&&... args) {
        const std::lock_guard lock{eventsMutex};
        if (const auto& event = events.*member)
            event(std::forward<Args>(args)...);
    }

    /// Takes the events away, waiting for one that is running.
    void silence() {
        const std::lock_guard lock{eventsMutex};
        events = {};
    }

    const Direction direction;
    const Files files;
    const std::uint64_t size;
    /// Whether the other side sends a list and a checksum; only old senders do not.
    bool checked = true;
    Checksum checksum;
    bool summed = false;
    /// The file that is being read or written, and what is left of it.
    std::size_t current = 0;
    std::uint64_t left = 0;
    /// Where the receiver writes, and how much goes into each.
    std::vector<std::filesystem::path> written;
    std::string listed;  ///< The list of files so far, if it comes in parts.
    std::vector<std::uint64_t> sizes;
    std::mutex eventsMutex;
    Events events;
    std::mutex mutex;
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::DataChannel> dc;
    std::ifstream in;
    std::ofstream out;
    std::uint64_t bytes = 0;
    std::uint64_t reported = 0;
    bool open = false;
    bool pathKnown = false;
    bool relayed = false;
    /// Kinds of the addresses the other side announced.
    std::map<std::string, rtc::Candidate::Type> remoteTypes;
    bool finished = false;
};

FileTransfer::FileTransfer(Direction direction, Files files, std::uint64_t size, const std::vector<IceServer>& ice,
                           Events events, bool relayOnly)
    : impl_{std::make_shared<Impl>(direction, std::move(files), size, std::move(events))} {
    impl_->start(ice, relayOnly);
}

FileTransfer::~FileTransfer() {
    impl_->silence();
    impl_->stop();
}

void FileTransfer::signal(const std::string& json) { impl_->signal(json); }

}  // namespace openspeak

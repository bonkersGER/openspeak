// Two transfers on this computer, connected to each other without a server: what one sends must
// arrive at the other as it was, a folder with everything in it, and what does not fit is refused.

#include <doctest/doctest.h>

#include <rtc/rtc.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/file_transfer.hpp"

using namespace openspeak;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

/// A folder of its own that is gone afterwards.
struct TempFolder {
    TempFolder() {
        static int count = 0;
        path = fs::temp_directory_path() /
               ("openspeak-file-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                "-" + std::to_string(++count));
        fs::create_directories(path);
    }
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

void write(const fs::path& file, const std::string& content) {
    fs::create_directories(file.parent_path());
    std::ofstream out{file, std::ios::binary};
    out << content;
}

std::string read(const fs::path& file) {
    std::ifstream in{file, std::ios::binary};
    return {std::istreambuf_iterator<char>{in}, {}};
}

/// Whether Windows knows that the file came from somebody else. Other systems have no such note.
bool marked(const fs::path& file) {
#ifdef _WIN32
    auto note = file;
    note += L":Zone.Identifier";
    return read(note) == "[ZoneTransfer]\r\nZoneId=3\r\n";
#else
    return fs::exists(file);
#endif
}

std::string pattern(std::size_t size, int seed) {
    std::string text(size, '\0');
    for (std::size_t i = 0; i < size; ++i)
        text[i] = static_cast<char>((i * 7919 + seed) >> 3);
    return text;
}

/// Hands what one side signals to the other, on the test's thread, and waits for both to end.
class Pair {
public:
    Pair(FileTransfer::Files sent, std::uint64_t sentSize, FileTransfer::Files received,
         std::uint64_t receivedSize) {
        sender_ = std::make_unique<FileTransfer>(FileTransfer::Direction::Send, std::move(sent), sentSize,
                                                 std::vector<IceServer>{}, events(0));
        receiver_ = std::make_unique<FileTransfer>(FileTransfer::Direction::Receive, std::move(received),
                                                   receivedSize, std::vector<IceServer>{}, events(1));
    }

    /// The errors of sender and receiver, empty for a success; nullopt if it took too long.
    std::optional<std::pair<std::string, std::string>> run() {
        const auto until = std::chrono::steady_clock::now() + 30s;
        std::unique_lock lock{mutex_};
        while (!(ended_[0] && ended_[1])) {
            if (!wake_.wait_until(lock, until, [&] { return !queue_.empty() || (ended_[0] && ended_[1]); }))
                return std::nullopt;
            while (!queue_.empty()) {
                auto [to, json] = std::move(queue_.front());
                queue_.pop_front();
                lock.unlock();
                (to == 0 ? sender_ : receiver_)->signal(json);
                lock.lock();
            }
        }
        return std::pair{*ended_[0], *ended_[1]};
    }

    std::uint64_t received() {
        std::lock_guard lock{mutex_};
        return progress_;
    }

private:
    FileTransfer::Events events(int side) {
        FileTransfer::Events e;
        e.signal = [this, side](const std::string& json) {
            std::lock_guard lock{mutex_};
            queue_.emplace_back(1 - side, json);
            wake_.notify_all();
        };
        e.connected = [](bool) {};
        e.progress = [this, side](std::uint64_t bytes) {
            if (side == 1) {
                std::lock_guard lock{mutex_};
                progress_ = bytes;
            }
        };
        e.finished = [this, side](const std::string& error) {
            std::lock_guard lock{mutex_};
            ended_[side] = error;
            wake_.notify_all();
        };
        return e;
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::pair<int, std::string>> queue_;
    std::optional<std::string> ended_[2];
    std::uint64_t progress_ = 0;
    std::unique_ptr<FileTransfer> sender_, receiver_;
};

/// A path inside a folder, as the transfer writes it, as text.
std::string text(const std::u8string& path) {
    return {path.begin(), path.end()};
}

std::uint64_t total(const std::vector<FileTransfer::Item>& items) {
    std::uint64_t sum = 0;
    for (const auto& item : items)
        sum += item.size;
    return sum;
}

}  // namespace

TEST_CASE("a folder arrives with everything in it, as it was") {
    TempFolder from, to;
    const auto source = from.path / "Urlaub";
    write(source / "liste.txt", "Sonnencreme\n");
    write(source / "Bilder" / "strand.raw", pattern(700 * 1024 + 3, 1));
    write(source / "Bilder" / "Abend" / fs::path{u8"äöü 😀.raw"}, pattern(90 * 1024, 2));
    write(source / "leer.txt", "");

    const auto items = FileTransfer::listFolder(source);
    REQUIRE(items.size() == 4);
    CHECK(items[0].path == text(u8"Bilder/Abend/äöü 😀.raw"));
    CHECK(items[1].path == "Bilder/strand.raw");
    CHECK(items[2].path == "leer.txt");
    CHECK(items[3].path == "liste.txt");
    const auto size = total(items);

    const auto target = to.path / "Urlaub";
    FileTransfer::Files received;
    received.place = [&](const std::string& path) {
        return path.empty() ? fs::path{} : target / fs::path{std::u8string{path.begin(), path.end()}};
    };
    Pair pair{{items, {}}, size, std::move(received), size};
    const auto result = pair.run();
    REQUIRE(result);
    CHECK(result->first == "");
    CHECK(result->second == "");
    CHECK(pair.received() == size);
    for (const auto& item : items) {
        const auto arrived = target / fs::path{std::u8string{item.path.begin(), item.path.end()}};
        CHECK(read(arrived) == read(item.file));
        // Every single one, also in folders below and without content.
        CHECK(marked(arrived));
    }
    CHECK(fs::is_regular_file(target / "leer.txt"));
}

TEST_CASE("a folder with very many files arrives") {
    // The list of them does not fit into one message of the connection.
    TempFolder from, to;
    write(from.path / "one.txt", "x");
    std::vector<FileTransfer::Item> items;
    for (int i = 0; i < 6000; ++i)
        items.push_back({text(u8"Müll/") + std::string(60, 'a') + std::to_string(i), from.path / "one.txt", 1});
    std::size_t placed = 0;
    // All into the same few files, as creating thousands takes long.
    Pair pair{{items, {}}, total(items), {{}, [&](const std::string& path) {
                  CHECK(path == items[placed].path);
                  return to.path / std::to_string(placed++ % 3);
              }}, total(items)};
    const auto result = pair.run();
    REQUIRE(result);
    CHECK(result->first == "");
    CHECK(result->second == "");
    CHECK(placed == items.size());
}

TEST_CASE("a lone file arrives where the receiver wants it") {
    TempFolder from, to;
    write(from.path / "daten.bin", pattern(2 * 1024 * 1024 + 5, 3));
    const std::vector<FileTransfer::Item> items{{"", from.path / "daten.bin", 2 * 1024 * 1024 + 5}};
    FileTransfer::Files received;
    received.place = [&](const std::string& path) { return path.empty() ? to.path / "da.bin" : fs::path{}; };
    Pair pair{{items, {}}, total(items), std::move(received), total(items)};
    const auto result = pair.run();
    REQUIRE(result);
    CHECK(result->first == "");
    CHECK(result->second == "");
    CHECK(read(to.path / "da.bin") == read(from.path / "daten.bin"));
    CHECK(marked(to.path / "da.bin"));
    // Under its final name as well, also in place of a file that was there before.
    write(to.path / "daten.bin", "old");
    fs::rename(to.path / "da.bin", to.path / "daten.bin");
    CHECK(marked(to.path / "daten.bin"));
}

TEST_CASE("paths may be longer than Windows usually takes") {
    TempFolder from, to;
    const std::string part(60, 'x');
    const auto deep = part + "/" + part + "/" + part + "/" + part + "/" + part;
    auto root = from.path;
#ifdef _WIN32
    root = LR"(\\?\)" + fs::path{root}.make_preferred().native();
#endif
    write(root / fs::path{deep}.make_preferred() / "x.txt", "far down");
    const auto items = FileTransfer::listFolder(from.path);
    REQUIRE(items.size() == 1);
    CHECK(items[0].path == deep + "/x.txt");
    FileTransfer::Files received;
    received.place = [&](const std::string& path) { return to.path / fs::path{path}; };
    Pair pair{{items, {}}, total(items), std::move(received), total(items)};
    const auto result = pair.run();
    REQUIRE(result);
    CHECK(result->first == "");
    CHECK(result->second == "");
    CHECK(FileTransfer::listFolder(to.path).size() == 1);
}

TEST_CASE("what does not fit the offer is refused") {
    TempFolder from, to;
    write(from.path / "a" / "x.txt", "xx");
    write(from.path / "a" / "y.txt", "yyy");
    const auto items = FileTransfer::listFolder(from.path / "a");

    SUBCASE("a file the receiver does not want") {
        FileTransfer::Files received;
        received.place = [&](const std::string& path) {
            return path == "y.txt" ? fs::path{} : to.path / fs::path{path};
        };
        Pair pair{{items, {}}, total(items), std::move(received), total(items)};
        const auto result = pair.run();
        REQUIRE(result);
        CHECK(result->first != "");
        CHECK(result->second != "");
        CHECK(!fs::exists(to.path / "y.txt"));
    }
    SUBCASE("more than was offered") {
        FileTransfer::Files received;
        received.place = [&](const std::string& path) { return to.path / fs::path{path}; };
        Pair pair{{items, {}}, total(items), std::move(received), total(items) - 1};
        const auto result = pair.run();
        REQUIRE(result);
        CHECK(result->first != "");
        CHECK(result->second != "");
    }
    SUBCASE("a folder where a file was offered") {
        FileTransfer::Files received;
        received.place = [&](const std::string& path) { return path.empty() ? to.path / "one" : fs::path{}; };
        Pair pair{{items, {}}, total(items), std::move(received), total(items)};
        const auto result = pair.run();
        REQUIRE(result);
        CHECK(result->first != "");
        CHECK(result->second != "");
    }
}

TEST_CASE("a file that has changed since it was offered is not sent") {
    TempFolder from, to;
    write(from.path / "a.log", "123456");
    // Its beginning alone would look like the whole file.
    for (const std::uint64_t offered : {5u, 7u}) {
        const std::vector<FileTransfer::Item> items{{"", from.path / "a.log", offered}};
        FileTransfer::Files received;
        received.place = [&](const std::string&) { return to.path / "a.log"; };
        Pair pair{{items, {}}, offered, std::move(received), offered};
        const auto result = pair.run();
        REQUIRE(result);
        CHECK(result->first == "the file has changed since it was offered");
        CHECK(result->second != "");
    }
}

TEST_CASE("an offer with more than the channel for files gets no answer") {
    const auto answered = [](bool sound) {
        std::mutex mutex;
        std::condition_variable wake;
        bool answer = false;
        FileTransfer::Events events;
        events.signal = [&](const std::string& text) {
            if (nlohmann::json::parse(text).contains("sdp")) {
                const std::lock_guard lock{mutex};
                answer = true;
                wake.notify_all();
            }
        };
        events.connected = [](bool) {};
        events.progress = [](std::uint64_t) {};
        events.finished = [](const std::string&) {};
        FileTransfer::Files files;
        files.place = [](const std::string&) { return fs::path{}; };
        FileTransfer receiver{FileTransfer::Direction::Receive, std::move(files), 5, {}, std::move(events)};
        auto other = std::make_shared<rtc::PeerConnection>();
        other->onLocalDescription([&](const rtc::Description& d) {
            receiver.signal(nlohmann::json{{"sdp", std::string{d}}, {"type", d.typeString()}}.dump());
        });
        std::shared_ptr<rtc::Track> track;
        if (sound) {
            rtc::Description::Audio audio{"audio", rtc::Description::Direction::SendOnly};
            audio.addOpusCodec(111);
            track = other->addTrack(audio);
        }
        const auto channel = other->createDataChannel("file");
        {
            std::unique_lock lock{mutex};
            wake.wait_for(lock, sound ? 1s : 10s, [&] { return answer; });
        }
        other->close();
        const std::lock_guard lock{mutex};
        return answer;
    };
    CHECK(answered(false));
    CHECK_FALSE(answered(true));
}

namespace {

/// What a receiver of 5 bytes says to another program than ours, which sends these messages.
std::string refusal(const std::vector<std::string>& messages) {
    std::mutex mutex;
    std::condition_variable wake;
    std::string ended;
    FileTransfer::Events events;
    auto other = std::make_shared<rtc::PeerConnection>();
    events.signal = [&](const std::string& text) {
        const auto message = nlohmann::json::parse(text);
        if (message.contains("sdp"))
            other->setRemoteDescription({message["sdp"].get<std::string>(), message["type"].get<std::string>()});
        else
            other->addRemoteCandidate({message["candidate"].get<std::string>(), message["mid"].get<std::string>()});
    };
    events.connected = [](bool) {};
    events.progress = [](std::uint64_t) {};
    events.finished = [&](const std::string& error) {
        const std::lock_guard lock{mutex};
        ended = error;
        wake.notify_all();
    };
    FileTransfer::Files files;
    files.place = [](const std::string&) { return fs::path{}; };
    FileTransfer receiver{FileTransfer::Direction::Receive, std::move(files), 5, {}, std::move(events)};
    other->onLocalDescription([&](const rtc::Description& d) {
        receiver.signal(nlohmann::json{{"sdp", std::string{d}}, {"type", d.typeString()}}.dump());
    });
    other->onLocalCandidate([&](const rtc::Candidate& c) {
        receiver.signal(nlohmann::json{{"candidate", std::string{c}}, {"mid", c.mid()}}.dump());
    });
    rtc::DataChannelInit init;
    init.protocol = "openspeak-file/2";
    const auto channel = other->createDataChannel("file", init);
    channel->onOpen([&] {
        for (const auto& message : messages)
            channel->send(message);
    });
    {
        std::unique_lock lock{mutex};
        CHECK(wake.wait_for(lock, 30s, [&] { return !ended.empty(); }));
    }
    other->close();
    const std::lock_guard lock{mutex};
    return ended;
}

}  // namespace

TEST_CASE("a list of files nested very deeply is refused") {
    std::vector<std::string> messages{"manifest-part {\"files\":"};
    for (int i = 0; i < 10; ++i)
        messages.push_back("manifest-part " + std::string(100'000, '['));
    for (int i = 0; i < 10; ++i)
        messages.push_back("manifest-part " + std::string(100'000, ']'));
    messages.push_back("manifest }");
    CHECK(refusal(messages).find("nested too deeply") != std::string::npos);
}

TEST_CASE("a list of files with far more in it than files is refused") {
    std::string many;
    for (int i = 0; i < 33'000; ++i)
        many += "[],";
    // Brackets and commas in names do not count.
    std::vector<std::string> messages{"manifest-part {\"files\":[{\"path\":\"\\\"" + std::string(1000, '[') +
                                      "\",\"size\":5}],\"more\":["};
    SUBCASE("a few are for later versions") {
        messages.push_back("manifest " + many + "0]}");
        CHECK(refusal(messages).find("a name that cannot be used") != std::string::npos);
    }
    SUBCASE("a million") {
        for (int i = 0; i < 30; ++i)
            messages.push_back("manifest-part " + many);
        messages.push_back("manifest 0]}");
        CHECK(refusal(messages).find("too long") != std::string::npos);
    }
}

TEST_CASE("a refused name is not repeated in full") {
    const auto answer = refusal({"manifest {\"files\":[{\"path\":\"" + std::string(100'000, 'a') + "\",\"size\":5}]}"});
    CHECK(answer.find("a name that cannot be used: aaa") != std::string::npos);
    CHECK(answer.size() < 300);
}

TEST_CASE("a folder that is too big to list is refused") {
    TempFolder from;
    for (int i = 0; i < 4; ++i)
        write(from.path / ("f" + std::to_string(i)), "x");
    CHECK(FileTransfer::listFolder(from.path, 4).size() == 4);
    CHECK_THROWS_AS(FileTransfer::listFolder(from.path, 3), std::runtime_error);
    CHECK_THROWS_AS(FileTransfer::listFolder(from.path / "missing"), std::runtime_error);
}

// A session against a server that misbehaves: it answers out of order, sends nonsense, or the
// connection ends while it is being set up. None of it may crash the client.

#include <doctest/doctest.h>
#include <rtc/rtc.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/audio_engine.hpp"
#include "core/session.hpp"

using namespace openspeak;
using namespace std::chrono_literals;

namespace {

/// Challenges every client, and answers with what `script` sends once the client says hello.
class FakeServer {
public:
    using Script = std::function<void(rtc::WebSocket&)>;

    explicit FakeServer(Script script, bool encrypted = false) : script_{std::move(script)}, encrypted_{encrypted} {
        rtc::WebSocketServer::Configuration config;
        config.port = 0;
        config.bindAddress = "127.0.0.1";
        config.enableTls = encrypted;  // With a certificate made for this server.
        server_ = std::make_unique<rtc::WebSocketServer>(config);
        server_->onClient([this](std::shared_ptr<rtc::WebSocket> client) {
            std::weak_ptr<rtc::WebSocket> weak = client;
            client->onOpen([this, weak] {
                if (const auto socket = weak.lock())
                    for (const auto& challenge : challenges)
                        socket->send(challenge);
            });
            client->onMessage([](const rtc::binary&) {},
                              [this, weak](const std::string& text) {
                                  const auto socket = weak.lock();
                                  if (socket && text.find("\"hello\"") != std::string::npos) {
                                      {
                                          const std::lock_guard lock{mutex_};
                                          hellos_.push_back(text);
                                      }
                                      script_(*socket);
                                  }
                              });
            const std::lock_guard lock{mutex_};
            clients_.push_back(std::move(client));
        });
    }
    ~FakeServer() {
        server_->stop();
        const std::lock_guard lock{mutex_};
        for (const auto& client : clients_)
            client->resetCallbacks();
    }

    /// What to send at the beginning. To be set before anybody connects.
    std::vector<std::string> challenges{R"({"v":2,"type":"challenge","data":{"nonce":"n","server_id":"s"}})"};
    std::vector<std::string> hellos() {
        const std::lock_guard lock{mutex_};
        return hellos_;
    }

    std::string url() const {
        return (encrypted_ ? "wss://127.0.0.1:" : "ws://127.0.0.1:") + std::to_string(server_->port()) + "/ws";
    }

private:
    Script script_;
    bool encrypted_;
    std::unique_ptr<rtc::WebSocketServer> server_;
    std::mutex mutex_;
    std::vector<std::shared_ptr<rtc::WebSocket>> clients_;
    std::vector<std::string> hellos_;
};

void say(rtc::WebSocket& socket, const std::string& type, const std::string& data) {
    socket.send(R"({"v":2,"type":")" + type + R"(","data":)" + data + "}");
}

const std::string kWelcome =
    R"({"session_id":1,"server_name":"Test","channels":[{"id":1,"name":"Lobby"}],"users":[]})";

struct Recorder : SessionListener {
    void onWelcome(const ServerState&) override { record([&] { ++welcomes; }); }
    void onError(const std::string& code, const std::string&) override {
        record([&] { errors.push_back(code); });
    }
    void onClosed(const Closed& c) override { record([&] { closed = c; }); }

    template <typename Change>
    void record(Change change) {
        {
            const std::lock_guard lock{mutex};
            change();
        }
        changed.notify_all();
    }
    template <typename Condition>
    bool waitFor(Condition condition) {
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, 10s, condition);
    }

    std::mutex mutex;
    std::condition_variable changed;
    int welcomes = 0;
    std::vector<std::string> errors;
    std::optional<Closed> closed;
};

AudioEngine::Config quiet() {
    AudioEngine::Config config;
    config.processing = {false, false, false};
    return config;
}

Session::Config to(const FakeServer& server) { return {server.url(), "tester", "", false, {}}; }

}  // namespace

TEST_CASE("an answer for voice before the welcome is reported, not a crash") {
    FakeServer server{[](rtc::WebSocket& socket) {
        say(socket, "media_answer", R"({"sdp":"v=0"})");
        say(socket, "welcome", kWelcome);
    }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    CHECK(recorder.waitFor([&] { return recorder.welcomes == 1; }));
    CHECK(recorder.errors.size() == 1);
}

TEST_CASE("nonsense from the server is reported, and the session goes on") {
    FakeServer server{[](rtc::WebSocket& socket) {
        socket.send("this is not JSON");
        socket.send(R"({"v":2})");
        say(socket, "welcome", "{}");
        say(socket, "welcome", kWelcome);
        say(socket, "user_joined", R"({"user":5})");
        say(socket, "user_left", R"({"session_id":"Anna"})");
        say(socket, "channel_removed", "[]");
        say(socket, "channel_icon", R"({"icon":"x"})");
        say(socket, "something_new", "{}");
        say(socket, "welcome", kWelcome);
    }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    // A second welcome is ignored for the voice connection, but the state is the server's.
    CHECK(recorder.waitFor([&] { return recorder.welcomes == 2 && recorder.errors.size() == 7; }));
    CHECK(!recorder.closed);
}

TEST_CASE("without encryption only to this computer") {
    AudioEngine engine{quiet()};
    Recorder recorder;
    for (const auto* url : {"ws://example.org/ws", "ws://127.0.0.1:80@example.org/ws", "ws://localhost.example.org/ws",
                            "ws://localhost:x/ws", "ws://127.0.0.1\\@example.org/", "http://127.0.0.1/ws", "WS://example.org/ws",
                            "wss://localhost@example.org/ws", "wss://", "example.org"}) {
        CAPTURE(url);
        CHECK_THROWS_AS((Session{{url, "tester", "", false, {}}, engine, recorder}), std::invalid_argument);
    }
    for (const auto* url : {"ws://127.0.0.1:1/ws", "ws://localhost:1/ws", "ws://[::1]:1/ws", "wss://127.0.0.1:1/ws"}) {
        CAPTURE(url);
        CHECK_NOTHROW((Session{{url, "tester", "", false, {}}, engine, recorder}));
    }
}

TEST_CASE("a refusal before the welcome is the reason the connection ends") {
    FakeServer server{[](rtc::WebSocket& socket) {
        say(socket, "error", R"({"code":"banned","message":"go away"})");
        socket.close();
    }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
    CHECK(recorder.closed->reason == CloseReason::Refused);
    CHECK(recorder.closed->code == "banned");
}

TEST_CASE("another protocol version ends the session") {
    FakeServer server{[](rtc::WebSocket& socket) { socket.send(R"({"v":3,"type":"welcome","data":{}})"); }};
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
    CHECK(recorder.closed->reason == CloseReason::ProtocolMismatch);
}

TEST_CASE("more channels than any server has end the session") {
    const auto welcome = [](std::size_t channels) {
        std::string list;
        for (std::size_t id = 1; id <= channels; ++id)
            list += (id > 1 ? "," : "") + (R"({"id":)" + std::to_string(id)) + R"(,"name":"x"})";
        return R"({"session_id":1,"server_name":"Test","channels":[)" + list + R"(],"users":[]})";
    };
    const auto closing = [](FakeServer::Script script, int welcomes) {
        FakeServer server{std::move(script)};
        AudioEngine engine{quiet()};
        Recorder recorder;
        Session session{to(server), engine, recorder};
        REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
        CHECK(recorder.welcomes == welcomes);
        CHECK(recorder.closed->reason == CloseReason::Refused);
        CHECK(recorder.closed->code == "too_much");
    };
    closing([&](rtc::WebSocket& socket) { say(socket, "welcome", welcome(ServerState::kMaxChannels + 1)); }, 0);
    // As many as allowed are fine, until another one comes.
    closing(
        [&](rtc::WebSocket& socket) {
            say(socket, "welcome", welcome(ServerState::kMaxChannels));
            say(socket, "channel_changed", R"({"channel":{"id":1,"name":"y"}})");
            say(socket, "channel_created", R"({"channel":{"id":70000,"name":"z"}})");
        },
        1);
}

TEST_CASE("ending a session while it sets up its voice connection") {
    FakeServer server{[](rtc::WebSocket& socket) { say(socket, "welcome", kWelcome); }};
    AudioEngine engine{quiet()};
    // At every moment of the setup a little later, to meet it at different points.
    for (int round = 0; round < 30; ++round) {
        Recorder recorder;
        {
            Session session{to(server), engine, recorder};
            std::this_thread::sleep_for(std::chrono::microseconds{round * 300});
        }
    }
    // What counts is that nothing broke down on the way.
    CHECK(true);
}

TEST_CASE("the login says which server it is for") {
    // Asks twice: only the first gets an answer, as every login is worth something elsewhere.
    const std::string bound = R"({"v":2,"type":"challenge","data":{"nonce":"n","server_id":"s","bound":true}})";
    for (const bool encrypted : {true, false}) {
        FakeServer server{[](rtc::WebSocket& socket) { say(socket, "welcome", kWelcome); }, encrypted};
        server.challenges = {bound, bound};
        AudioEngine engine{quiet()};
        auto config = to(server);
        config.profile = Profile::create("tester");
        if (encrypted) {
            Recorder recorder;
            Session session{config, engine, recorder};
            REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
            config.trustedKey = recorder.closed->fingerprint;
        }
        Recorder recorder;
        Session session{config, engine, recorder};
        REQUIRE(recorder.waitFor([&] { return recorder.welcomes >= 1; }));
        std::this_thread::sleep_for(200ms);
        const auto hellos = server.hellos();
        REQUIRE(hellos.size() == 1);
        // Nobody vouches for a name, so only the key counts. Without encryption there is none.
        const auto expected = signLogin(*config.profile, "n", "s",
                                        encrypted ? std::optional{SeenServer{config.trustedKey, ""}} : std::nullopt);
        CHECK(hellos[0].find(expected.signature) != std::string::npos);
        CHECK((hellos[0].find("\"key\":\"" + config.trustedKey + "\"") != std::string::npos) == encrypted);
    }
}

TEST_CASE("a server does not get a login meant for another one") {
    std::atomic<int> logins = 0;
    // Its id is "s".
    FakeServer server{[&](rtc::WebSocket& socket) {
                          ++logins;
                          say(socket, "welcome", kWelcome);
                      },
                      true};
    AudioEngine engine{quiet()};
    auto config = to(server);
    config.profile = Profile::create("tester");
    const auto closing = [&] {
        Recorder recorder;
        Session session{config, engine, recorder};
        REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
        return *recorder.closed;
    };
    const auto key = closing().fingerprint;
    REQUIRE(key.size() == 43);
    config.trustedKey = key;

    // Known from elsewhere with another key: it may only pass on what the real one asked.
    config.knownServers["s"] = {"wss://voice.example.org:9870/ws", std::string(43, 'A')};
    const auto refused = closing();
    CHECK(refused.reason == CloseReason::Untrusted);
    CHECK(refused.code == "server_elsewhere");
    CHECK(refused.serverId == "s");
    CHECK(logins == 0);

    const auto welcomed = [&] {
        Recorder recorder;
        Session session{config, engine, recorder};
        const bool in = recorder.waitFor([&] { return recorder.welcomes == 1 || recorder.closed; }) &&
                        recorder.welcomes == 1;
        CHECK(session.identity().id == "s");
        CHECK(session.identity().key == key);
        return in;
    };
    // Its key vouches for a new address, its address for a new key, and others do not matter.
    config.knownServers["s"] = {"wss://voice.example.org:9870/ws", key};
    CHECK(welcomed());
    config.knownServers["s"] = {server.url(), std::string(43, 'A')};
    CHECK(welcomed());
    config.knownServers = {{"another", {"wss://voice.example.org:9870/ws"}}};
    CHECK(welcomed());
    CHECK(logins == 3);
}

TEST_CASE("a welcome only counts after the challenge") {
    FakeServer server{[](rtc::WebSocket& socket) { say(socket, "welcome", kWelcome); }};
    server.challenges.insert(server.challenges.begin(), R"({"v":2,"type":"welcome","data":)" + kWelcome + "}");
    AudioEngine engine{quiet()};
    Recorder recorder;
    Session session{to(server), engine, recorder};
    CHECK(recorder.waitFor([&] { return recorder.welcomes == 1 && recorder.errors.size() == 1; }));
}

TEST_CASE("a server is not remembered by an id that was refused") {
    FakeServer server{[](rtc::WebSocket&) {}, true};
    // Around the challenge, so that one of them would count if its place did not matter.
    const auto welcome = R"({"v":2,"type":"welcome","data":)" + kWelcome + "}";
    server.challenges.insert(server.challenges.begin(), welcome);
    server.challenges.push_back(welcome);
    AudioEngine engine{quiet()};
    auto config = to(server);
    config.profile = Profile::create("tester");
    {
        Recorder recorder;
        Session session{config, engine, recorder};
        REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
        config.trustedKey = recorder.closed->fingerprint;
    }
    config.knownServers["s"] = {"wss://voice.example.org:9870/ws", std::string(43, 'A')};
    Recorder recorder;
    Session session{config, engine, recorder};
    REQUIRE(recorder.waitFor([&] { return recorder.closed.has_value(); }));
    CHECK(recorder.closed->code == "server_elsewhere");
    // The last welcome is on its way, or already here.
    std::this_thread::sleep_for(200ms);
    CHECK(recorder.welcomes == 0);
    CHECK(session.identity().id.empty());
    CHECK(session.state().ownSessionId == 0);
    CHECK(server.hellos().empty());
}

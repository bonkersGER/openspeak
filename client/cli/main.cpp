#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "core/audio_device.hpp"
#include "core/audio_engine.hpp"
#include "core/key_watcher.hpp"
#include "core/session.hpp"

using namespace openspeak;

namespace {

constexpr const char* kUsage = R"(OpenSpeak command line client

  openspeak-cli <url> --name <nickname> [options]
  openspeak-cli --list-devices

  <url>                  wss://host:9870/ws; ws:// only to this computer
  --password <text>      server password (or set OPENSPEAK_PASSWORD)
  --account              --name is an account, and the password belongs to it
  --trust <key>          the key of the certificate the server made for itself,
                         as its log and web interface show it
  --mode <m>             vad (default), ptt or open
  --threshold <dB>       voice activation level, default -45
  --ptt-key <key>        A-Z, 0-9, F1-F24, mouse4 or mouse5; default F8 (Windows)
  --whisper-key <key>    whisper while held, see /whisper (Windows)
  --mic <n>, --out <n>   device numbers from --list-devices
  --frame <10|20>        Opus frame duration in ms, default 20
  --bitrate <bit/s>      default 32000
  --dtx                  send almost nothing during silence
  --slots <n>            speakers heard at once, 1-16, default 12
  --no-echo, --no-noise, --no-gain
                         turn off echo cancellation, noise suppression or
                         automatic volume
)";

constexpr const char* kCommands = R"(  <text>                 write to everyone in the channel
  /msg <user id> <text>  write to one person
  /whisper <id>...       choose who hears you while whispering: user ids, or channel
                         ids with a leading #; nobody without ids
  /w                     start or stop whispering to them
  /channels              channels and who is in them
  /join <id> [password]  switch to a channel
  /mute, /deafen         toggle microphone or all sound
  /create <name>         new channel that disappears when it is empty
  /sub <channel id> <name>   the same inside of another channel
  /delete <channel id>   delete a channel and its subchannels
  /move <user id> <channel id>
  /kick <user id> [reason]
  /ban <user id> <minutes> [reason]   0 minutes: forever
  /talk                  toggle transmitting in ptt mode
  /vol <user id> <%>     volume of one user
  /echo, /noise, /gain   toggle echo cancellation, noise suppression, auto volume
  /mic <n>, /out <n>     switch devices (see /devices)
  /devices, /stats, /help, /quit)";

/// Names come from other people; do not let them control the terminal.
std::string printable(const std::string& text) {
    std::string kept;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto at = [&](std::size_t n) { return i + n < text.size() ? static_cast<unsigned char>(text[i + n]) : 0; };
        const auto c = at(0);
        if (c < 0x20 || c == 0x7f)
            continue;
        // More controls, U+0080 to U+009F, and marks that turn the direction of the text:
        // U+061C, U+200E, U+200F, U+202A to U+202E and U+2066 to U+2069.
        if ((c == 0xc2 && at(1) >= 0x80 && at(1) < 0xa0) || (c == 0xd8 && at(1) == 0x9c)) {
            i += 1;
            continue;
        }
        if (c == 0xe2 && ((at(1) == 0x80 && (at(2) == 0x8e || at(2) == 0x8f || (at(2) >= 0xaa && at(2) <= 0xae))) ||
                          (at(1) == 0x81 && at(2) >= 0xa6 && at(2) <= 0xa9))) {
            i += 2;
            continue;
        }
        kept += text[i];
    }
    return kept;
}

#ifdef _WIN32
std::string utf8(std::wstring_view text) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}
#endif

/// A line as UTF-8. The console of Windows has other letters in the usual way of reading.
bool readLine(std::string& line) {
#ifdef _WIN32
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (DWORD mode = 0; GetConsoleMode(input, &mode)) {
        std::wstring text;
        wchar_t part[512];
        DWORD count = 0;
        while (text.empty() || text.back() != L'\n') {
            if (!ReadConsoleW(input, part, static_cast<DWORD>(std::size(part)), &count, nullptr) || count == 0)
                return false;
            text.append(part, count);
        }
        while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r'))
            text.pop_back();
        if (text.starts_with(L'\x1a'))  // Ctrl+Z ends the input.
            return false;
        line = utf8(text);
        return true;
    }
#endif
    return static_cast<bool>(std::getline(std::cin, line));
}

std::mutex outputMutex;
void say(const std::string& line) {
    const std::lock_guard lock{outputMutex};
    std::cout << line << std::endl;
}

template <typename T>
T number(const std::string& text) {
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument("not a valid number: \"" + text + "\"");
    return value;
}

struct Options {
    std::string url;
    std::string name;
    std::string password;
    bool account = false;
    std::string trust;
    VoiceGate::Settings gate;
    std::string pttKey = "F8";
    std::string whisperKey;
    std::optional<std::size_t> mic, out;
    AudioEngine::Config audio;
    bool listDevices = false;
};

TransmitMode parseMode(const std::string& mode) {
    if (mode == "vad") return TransmitMode::VoiceActivation;
    if (mode == "ptt") return TransmitMode::PushToTalk;
    if (mode == "open") return TransmitMode::Continuous;
    throw std::invalid_argument("unknown mode: " + mode);
}

Options parse(int argc, char** argv) {
    Options o;
    if (const char* password = std::getenv("OPENSPEAK_PASSWORD"))
        o.password = password;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&]() -> std::string {
            if (++i >= argc)
                throw std::invalid_argument(arg + " needs a value");
            return argv[i];
        };
        if (arg == "--name") o.name = value();
        else if (arg == "--password") o.password = value();
        else if (arg == "--account") o.account = true;
        else if (arg == "--trust") o.trust = value();
        else if (arg == "--mode") o.gate.mode = parseMode(value());
        else if (arg == "--threshold") o.gate.thresholdDb = number<float>(value());
        else if (arg == "--ptt-key") o.pttKey = value();
        else if (arg == "--whisper-key") o.whisperKey = value();
        else if (arg == "--mic") o.mic = number<std::size_t>(value());
        else if (arg == "--out") o.out = number<std::size_t>(value());
        else if (arg == "--frame") o.audio.frameMs = number<int>(value());
        else if (arg == "--bitrate") o.audio.bitrate = number<int>(value());
        else if (arg == "--dtx") o.audio.dtx = true;
        else if (arg == "--slots") o.audio.slots = std::clamp<std::size_t>(number<std::size_t>(value()), 1, AudioEngine::kMaxSlots);
        else if (arg == "--no-echo") o.audio.processing.echoCancellation = false;
        else if (arg == "--no-noise") o.audio.processing.noiseSuppression = false;
        else if (arg == "--no-gain") o.audio.processing.automaticGain = false;
        else if (arg == "--list-devices") o.listDevices = true;
        else if (!arg.starts_with("-") && o.url.empty()) o.url = arg;
        else throw std::invalid_argument("unknown argument: " + arg);
    }
    if (!o.listDevices && (o.url.empty() || o.name.empty()))
        throw std::invalid_argument("a server address and --name are required");
    return o;
}

class Printer : public SessionListener {
public:
    void onWelcome(const ServerState& s) override {
        say("Connected to " + printable(s.serverName) + ". Type /help for commands.");
        describe(s);
        for (const auto& [id, user] : s.users)
            labels_[id] = label(user);
    }
    void onVoiceConnected() override { say("Voice is ready."); }
    void onUserJoined(const User& u) override {
        labels_[u.sessionId] = label(u);
        say("+ " + label(u) + " connected");
    }
    void onUserLeft(const User& u) override {
        labels_.erase(u.sessionId);
        say("- " + label(u) + " left");
    }
    void onUserChanged(const User& u) override {
        say("* " + label(u) + " is in channel " + std::to_string(u.channelId) +
            (u.deafened ? ", deafened" : u.muted ? ", muted" : ""));
    }
    void onMessage(const TextMessage& m) override {
        auto text = m.text;
        std::replace(text.begin(), text.end(), '\n', ' ');
        say(labels_[m.from] + (m.to ? " to " + labels_[*m.to] : "") + ": " + printable(text));
    }
    void onError(const std::string&, const std::string& m) override { say("! " + printable(m)); }
    void onClosed(const Closed& closed) override {
        say("Disconnected: " + printable(closed.message));
        if (closed.code == "unknown_certificate" && !closed.fingerprint.empty())
            say("If the server shows this key, add --trust " + printable(closed.fingerprint));
        // The main thread is blocked reading the console and cannot be woken portably.
        std::_Exit(1);
    }

    static std::string label(const User& u) {
        return printable(u.nickname) + " [" + std::to_string(u.sessionId) + "]";
    }
    static void describe(const ServerState& s, std::optional<std::uint32_t> parent = std::nullopt,
                         const std::string& indent = "  ") {
        for (const auto id : s.channelsIn(parent)) {
            say(indent + std::to_string(id) + "  " + printable(s.channels.at(id).name));
            for (const auto& [_, user] : s.users)
                if (user.channelId == id)
                    say(indent + "     " + label(user) + (user.sessionId == s.ownSessionId ? " (you)" : "") +
                        (user.deafened ? " deafened" : user.muted ? " muted" : ""));
            describe(s, id, indent + "   ");
        }
    }

private:
    std::map<std::uint32_t, std::string> labels_;
};

void listDevices(AudioDevices& devices) {
    const auto print = [](const char* title, const std::vector<DeviceInfo>& list) {
        say(title);
        for (std::size_t i = 0; i < list.size(); ++i)
            say("  " + std::to_string(i) + "  " + list[i].name + (list[i].isDefault ? " (default)" : ""));
    };
    print("Microphones:", devices.microphones());
    print("Speakers:", devices.speakers());
}

/// Being able to listen without a microphone beats not connecting at all.
void openDevices(AudioDevices& devices, const Options& options) {
    try {
        devices.useSpeaker(options.out);
    } catch (const std::runtime_error& e) {
        say(std::string{"! "} + e.what());
    }
    try {
        devices.useMicrophone(options.mic);
    } catch (const std::runtime_error& e) {
        say(std::string{"! "} + e.what());
    }
}

void printStats(const AudioEngine& engine) {
    say(engine.transmitting() ? "Transmitting" : "Not transmitting");
    for (const auto& s : engine.speakers())
        say("  user " + std::to_string(s.sessionId) + (s.whispering ? " (whispers to you)" : "") + ": received " +
            std::to_string(s.stats.received) + ", lost " + std::to_string(s.stats.lost) + ", late " +
            std::to_string(s.stats.late) + ", buffer target " +
            std::to_string(static_cast<int>(s.stats.targetMs)) + " ms");
}

/// Everything after the first `count` words.
std::string rest(const std::string& line, int count) {
    std::istringstream words{line};
    std::string text;
    while (count-- > 0)
        words >> text;
    text.clear();
    std::getline(words >> std::ws, text);
    return text;
}

void runCommands(Session& session, AudioEngine& engine, AudioDevices& devices,
                 VoiceProcessor::Settings processing) {
    const auto toggle = [&](bool& setting, const std::string& name) {
        setting = !setting;
        engine.setProcessing(processing);
        say(name + (setting ? " on." : " off."));
    };
    bool muted = false, deafened = false, talking = false, whispering = false;
    std::string line;
    while (readLine(line)) {
        std::istringstream words{line};
        std::string command, first, second;
        words >> command >> first >> second;
        try {
            if (command.empty()) continue;
            if (command == "/quit") return;
            if (!command.starts_with('/')) {
                const auto state = session.state();
                if (const auto self = state.users.find(state.ownSessionId); self != state.users.end())
                    session.writeToChannel(self->second.channelId, line);
            }
            else if (command == "/msg")
                session.writeToUser(number<std::uint32_t>(first), rest(line, 2));
            else if (command == "/whisper") {
                std::set<std::uint32_t> users, channels;
                std::istringstream ids{rest(line, 1)};
                for (std::string id; ids >> id;)
                    if (id.starts_with('#'))
                        channels.insert(number<std::uint32_t>(id.substr(1)));
                    else
                        users.insert(number<std::uint32_t>(id));
                session.setWhisper(users, channels);
            }
            else if (command == "/w") {
                engine.setWhispering(whispering = !whispering);
                say(whispering ? "Whispering. Your channel does not hear you." : "Stopped whispering.");
            }
            else if (command == "/help") say(kCommands);
            else if (command == "/channels") Printer::describe(session.state());
            else if (command == "/join") session.join(number<std::uint32_t>(first), rest(line, 2));
            else if (command == "/mute") session.setState(muted = !muted, deafened);
            else if (command == "/deafen") session.setState(muted, deafened = !deafened);
            else if (command == "/create") session.createChannel(rest(line, 1), true);
            else if (command == "/sub")
                session.createChannel(rest(line, 2), true, number<std::uint32_t>(first));
            else if (command == "/delete") session.deleteChannel(number<std::uint32_t>(first));
            else if (command == "/move")
                session.moveUser(number<std::uint32_t>(first), number<std::uint32_t>(second));
            else if (command == "/kick")
                session.kick(number<std::uint32_t>(first), rest(line, 2));
            else if (command == "/ban") {
                const auto minutes = number<std::uint32_t>(second);
                session.ban(number<std::uint32_t>(first), rest(line, 3),
                            minutes ? std::optional{minutes} : std::nullopt);
            }
            else if (command == "/talk") {
                engine.setPushToTalk(talking = !talking);
                say(talking ? "Transmitting." : "Stopped transmitting.");
            }
            else if (command == "/vol") {
                const int percent = std::clamp(number<int>(second), 0, 400);
                engine.setUserVolume(number<std::uint32_t>(first), static_cast<float>(percent) / 100);
            }
            else if (command == "/echo") toggle(processing.echoCancellation, "Echo cancellation");
            else if (command == "/noise") toggle(processing.noiseSuppression, "Noise suppression");
            else if (command == "/gain") toggle(processing.automaticGain, "Automatic volume");
            else if (command == "/devices") listDevices(devices);
            else if (command == "/mic") devices.useMicrophone(number<std::size_t>(first));
            else if (command == "/out") devices.useSpeaker(number<std::size_t>(first));
            else if (command == "/stats") printStats(engine);
            else say("Unknown command. Type /help.");
        } catch (const std::exception& e) {
            say(std::string{"! "} + e.what());
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    try {
        const auto options = parse(argc, argv);
        AudioEngine engine{options.audio};
        engine.setGate(options.gate);
        AudioDevices devices{engine};
        if (options.listDevices) {
            listDevices(devices);
            return 0;
        }
        std::optional<KeyWatcher> key;
        if (options.gate.mode == TransmitMode::PushToTalk && KeyWatcher::supported()) {
            const auto code = KeyWatcher::codeOf(options.pttKey);
            if (!code)
                throw std::invalid_argument("unknown key: " + options.pttKey);
            key.emplace(*code, [&engine](bool down) { engine.setPushToTalk(down); });
        } else if (options.gate.mode == TransmitMode::PushToTalk) {
            say("Global push-to-talk keys are not supported here yet; use /talk.");
        }
        std::optional<KeyWatcher> whisperKey;
        if (!options.whisperKey.empty() && KeyWatcher::supported()) {
            const auto code = KeyWatcher::codeOf(options.whisperKey);
            if (!code)
                throw std::invalid_argument("unknown key: " + options.whisperKey);
            whisperKey.emplace(*code, [&engine](bool down) { engine.setWhispering(down); });
        }
        openDevices(devices, options);

        Printer printer;
        // A new profile every time: the command line client is for trying things out.
        Session session{{options.url, options.name, options.password, options.account, options.trust,
                         Profile::create(options.name)},
                        engine, printer};
        runCommands(session, engine, devices, options.audio.processing);
        return 0;
    } catch (const std::invalid_argument& e) {
        std::cerr << e.what() << "\n\n" << kUsage;
        return 2;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}

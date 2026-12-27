#include "core/key_watcher.hpp"

#include <windows.h>

#include <charconv>
#include <chrono>
#include <thread>
#include <utility>

namespace openspeak {

struct KeyWatcher::Impl {
    std::jthread thread;
};

bool KeyWatcher::supported() { return true; }

std::optional<int> KeyWatcher::codeOf(std::string name) {
    for (char& c : name)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    if (name == "MOUSE4") return VK_XBUTTON1;
    if (name == "MOUSE5") return VK_XBUTTON2;
    if (name.size() == 1 && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9')))
        return name[0];
    if (name.size() > 1 && name[0] == 'F') {
        int number = 0;
        const char* end = name.data() + name.size();
        const auto [parsed, error] = std::from_chars(name.data() + 1, end, number);
        if (error == std::errc{} && parsed == end && number >= 1 && number <= 24)
            return VK_F1 + number - 1;
    }
    return std::nullopt;
}

KeyWatcher::KeyWatcher(int code, std::function<void(bool)> changed)
    : impl_{std::make_unique<Impl>()} {
    impl_->thread = std::jthread{[code, changed = std::move(changed)](const std::stop_token& stop) {
        bool held = false;
        while (!stop.stop_requested()) {
            if (const bool down = GetAsyncKeyState(code) < 0; down != held)
                changed(held = down);
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
        if (held)
            changed(false);
    }};
}

KeyWatcher::~KeyWatcher() = default;

}  // namespace openspeak

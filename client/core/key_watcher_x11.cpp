#include "core/key_watcher.hpp"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XInput2.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <list>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#include <utility>

#include "core/log.hpp"

// X11 tells programs about keys and mouse buttons that go to others, as raw events of XInput 2: also
// while a game has the keyboard to itself, and without taking anything away from it.

namespace openspeak {
namespace {

/// Mouse buttons have numbers of their own, which must not be mistaken for those of keys (8 to 255).
constexpr int kButton = 0x100;

struct CloseDisplay {
    void operator()(Display* display) const { XCloseDisplay(display); }
};
using DisplayPtr = std::unique_ptr<Display, CloseDisplay>;

/// Under Wayland there may be an X server for older programs. It only learns of keys that go to them.
bool wayland() {
    const char* type = std::getenv("XDG_SESSION_TYPE");
    const char* display = std::getenv("WAYLAND_DISPLAY");
    return (type && std::string_view{type} == "wayland") || (display && *display);
}

/// The number of the extension in events, if the server has it in a version that is good enough: from
/// 2.1 on, raw events also come while another program has grabbed the keyboard.
std::optional<int> xinput(Display* display) {
    int opcode = 0, event = 0, error = 0, major = 2, minor = 2;
    if (!XQueryExtension(display, "XInputExtension", &opcode, &event, &error) ||
        XIQueryVersion(display, &major, &minor) != Success || major < 2 || (major == 2 && minor < 1))
        return std::nullopt;
    return opcode;
}

/// Follows everything on a connection of its own, for all watchers together.
class Listener {
public:
    struct Entry {
        int code;
        std::function<void(bool)> changed;
        bool held = false;
    };

    /// The one that runs, or a new one. Nothing if there is no X server.
    static std::shared_ptr<Listener> get() {
        static std::mutex mutex;
        static std::weak_ptr<Listener> running;
        const std::lock_guard lock{mutex};
        auto listener = running.lock();
        if (!listener) {
            DisplayPtr display{XOpenDisplay(nullptr)};
            const auto opcode = display ? xinput(display.get()) : std::nullopt;
            if (!opcode) {
                log::warning("keys: no X server that tells about them");
                return nullptr;
            }
            listener = std::make_shared<Listener>(std::move(display), *opcode);
            running = listener;
        }
        return listener;
    }

    Listener(DisplayPtr display, int opcode)
        : display_{std::move(display)}, opcode_{opcode}, wake_{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)} {
        std::array<unsigned char, XIMaskLen(XI_LASTEVENT)> bits{};
        for (const int event : {XI_RawKeyPress, XI_RawKeyRelease, XI_RawButtonPress, XI_RawButtonRelease})
            XISetMask(bits.data(), event);
        XIEventMask mask{XIAllMasterDevices, static_cast<int>(bits.size()), bits.data()};
        XISelectEvents(display_.get(), DefaultRootWindow(display_.get()), &mask, 1);
        XFlush(display_.get());
        thread_ = std::thread{[this] { run(); }};
    }

    ~Listener() {
        const std::uint64_t one = 1;
        (void)!write(wake_, &one, sizeof one);
        thread_.join();
        close(wake_);
    }

    std::list<Entry>::iterator add(int code, std::function<void(bool)> changed) {
        const std::lock_guard lock{mutex_};
        return entries_.insert(entries_.end(), {code, std::move(changed)});
    }

    /// Afterwards nothing is reported any more, except that a key still held counts as let go.
    void remove(std::list<Entry>::iterator entry) {
        const std::lock_guard lock{mutex_};
        if (entry->held)
            entry->changed(false);
        entries_.erase(entry);
    }

private:
    void run() {
        const int connection = ConnectionNumber(display_.get());
        for (;;) {
            while (XPending(display_.get()) > 0) {
                XEvent event;
                XNextEvent(display_.get(), &event);
                handle(event);
            }
            std::array<pollfd, 2> wait{{{connection, POLLIN, 0}, {wake_, POLLIN, 0}}};
            if (poll(wait.data(), wait.size(), -1) < 0 && errno != EINTR)
                return;
            // Without the server, Xlib would end the whole program at the next call.
            if (wait[1].revents || (wait[0].revents & (POLLERR | POLLHUP | POLLNVAL)))
                return;
        }
    }

    void handle(XEvent& event) {
        auto& cookie = event.xcookie;
        if (cookie.type != GenericEvent || cookie.extension != opcode_ || !XGetEventData(display_.get(), &cookie))
            return;
        const int detail = static_cast<const XIRawEvent*>(cookie.data)->detail;
        const int type = cookie.evtype;
        XFreeEventData(display_.get(), &cookie);
        if (type == XI_RawKeyPress || type == XI_RawKeyRelease)
            report(detail, type == XI_RawKeyPress);
        else if (type == XI_RawButtonPress || type == XI_RawButtonRelease)
            report(kButton + detail, type == XI_RawButtonPress);
    }

    void report(int code, bool down) {
        const std::lock_guard lock{mutex_};
        for (auto& entry : entries_)
            // A key that is held repeats itself.
            if (entry.code == code && std::exchange(entry.held, down) != down)
                entry.changed(down);
    }

    const DisplayPtr display_;
    const int opcode_;
    const int wake_;
    std::mutex mutex_;
    std::list<Entry> entries_;
    std::thread thread_;
};

}  // namespace

struct KeyWatcher::Impl {
    std::shared_ptr<Listener> listener;
    std::list<Listener::Entry>::iterator entry;
};

bool KeyWatcher::supported() {
    static const bool result = [] {
        if (wayland())
            return false;
        const DisplayPtr display{XOpenDisplay(nullptr)};
        return display && xinput(display.get());
    }();
    return result;
}

std::optional<int> KeyWatcher::codeOf(std::string name) {
    for (char& c : name)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    // The first buttons are left, middle and right, then come four for the wheel.
    if (name == "MOUSE4") return kButton + 8;
    if (name == "MOUSE5") return kButton + 9;
    const bool letter = name.size() == 1 && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9'));
    const bool function = name.size() > 1 && name[0] == 'F' && name.find_first_not_of("0123456789", 1) == std::string::npos;
    if ((!letter && !function) || !supported())
        return std::nullopt;
    // Which key it is depends on the keyboard.
    const DisplayPtr display{XOpenDisplay(nullptr)};
    if (!display)
        return std::nullopt;
    const auto symbol = XStringToKeysym(name.c_str());
    // Asked for no symbol, it names a key without one.
    const auto code = symbol == NoSymbol ? KeyCode{0} : XKeysymToKeycode(display.get(), symbol);
    return code == 0 ? std::nullopt : std::optional<int>{code};
}

KeyWatcher::KeyWatcher(int code, std::function<void(bool)> changed) {
    if (auto listener = supported() ? Listener::get() : nullptr) {
        const auto entry = listener->add(code, std::move(changed));
        impl_ = std::make_unique<Impl>(std::move(listener), entry);
    }
}

KeyWatcher::~KeyWatcher() {
    if (impl_)
        impl_->listener->remove(impl_->entry);
}

}  // namespace openspeak

#include "app/last_input.hpp"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QObject>
#include <QSocketNotifier>

#include <memory>
#include <optional>
#include <string_view>

#include <wayland-client.h>

#include "app/last_input_linux.hpp"
#include "core/log.hpp"
#include "ext-idle-notify-v1-client-protocol.h"

// After the headers of Qt, whose names its macros would break.
#include <X11/Xlib.h>
#include <X11/extensions/sync.h>

namespace openspeak::app {
namespace {

using Clock = std::chrono::steady_clock;

/// X11 has a counter for how long nobody has done anything.
class XInput : public LastInputSource {
public:
    static std::unique_ptr<LastInputSource> create() {
        auto source = std::make_unique<XInput>();
        return source->find() ? std::move(source) : nullptr;
    }
    ~XInput() override {
        if (display_)
            XCloseDisplay(display_);
    }
    Clock::time_point lastInput() override {
        XSyncValue value;
        if (!XSyncQueryCounter(display_, counter_, &value))
            return Clock::time_point::min();
        const auto ms = (std::int64_t{XSyncValueHigh32(value)} << 32) | XSyncValueLow32(value);
        return Clock::now() - std::chrono::milliseconds{ms};
    }

private:
    bool find() {
        display_ = XOpenDisplay(nullptr);
        int event = 0, error = 0, major = 0, minor = 0;
        if (!display_ || !XSyncQueryExtension(display_, &event, &error) || !XSyncInitialize(display_, &major, &minor))
            return false;
        int count = 0;
        auto* counters = XSyncListSystemCounters(display_, &count);
        for (int i = 0; counters && i < count; ++i)
            if (std::string_view{counters[i].name} == "IDLETIME")
                counter_ = counters[i].counter;
        if (counters)
            XSyncFreeSystemCounterList(counters);
        return counter_ != None;
    }

    Display* display_ = nullptr;
    XSyncCounter counter_ = None;
};

/// Compositors for Wayland tell when nobody has done anything for a while, and when somebody is back.
class WaylandInput : public LastInputSource {
public:
    static std::unique_ptr<LastInputSource> create() {
        auto source = std::make_unique<WaylandInput>();
        return source->start() ? std::move(source) : nullptr;
    }
    ~WaylandInput() override {
        readable_.reset();
        if (notification_)
            ext_idle_notification_v1_destroy(notification_);
        if (notifier_)
            ext_idle_notifier_v1_destroy(notifier_);
        if (seat_)
            wl_seat_destroy(seat_);
        if (registry_)
            wl_registry_destroy(registry_);
        if (display_)
            wl_display_disconnect(display_);
    }
    Clock::time_point lastInput() override {
        // What has arrived but not been handled yet, as the loop of events may be busy.
        receive();
        if (ended_)
            return Clock::time_point::min();
        return since_ ? *since_ : Clock::now();
    }

private:
    /// How long nobody must have done anything until we hear of it. Until then, they count as there.
    static constexpr std::chrono::milliseconds kQuiet{5000};

    bool start() {
        display_ = wl_display_connect(nullptr);
        if (!display_)
            return false;
        registry_ = wl_display_get_registry(display_);
        static constexpr wl_registry_listener listener{
            .global =
                [](void* data, wl_registry* registry, std::uint32_t name, const char* interface, std::uint32_t) {
                    auto& self = *static_cast<WaylandInput*>(data);
                    if (interface == std::string_view{wl_seat_interface.name} && !self.seat_)
                        self.seat_ = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
                    else if (interface == std::string_view{ext_idle_notifier_v1_interface.name} && !self.notifier_)
                        self.notifier_ = static_cast<ext_idle_notifier_v1*>(
                            wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, 1));
                },
            .global_remove = [](void*, wl_registry*, std::uint32_t) {},
        };
        wl_registry_add_listener(registry_, &listener, this);
        if (wl_display_roundtrip(display_) < 0 || !seat_ || !notifier_)
            return false;
        notification_ = ext_idle_notifier_v1_get_idle_notification(
            notifier_, static_cast<std::uint32_t>(kQuiet.count()), seat_);
        static constexpr ext_idle_notification_v1_listener idle{
            .idled = [](void* data,
                        ext_idle_notification_v1*) { static_cast<WaylandInput*>(data)->since_ = Clock::now() - kQuiet; },
            .resumed = [](void* data, ext_idle_notification_v1*) { static_cast<WaylandInput*>(data)->since_.reset(); },
        };
        ext_idle_notification_v1_add_listener(notification_, &idle, this);
        wl_display_flush(display_);
        readable_ = std::make_unique<QSocketNotifier>(wl_display_get_fd(display_), QSocketNotifier::Read);
        QObject::connect(readable_.get(), &QSocketNotifier::activated, readable_.get(), [this] { receive(); });
        return true;
    }

    void receive() {
        if (ended_)
            return;
        while (wl_display_prepare_read(display_) != 0)
            if (wl_display_dispatch_pending(display_) < 0)
                break;
        wl_display_flush(display_);
        // Takes what is there and never waits for more.
        if (wl_display_get_error(display_) != 0 || wl_display_read_events(display_) < 0 ||
            wl_display_dispatch_pending(display_) < 0) {
            log::warning("away: the connection to the desktop has ended");
            readable_->setEnabled(false);
            ended_ = true;
        }
    }

    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_seat* seat_ = nullptr;
    ext_idle_notifier_v1* notifier_ = nullptr;
    ext_idle_notification_v1* notification_ = nullptr;
    std::unique_ptr<QSocketNotifier> readable_;
    std::optional<Clock::time_point> since_;  ///< Nobody has done anything since then.
    bool ended_ = false;
};

/// GNOME has a service of its own for it.
class GnomeInput : public LastInputSource {
public:
    static std::unique_ptr<LastInputSource> create() {
        auto source = std::make_unique<GnomeInput>();
        const auto answer = QDBusConnection::sessionBus().call(question(), QDBus::Block, 500);
        if (answer.type() != QDBusMessage::ReplyMessage)
            return nullptr;
        source->take(answer);
        return source;
    }
    Clock::time_point lastInput() override {
        // The answer to the last question, so that nothing waits for the desktop.
        if (!waiting_) {
            waiting_ = true;
            auto* watcher =
                new QDBusPendingCallWatcher{QDBusConnection::sessionBus().asyncCall(question(), 2000), &context_};
            QObject::connect(watcher, &QDBusPendingCallWatcher::finished, &context_, [this, watcher] {
                waiting_ = false;
                take(watcher->reply());
                watcher->deleteLater();
            });
        }
        return last_;
    }

private:
    static QDBusMessage question() {
        return QDBusMessage::createMethodCall(
            QStringLiteral("org.gnome.Mutter.IdleMonitor"), QStringLiteral("/org/gnome/Mutter/IdleMonitor/Core"),
            QStringLiteral("org.gnome.Mutter.IdleMonitor"), QStringLiteral("GetIdletime"));
    }
    void take(const QDBusMessage& answer) {
        if (answer.type() == QDBusMessage::ReplyMessage && !answer.arguments().isEmpty())
            last_ = Clock::now() - std::chrono::milliseconds{answer.arguments().constFirst().toULongLong()};
    }

    QObject context_;
    Clock::time_point last_ = Clock::time_point::min();
    bool waiting_ = false;
};

}  // namespace

std::unique_ptr<LastInputSource> LastInputSource::create() {
    // Under Wayland the X server for older programs only knows what goes to them.
    if (qEnvironmentVariableIsSet("WAYLAND_DISPLAY") ||
        qEnvironmentVariable("XDG_SESSION_TYPE") == QLatin1StringView{"wayland"}) {
        if (auto wayland = WaylandInput::create())
            return wayland;
        return GnomeInput::create();
    }
    return XInput::create();
}

std::chrono::steady_clock::time_point systemLastInput() {
    // Gone before the application, whose loop of events it uses.
    static auto* holder = [] {
        struct Holder : QObject {
            using QObject::QObject;
            std::unique_ptr<LastInputSource> source = LastInputSource::create();
        };
        auto* made = new Holder{QCoreApplication::instance()};
        if (!made->source)
            log::info("away: this desktop does not tell when somebody was last there; only what happens in "
                      "OpenSpeak counts");
        return made;
    }();
    return holder->source ? holder->source->lastInput() : Clock::time_point::min();
}

}  // namespace openspeak::app

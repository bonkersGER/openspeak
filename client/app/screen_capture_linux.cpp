// With X11, OpenSpeak takes the pictures itself. With Wayland, the desktop asks what may be seen and delivers them.

#include <QGuiApplication>
#include <qpa/qplatformscreen.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "app/screen_capture.hpp"
#include "app/screen_cast_linux.hpp"
#include "app/screen_grabber_linux.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

using Clock = std::chrono::steady_clock;
using Cast = std::shared_ptr<ScreenCast>;

/// A picture that has not changed is passed on this often, for those who begin to watch.
constexpr std::chrono::milliseconds kRepeat{250};
/// How often to look whether somebody watches.
constexpr std::chrono::milliseconds kIdle{100};

bool usesX11() { return QGuiApplication::platformName() == QStringLiteral("xcb"); }
bool usesWayland() { return QGuiApplication::platformName().startsWith(QStringLiteral("wayland")); }

/// Where a screen is, for the thread that takes the pictures.
struct Place {
    std::mutex mutex;
    QRect rect;

    void set(const QScreen* screen) {
        const std::lock_guard lock{mutex};
        // In pixels, unlike what QScreen tells if things are shown larger.
        rect = screen && screen->handle() ? screen->handle()->geometry() : QRect{};
    }
    QRect get() {
        const std::lock_guard lock{mutex};
        return rect;
    }
};

}  // namespace

struct ScreenCapture::Platform {
    using Make = std::function<std::unique_ptr<ScreenGrabber>()>;

    void run(const std::stop_token& stop, ScreenEngine& engine, const Make& make, int fps) {
        const auto grabber = make();
        const std::chrono::microseconds interval{1'000'000 / std::max(1, fps)};
        Clock::time_point submitted;
        auto next = Clock::now();
        while (!stop.stop_requested()) {
            const bool wanted = engine.wanted();
            next = std::max(next + (wanted ? interval : kIdle), Clock::now());
            std::this_thread::sleep_until(next);
            if (!wanted) {
                grabber->idle();
                continue;
            }
            const bool changed = grabber->update();
            const auto now = Clock::now();
            if (!changed && now - submitted < kRepeat)
                continue;
            if (const auto picture = grabber->picture(); picture.pixels) {
                submitted = now;
                engine.submit(picture.pixels, picture.stride, picture.width, picture.height);
            }
        }
    }

    Cast cast;
    QList<QMetaObject::Connection> connections;
    std::jthread worker;
};

std::optional<QList<ScreenCapture::Source>> ScreenCapture::ofDesktop(const std::optional<Source>& shared) {
    if (!usesWayland())
        return std::nullopt;
    QList<Source> result;
    if (!ScreenCast::supported())
        return result;
    // Without asking again, if only the quality is to change.
    if (const auto* cast = shared ? std::any_cast<Cast>(&shared->window) : nullptr; cast && *cast)
        result.append(*shared);
    result.append({result.isEmpty() ? tr("Screen or window (your desktop asks which)")
                                    : tr("Another screen or window (your desktop asks which)"),
                   {}, Cast{}});
    return result;
}

bool ScreenCapture::hasToAsk(const Source& source) {
    const auto* cast = std::any_cast<Cast>(&source.window);
    return cast && !*cast;
}

void ScreenCapture::ask(QObject* context, std::function<void(const std::optional<Source>&, const QString&)> answer) {
    ScreenCast::choose(context, [answer = std::move(answer)](Cast cast, const QString& reason) {
        if (!cast)
            return answer(std::nullopt, reason);
        const auto name = cast->isWindow() ? tr("Window chosen on the desktop") : tr("Screen chosen on the desktop");
        answer(Source{name, {}, std::move(cast)}, {});
    });
}

QList<ScreenCapture::Source> ScreenCapture::windows() {
    QList<Source> result;
    if (usesX11())
        for (const auto& [id, title] : x11::windows())
            result.append({title, {}, id});
    return result;
}

std::optional<ScreenCapture::Source> ScreenCapture::inFront(const std::any& window) {
    if (!usesX11())
        return std::nullopt;
    const auto* given = std::any_cast<std::uint32_t>(&window);
    const auto found = x11::inFront(given ? std::optional{*given} : std::nullopt);
    return found ? std::optional{Source{found->title, {}, found->id}} : std::nullopt;
}

bool ScreenCapture::isWindow(const Source& source) {
    const auto* cast = std::any_cast<Cast>(&source.window);
    return !source.screen && !(cast && *cast && !(*cast)->isWindow());
}

bool ScreenCapture::same(const Source& a, const Source& b) {
    if (a.screen || b.screen)
        return a.screen == b.screen;
    if (const auto *one = std::any_cast<Cast>(&a.window), *other = std::any_cast<Cast>(&b.window); one && other)
        return *one && *one == *other;
    const auto *one = std::any_cast<std::uint32_t>(&a.window), *other = std::any_cast<std::uint32_t>(&b.window);
    return one && other && *one == *other;
}

ScreenCapture::ScreenCapture(ScreenEngine& engine, QObject* parent)
    : QObject{parent}, engine_{engine}, platform_{std::make_unique<Platform>()} {}

ScreenCapture::~ScreenCapture() { stop(); }

void ScreenCapture::start(const Source& source, int fps) {
    stop();
    running_ = true;
    const int run = ++run_;
    auto& p = *platform_;
    const auto gone = [this, run] { fail(run); };
    Platform::Make make;
    if (source.screen && usesX11()) {
        const auto place = std::make_shared<Place>();
        place->set(source.screen);
        p.connections = {connect(source.screen, &QScreen::geometryChanged, this,
                                 [place, screen = source.screen] { place->set(screen); }),
                         connect(source.screen, &QObject::destroyed, this, gone)};
        make = [place] { return x11::grabScreen([place] { return place->get(); }); };
    } else if (const auto* cast = std::any_cast<Cast>(&source.window); cast && *cast) {
        p.cast = *cast;
        p.connections = {connect(p.cast.get(), &ScreenCast::ended, this, gone)};
        make = [cast = p.cast.get(), fps] { return cast->grab(fps); };
    } else if (const auto* window = std::any_cast<std::uint32_t>(&source.window)) {
        make = [window = *window] { return x11::grabWindow(window); };
    } else {
        return fail(run);
    }
    p.worker = std::jthread{[this, run, make = std::move(make), fps](const std::stop_token& stop) {
        try {
            platform_->run(stop, engine_, make, fps);
        } catch (const SourceGone&) {
            fail(run);
        } catch (const std::exception& e) {
            log::warning(std::string{"screens: "} + e.what());
            fail(run, QString::fromUtf8(e.what()));
        }
    }};
}

void ScreenCapture::stop() {
    running_ = false;
    auto& p = *platform_;
    p.worker = {};  // Waits for it.
    for (const auto& connection : std::exchange(p.connections, {}))
        disconnect(connection);
    p.cast.reset();
}

}  // namespace openspeak::app

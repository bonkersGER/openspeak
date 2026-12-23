#pragma once

#include <QObject>
#include <QPointer>
#include <QScreen>

#include <any>
#include <memory>
#include <optional>

#include "core/screen_engine.hpp"

namespace openspeak::app {

/// Hands a screen or a window to a ScreenEngine, again and again. How to get the pictures
/// is different on Windows and elsewhere.
class ScreenCapture : public QObject {
    Q_OBJECT

public:
    struct Source {
        QString name;
        QPointer<QScreen> screen;  ///< Without it, the window is meant.
        std::any window;           ///< Whatever identifies it on this system.
    };
    /// What can be shown right now, screens first.
    static QList<Source> sources();
    /// Whether both are the same screen or window, even if its title has changed.
    static bool same(const Source& a, const Source& b);

    /// The window the user works in, whatever it belongs to; for a dialog, the main window of its
    /// program. Never one behind it, which might show others something by surprise. Nothing if it is
    /// the desktop or belongs to Windows itself. Tests say which `window` to take for the one in front.
    static std::optional<Source> inFront(const std::any& window = {});

    explicit ScreenCapture(ScreenEngine& engine, QObject* parent = nullptr);
    ~ScreenCapture() override;

    void start(const Source& source, int fps);
    void stop();

Q_SIGNALS:
    /// It ended by itself, because the window was closed for example.
    void failed(const QString& reason);

private:
    struct Platform;

    static QList<Source> windows();
    /// May be called from any thread. `run` tells which start it is about. Without a reason,
    /// what was shown has disappeared.
    void fail(int run, const QString& reason = {});

    ScreenEngine& engine_;
    int run_ = 0;
    bool running_ = false;
    std::unique_ptr<Platform> platform_;
};

}  // namespace openspeak::app

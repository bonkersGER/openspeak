#pragma once

#include <QObject>
#include <QPointer>
#include <QScreen>

#include <any>
#include <functional>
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
    /// What can be shown right now, screens first. Where only the desktop knows that, there is just one
    /// entry for asking it, and before it what is `shared` already.
    static QList<Source> sources(const std::optional<Source>& shared = {});
    /// A single window, and not all that is on a screen.
    static bool isWindow(const Source& source);
    /// Whether both are the same screen or window, even if its title has changed.
    static bool same(const Source& a, const Source& b);

    /// The window the user works in, whatever it belongs to; for a dialog, the main window of its
    /// program. Never one behind it, which might show others something by surprise. Nothing if it is
    /// the desktop or belongs to Windows itself. Tests say which `window` to take for the one in front.
    static std::optional<Source> inFront(const std::any& window = {});

    /// Whether this only stands for a question that the desktop asks: see ask().
    static bool hasToAsk(const Source& source);
    /// The answer comes once the user has chosen: what to start(), or nothing, together with a reason if
    /// it did not work. It does not come any more once `context` is gone.
    static void ask(QObject* context, std::function<void(const std::optional<Source>&, const QString&)> answer);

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
    /// Instead of all others, where only the desktop knows them.
    static std::optional<QList<Source>> ofDesktop(const std::optional<Source>& shared);
    /// May be called from any thread. `run` tells which start it is about. Without a reason,
    /// what was shown has disappeared.
    void fail(int run, const QString& reason = {});

    ScreenEngine& engine_;
    int run_ = 0;
    bool running_ = false;
    std::unique_ptr<Platform> platform_;
};

}  // namespace openspeak::app

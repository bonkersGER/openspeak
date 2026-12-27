#pragma once

#include <QObject>
#include <QString>
#include <QVariant>

#include <cstdint>
#include <functional>
#include <memory>

#include "app/screen_grabber_linux.hpp"

namespace openspeak::app {

/// With Wayland, only the desktop knows what is on the screen. Its own dialog asks what may be seen,
/// and PipeWire delivers it. This is what has been chosen, and may be seen as long as it exists.
class ScreenCast : public QObject {
    Q_OBJECT

public:
    /// Whether the desktop can do that, and PipeWire is there.
    static bool supported();

    /// Nothing if the user has chosen nothing. If it did not work, there is a reason as well.
    using Chosen = std::function<void(std::shared_ptr<ScreenCast> cast, const QString& reason)>;
    /// Lets the user choose. Nothing is called any more once `context` is gone.
    static void choose(QObject* context, Chosen chosen);

    ~ScreenCast() override;

    /// A single window, and not a whole screen.
    bool isWindow() const { return window_; }
    /// Throws a std::runtime_error if it does not work.
    std::unique_ptr<ScreenGrabber> grab(int fps) const;

Q_SIGNALS:
    /// It cannot be seen any more: the window was closed, or the user ended it on the desktop.
    void ended();

private:
    struct Choice;
    explicit ScreenCast(QString session);

    QString session_;  ///< Its path at the portal.
    std::uint32_t node_ = 0;  ///< What PipeWire calls the pictures.
    bool window_ = false;
};

namespace pipewire {

/// Whether the library is there. It must be the one of the system, as it has to fit the service.
bool available();
/// Pictures from a node of the service that `connection` leads to, which is closed in the end.
std::unique_ptr<ScreenGrabber> grab(int connection, std::uint32_t node, int fps);

}  // namespace pipewire
}  // namespace openspeak::app

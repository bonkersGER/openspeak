#pragma once

#include <QList>
#include <QRect>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace openspeak::app {

/// Thrown when what is shown has disappeared.
struct SourceGone {};

/// Delivers what a screen or a window looks like, including the pointer. Used by one thread at a time.
class ScreenGrabber {
public:
    /// Four bytes for each pixel: blue, green, red, and one without meaning.
    struct Picture {
        const std::uint8_t* pixels = nullptr;
        std::size_t stride = 0;
        int width = 0;
        int height = 0;
    };

    virtual ~ScreenGrabber() = default;
    /// Takes a new picture. False if it still looks the same, or cannot be seen right now. Throws
    /// SourceGone, or a std::runtime_error if it does not work.
    virtual bool update() = 0;
    /// The latest one, valid until the next call. Without pixels if there has been none.
    virtual Picture picture() const = 0;
    /// Nobody is watching, until the next update(). Throws like it.
    virtual void idle() = 0;
};

/// Pictures from an X server.
namespace x11 {

struct Window {
    std::uint32_t id = 0;
    QString title;
};
/// Those that a task bar would show.
QList<Window> windows();
/// The window the user works in, or what `window` belongs to, see ScreenCapture::inFront().
std::optional<Window> inFront(std::optional<std::uint32_t> window = {});
/// The process that the window belongs to, if it says so.
std::optional<int> programOf(std::uint32_t window);

std::unique_ptr<ScreenGrabber> grabWindow(std::uint32_t window);
/// `place` tells where the screen is, in pixels of the X server. It is asked for every picture, as
/// screens may change.
std::unique_ptr<ScreenGrabber> grabScreen(std::function<QRect()> place);

}  // namespace x11
}  // namespace openspeak::app

#include "app/first_picture.hpp"

#ifdef Q_OS_WIN
#include <QEvent>
#include <QTimer>
#include <QWidget>
#include <QWindow>

#include <chrono>

#include <windows.h>
// After windows.h, which it needs.
#include <dwmapi.h>
#endif

namespace openspeak::app {

#ifdef Q_OS_WIN
namespace {

/// Better white than not there at all, when a window is slow to paint or has nothing to paint, for
/// example as it starts minimized.
constexpr std::chrono::seconds kLongestWait{1};

/// Hides a window that counts as shown for everything else: it is active and gets its events. Exists
/// until the window is painted, as a child of it.
class Cover : public QObject {
public:
    explicit Cover(QWidget& window)
        : QObject{&window}, handle_{reinterpret_cast<HWND>(window.internalWinId())} {
        cover(true);
        window.windowHandle()->installEventFilter(this);
        QTimer::singleShot(kLongestWait, this, &Cover::remove);
    }
    ~Cover() override { cover(false); }

    bool eventFilter(QObject*, QEvent* event) override {
        // The window paints everything while it handles the event, so afterwards it is done.
        if (event->type() == QEvent::Expose || event->type() == QEvent::Paint)
            QTimer::singleShot(0, this, &Cover::remove);
        return false;
    }

private:
    void remove() {
        cover(false);
        deleteLater();
    }
    void cover(bool on) {
        if (on == covered_)
            return;
        const BOOL value = on;
        DwmSetWindowAttribute(handle_, DWMWA_CLOAK, &value, sizeof value);
        covered_ = on;
    }

    const HWND handle_;  ///< Not asked for later, as the window may be on its way out.
    bool covered_ = false;
};

class Covers : public QObject {
public:
    using QObject::QObject;

    bool eventFilter(QObject* object, QEvent* event) override {
        // Comes when the window exists, just before it is shown.
        if (event->type() == QEvent::Show && !event->spontaneous() && object->isWidgetType())
            if (auto& widget = static_cast<QWidget&>(*object);
                widget.isWindow() && widget.windowHandle() && widget.internalWinId() &&
                !widget.testAttribute(Qt::WA_DontShowOnScreen))
                new Cover{widget};
        return false;
    }
};

}  // namespace

void showWindowsOncePainted(QCoreApplication& app) { app.installEventFilter(new Covers{&app}); }
#else
void showWindowsOncePainted(QCoreApplication&) {}
#endif

}  // namespace openspeak::app

#include "app/screen_capture.hpp"

#include <QGuiApplication>

namespace openspeak::app {

QList<ScreenCapture::Source> ScreenCapture::sources(const std::optional<Source>& shared) {
    if (const auto only = ofDesktop(shared))
        return *only;
    QList<Source> result;
    const auto screens = QGuiApplication::screens();
    for (auto* screen : screens) {
        const auto size = screen->size() * screen->devicePixelRatio();
        const auto name = screens.size() == 1 ? tr("Whole screen") : tr("Screen %1").arg(result.size() + 1);
        result.append({QStringLiteral("%1 (%2 × %3)").arg(name).arg(size.width()).arg(size.height()),
                       screen, {}});
    }
    return result + windows();
}

void ScreenCapture::fail(int run, const QString& reason) {
    // Not from within whatever is reporting it, as that has to be taken down.
    QMetaObject::invokeMethod(
        this,
        [this, run, reason] {
            if (!running_ || run != run_)
                return;
            stop();
            Q_EMIT failed(reason.isEmpty() ? tr("what you have chosen is not there any more") : reason);
        },
        Qt::QueuedConnection);
}

}  // namespace openspeak::app

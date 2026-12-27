#include "app/notifications_linux.hpp"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFileInfo>
#include <QGuiApplication>
#include <QUrl>

#include "core/log.hpp"

namespace openspeak::app {
namespace {

const auto kService = QStringLiteral("org.freedesktop.Notifications");
const auto kPath = QStringLiteral("/org/freedesktop/Notifications");

QDBusMessage call(const QString& method) {
    return QDBusMessage::createMethodCall(kService, kPath, kService, method);
}

/// Our picture: that of the AppImage as a file, as the desktop only knows it if it has an entry.
QString picture() {
    const auto name = QGuiApplication::desktopFileName();
    const auto file =
        qEnvironmentVariable("APPDIR") + QStringLiteral("/usr/share/icons/hicolor/scalable/apps/%1.svg").arg(name);
    return QFileInfo::exists(file) ? QUrl::fromLocalFile(file).toString(QUrl::FullyEncoded) : name;
}

}  // namespace

Notifications::Notifications(QObject* parent) : QObject{parent} {
    auto bus = QDBusConnection::sessionBus();
    bus.connect(kService, kPath, kService, QStringLiteral("ActionInvoked"), this, SLOT(invoked(uint, QString)));
    bus.connect(kService, kPath, kService, QStringLiteral("NotificationClosed"), this, SLOT(closed(uint, uint)));
    bus.connect(kService, kPath, kService, QStringLiteral("ActivationToken"), this, SLOT(allowed(uint, QString)));
    auto* watcher = new QDBusPendingCallWatcher{bus.asyncCall(call(QStringLiteral("GetCapabilities"))), this};
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
        watcher->deleteLater();
        const QDBusPendingReply<QStringList> answer = *watcher;
        if (answer.isError()) {
            log::warning("this desktop shows no messages: " + answer.error().message().toStdString());
            return;
        }
        markup_ = answer.value().contains(QStringLiteral("body-markup"));
        actions_ = answer.value().contains(QStringLiteral("actions"));
    });
}

void Notifications::show(const QString& title, const QString& text) {
    auto message = call(QStringLiteral("Notify"));
    const QVariantMap hints{{QStringLiteral("desktop-entry"), QGuiApplication::desktopFileName()},
                            {QStringLiteral("category"), QStringLiteral("im.received")},
                            // OpenSpeak has sounds of its own, which the user can choose.
                            {QStringLiteral("suppress-sound"), true}};
    message << QStringLiteral("OpenSpeak") << 0U << picture() << title << (markup_ ? text.toHtmlEscaped() : text)
            << (actions_ ? QStringList{QStringLiteral("default"), tr("Show")} : QStringList{}) << hints << -1;
    auto* watcher = new QDBusPendingCallWatcher{QDBusConnection::sessionBus().asyncCall(message), this};
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
        watcher->deleteLater();
        if (const QDBusPendingReply<uint> answer = *watcher; !answer.isError())
            open_.append(answer.value());
    });
}

void Notifications::invoked(uint id, const QString&) {
    if (open_.contains(id))
        Q_EMIT clicked();
}

void Notifications::closed(uint id, uint) { open_.removeAll(id); }

void Notifications::allowed(uint id, const QString& token) {
    // Comes before the click it belongs to. With Wayland, a window only gets to the front with it, and
    // Qt looks for it there.
    if (open_.contains(id))
        qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
}

}  // namespace openspeak::app

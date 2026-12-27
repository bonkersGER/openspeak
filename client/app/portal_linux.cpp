#include "app/portal_linux.hpp"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusVariant>
#include <QUuid>
#include <QWindow>

#include <private/qdesktopunixservices_p.h>
#include <private/qguiapplication_p.h>
#include <qpa/qplatformintegration.h>

#include <utility>

#include "core/log.hpp"

namespace openspeak::app::portal {
namespace {

constexpr QLatin1StringView kRequest{"org.freedesktop.portal.Request"};

/// Where the answer to a request will come from, as the portal makes it up from who asks.
QString requestPath(const QString& token) {
    auto sender = QDBusConnection::sessionBus().baseService().mid(1);
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender.replace(u'.', u'_'), token);
}

}  // namespace

uint version(const char* interface) {
    const auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return 0;
    auto message = QDBusMessage::createMethodCall(kService, kPath, QStringLiteral("org.freedesktop.DBus.Properties"),
                                                  QStringLiteral("Get"));
    message << QString::fromLatin1(interface) << QStringLiteral("version");
    const auto answer = bus.call(message, QDBus::Block, 5000);
    if (answer.type() != QDBusMessage::ReplyMessage || answer.arguments().isEmpty())
        return 0;
    return answer.arguments().constFirst().value<QDBusVariant>().variant().toUInt();
}

QString token() { return QStringLiteral("openspeak_") + QUuid::createUuid().toString(QUuid::Id128); }

QString parentWindow() {
    auto* window = QGuiApplication::focusWindow();
    auto* integration = window ? QGuiApplicationPrivate::platformIntegration() : nullptr;
    auto* services = integration ? dynamic_cast<QDesktopUnixServices*>(integration->services()) : nullptr;
    return services ? services->portalWindowIdentifier(window) : QString{};
}

void Response::received(uint result, const QVariantMap& values) {
    end(result == 0 ? Result::Done : result == 1 ? Result::Refused : Result::Failed, values);
}

void Response::end(Result result, const QVariantMap& values) {
    // Only one of an error and an answer counts.
    if (auto answer = std::exchange(answer_, nullptr)) {
        deleteLater();
        answer(result, values);
    }
}

void request(QObject* context, const char* interface, const char* method, const QVariantList& arguments,
             const QVariantMap& options, Answer answer) {
    auto* response = new Response{context, std::move(answer)};
    auto bus = QDBusConnection::sessionBus();
    const auto name = token();
    // Before asking: the answer may come before the one that says where it will come from.
    bus.connect(kService, requestPath(name), kRequest, QStringLiteral("Response"), response,
                SLOT(received(uint, QVariantMap)));
    auto message = QDBusMessage::createMethodCall(kService, kPath, QLatin1StringView{interface}, QLatin1StringView{method});
    auto all = options;
    all.insert(QStringLiteral("handle_token"), name);
    message.setArguments(arguments + QVariantList{all});
    auto* watcher = new QDBusPendingCallWatcher{bus.asyncCall(message, 25'000), response};
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, response, [watcher, response, method] {
        if (!watcher->isError())
            return;
        log::warning(std::string{"portal: "} + method + ": " + watcher->error().message().toStdString());
        response->end(Result::Failed);
    });
}

}  // namespace openspeak::app::portal

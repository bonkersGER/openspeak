// See https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.ScreenCast.html

#include "app/screen_cast_linux.hpp"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusUnixFileDescriptor>
#include <QDBusVariant>

#include <fcntl.h>

#include <stdexcept>
#include <utility>

#include "app/portal_linux.hpp"
#include "app/screen_capture.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

constexpr auto kInterface = "org.freedesktop.portal.ScreenCast";
constexpr QLatin1StringView kSession{"org.freedesktop.portal.Session"};

/// Kinds of sources, as bits.
constexpr uint kScreen = 1, kWindow = 2;
/// The pointer is drawn into the pictures; otherwise nobody sees it.
constexpr uint kPointerInside = 2, kPointerHidden = 1;

uint available(const QString& name, uint otherwise) {
    auto message = QDBusMessage::createMethodCall(portal::kService, portal::kPath,
                                                  QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    message << QString::fromLatin1(kInterface) << name;
    const auto answer = QDBusConnection::sessionBus().call(message, QDBus::Block, 5000);
    if (answer.type() != QDBusMessage::ReplyMessage || answer.arguments().isEmpty())
        return otherwise;
    return answer.arguments().constFirst().value<QDBusVariant>().variant().toUInt();
}

}  // namespace

/// The three questions, one after the other. It lives as long as somebody waits for an answer.
struct ScreenCast::Choice : std::enable_shared_from_this<ScreenCast::Choice> {
    Choice(QObject* c, Chosen f) : context{c}, chosen{std::move(f)} {}

    void begin() {
        portal::request(context, kInterface, "CreateSession", {},
                        {{QStringLiteral("session_handle_token"), portal::token()}},
                        [self = shared_from_this()](portal::Result result, const QVariantMap& values) {
                            if (result != portal::Result::Done)
                                return self->fail();
                            self->cast.reset(new ScreenCast{values.value(QStringLiteral("session_handle")).toString()});
                            self->select();
                        });
    }

    void select() {
        const auto pointer = available(QStringLiteral("AvailableCursorModes"), kPointerHidden);
        QVariantMap options{{QStringLiteral("types"), available(QStringLiteral("AvailableSourceTypes"), kScreen) & (kScreen | kWindow)},
                            {QStringLiteral("multiple"), false}};
        options.insert(QStringLiteral("cursor_mode"), pointer & kPointerInside ? kPointerInside : kPointerHidden);
        portal::request(context, kInterface, "SelectSources", {QVariant::fromValue(QDBusObjectPath{cast->session_})},
                        options, [self = shared_from_this()](portal::Result result, const QVariantMap&) {
                            result == portal::Result::Done ? self->start() : self->fail();
                        });
    }

    /// Shows the dialog of the desktop.
    void start() {
        portal::request(context, kInterface, "Start",
                        {QVariant::fromValue(QDBusObjectPath{cast->session_}), portal::parentWindow()}, {},
                        [self = shared_from_this()](portal::Result result, const QVariantMap& values) {
                            if (result == portal::Result::Refused)
                                return self->chosen(nullptr, {});
                            if (result != portal::Result::Done || !self->read(values))
                                return self->fail();
                            log::info(std::string{"screens: the desktop shows us "} +
                                      (self->cast->window_ ? "a window" : "a screen"));
                            self->chosen(std::move(self->cast), {});
                        });
    }

    bool read(const QVariantMap& values) {
        const auto streams = values.value(QStringLiteral("streams")).value<QDBusArgument>();
        if (streams.currentType() != QDBusArgument::ArrayType)
            return false;
        streams.beginArray();
        if (streams.atEnd())
            return false;
        QVariantMap about;
        streams.beginStructure();
        streams >> cast->node_ >> about;
        streams.endStructure();
        cast->window_ = about.value(QStringLiteral("source_type")).toUInt() == kWindow;
        return true;
    }

    void fail() { chosen(nullptr, ScreenCapture::tr("the desktop does not show its screens")); }

    QObject* context;
    Chosen chosen;
    std::shared_ptr<ScreenCast> cast;
};

bool ScreenCast::supported() {
    static const bool result = [] {
        const bool asks = portal::version(kInterface) > 0;
        if (!asks || !pipewire::available())
            log::warning(asks ? "screens: PipeWire is missing" : "screens: the desktop has no portal for them");
        return asks && pipewire::available();
    }();
    return result;
}

void ScreenCast::choose(QObject* context, Chosen chosen) {
    std::make_shared<Choice>(context, std::move(chosen))->begin();
}

ScreenCast::ScreenCast(QString session) : session_{std::move(session)} {
    QDBusConnection::sessionBus().connect(portal::kService, session_, kSession, QStringLiteral("Closed"), this,
                                          SIGNAL(ended()));
}

ScreenCast::~ScreenCast() {
    auto bus = QDBusConnection::sessionBus();
    bus.disconnect(portal::kService, session_, kSession, QStringLiteral("Closed"), this, SIGNAL(ended()));
    bus.asyncCall(QDBusMessage::createMethodCall(portal::kService, session_, kSession, QStringLiteral("Close")));
}

std::unique_ptr<ScreenGrabber> ScreenCast::grab(int fps) const {
    auto message = QDBusMessage::createMethodCall(portal::kService, portal::kPath, QLatin1StringView{kInterface},
                                                  QStringLiteral("OpenPipeWireRemote"));
    message << QVariant::fromValue(QDBusObjectPath{session_}) << QVariantMap{};
    const auto answer = QDBusConnection::sessionBus().call(message, QDBus::Block, 5000);
    const auto descriptor = answer.type() == QDBusMessage::ReplyMessage && !answer.arguments().isEmpty()
                                ? answer.arguments().constFirst().value<QDBusUnixFileDescriptor>()
                                : QDBusUnixFileDescriptor{};
    if (!descriptor.isValid())
        throw std::runtime_error{ScreenCapture::tr("the desktop does not show it any more").toStdString()};
    // The other one is closed together with the answer.
    return pipewire::grab(fcntl(descriptor.fileDescriptor(), F_DUPFD_CLOEXEC, 3), node_, fps);
}

}  // namespace openspeak::app

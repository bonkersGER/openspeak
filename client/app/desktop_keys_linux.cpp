#include "app/desktop_keys.hpp"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCall>

#include <array>
#include <utility>

#include "app/desktop_keys_linux.hpp"
#include "app/portal_linux.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

constexpr auto kInterface = "org.freedesktop.portal.GlobalShortcuts";

struct Shortcut {
    KeyAction action;
    QLatin1StringView id;
    /// What we would like, which the user may change. As on Windows, two have a key from the start.
    QLatin1StringView preferred;
};
constexpr std::array<Shortcut, 5> kShortcuts{{{KeyAction::Talk, QLatin1StringView{"talk"}, QLatin1StringView{"F8"}},
                                              {KeyAction::Whisper, QLatin1StringView{"whisper"}, QLatin1StringView{"F9"}},
                                              {KeyAction::Priority, QLatin1StringView{"priority"}, {}},
                                              {KeyAction::Mute, QLatin1StringView{"mute"}, {}},
                                              {KeyAction::Deafen, QLatin1StringView{"deafen"}, {}}}};

/// What the desktop shows next to each key.
QString describe(KeyAction action) {
    switch (action) {
    case KeyAction::Talk:
        return DesktopKeys::tr("Talk while held");
    case KeyAction::Whisper:
        return DesktopKeys::tr("Whisper while held");
    case KeyAction::Priority:
        return DesktopKeys::tr("Speak with priority while held");
    case KeyAction::Mute:
        return DesktopKeys::tr("Microphone off and on");
    case KeyAction::Deafen:
        return DesktopKeys::tr("Sound off and on");
    }
    return {};
}

}  // namespace

struct DesktopKeys::Impl {
    explicit Impl(DesktopKeys& o) : owner{o}, signals_{new DesktopKeySignals{&o}} {
        qDBusRegisterMetaType<PortalShortcuts>();
        qDBusRegisterMetaType<PortalShortcuts::value_type>();
        QObject::connect(signals_, &DesktopKeySignals::used, &owner,
                         [this](const QString& of, const QString& id, bool down) { report(of, id, down); });
        QObject::connect(signals_, &DesktopKeySignals::changed, &owner,
                         [this](const QString& of, const QDBusArgument& shortcuts) {
                             if (of == session)
                                 take(shortcuts);
                         });
        QObject::connect(signals_, &DesktopKeySignals::closed, &owner, [this] {
            log::warning("keys: the desktop does not follow them any more");
            end();
        });
    }

    void create() {
        starting = true;
        portal::request(&owner, kInterface, "CreateSession", {},
                        {{QStringLiteral("session_handle_token"), portal::token()}},
                        [this](portal::Result result, const QVariantMap& values) {
                            if (result != portal::Result::Done)
                                return fail();
                            session = values.value(QStringLiteral("session_handle")).toString();
                            signals_->follow(session);
                            bind();
                        });
    }

    void bind() {
        PortalShortcuts wanted;
        for (const auto& shortcut : kShortcuts) {
            QVariantMap about{{QStringLiteral("description"), describe(shortcut.action)}};
            if (!shortcut.preferred.isEmpty())
                about.insert(QStringLiteral("preferred_trigger"), QString{shortcut.preferred});
            wanted.append({shortcut.id, about});
        }
        portal::request(&owner, kInterface, "BindShortcuts",
                        {QVariant::fromValue(QDBusObjectPath{session}), QVariant::fromValue(wanted), portal::parentWindow()},
                        {}, [this](portal::Result result, const QVariantMap& values) {
                            if (result != portal::Result::Done) {
                                signals_->close(session);
                                return fail();
                            }
                            starting = false;
                            running = true;
                            log::info("keys: the desktop follows them");
                            take(values.value(QStringLiteral("shortcuts")).value<QDBusArgument>());
                        });
    }

    void take(const QDBusArgument& argument) {
        owner.triggers_.clear();
        if (argument.currentType() == QDBusArgument::ArrayType)
            for (const auto& [id, about] : qdbus_cast<PortalShortcuts>(argument))
                for (const auto& shortcut : kShortcuts)
                    if (id == shortcut.id)
                        owner.triggers_.insert(shortcut.action,
                                               about.value(QStringLiteral("trigger_description")).toString());
        Q_EMIT owner.triggersChanged();
    }

    void report(const QString& of, const QString& id, bool down) {
        if (of != session)
            return;
        for (std::size_t i = 0; i < kShortcuts.size(); ++i)
            if (id == kShortcuts[i].id && std::exchange(held[i], down) != down)
                Q_EMIT owner.changed(kShortcuts[i].action, down);
    }

    void fail() {
        log::warning("keys: the desktop gives us none");
        end();
        Q_EMIT owner.failed();
    }

    void end() {
        for (std::size_t i = 0; i < kShortcuts.size(); ++i)
            if (std::exchange(held[i], false))
                Q_EMIT owner.changed(kShortcuts[i].action, false);
        starting = running = false;
        session.clear();
        owner.triggers_.clear();
        Q_EMIT owner.triggersChanged();
    }

    DesktopKeys& owner;
    DesktopKeySignals* signals_;
    QString session;
    std::array<bool, kShortcuts.size()> held{};
    bool starting = false;
    bool running = false;
    const uint version = portal::version(kInterface);
};

bool DesktopKeys::supported() {
    static const bool result = portal::version(kInterface) > 0;
    return result;
}

DesktopKeys::DesktopKeys(QObject* parent) : QObject{parent}, impl_{std::make_unique<Impl>(*this)} {}

DesktopKeys::~DesktopKeys() {
    if (!impl_->session.isEmpty())
        impl_->signals_->close(impl_->session);
}

void DesktopKeys::start() {
    if (!impl_->starting && !impl_->running)
        impl_->create();
}

bool DesktopKeys::running() const { return impl_->running; }
bool DesktopKeys::configurable() const { return impl_->running && impl_->version >= 2; }

void DesktopKeys::configure() {
    if (!configurable())
        return;
    auto message = QDBusMessage::createMethodCall(portal::kService, portal::kPath, QLatin1StringView{kInterface},
                                                  QStringLiteral("ConfigureShortcuts"));
    message << QVariant::fromValue(QDBusObjectPath{impl_->session}) << portal::parentWindow() << QVariantMap{};
    QDBusConnection::sessionBus().asyncCall(message);
}

DesktopKeySignals::DesktopKeySignals(QObject* parent) : QObject{parent} {
    auto bus = QDBusConnection::sessionBus();
    const auto interface = QString::fromLatin1(kInterface);
    bus.connect(portal::kService, portal::kPath, interface, QStringLiteral("Activated"), this,
                SLOT(activated(QDBusObjectPath, QString, qulonglong, QVariantMap)));
    bus.connect(portal::kService, portal::kPath, interface, QStringLiteral("Deactivated"), this,
                SLOT(deactivated(QDBusObjectPath, QString, qulonglong, QVariantMap)));
    bus.connect(portal::kService, portal::kPath, interface, QStringLiteral("ShortcutsChanged"), this,
                SLOT(shortcutsChanged(QDBusMessage)));
}

void DesktopKeySignals::follow(const QString& session) {
    QDBusConnection::sessionBus().connect(portal::kService, session, QStringLiteral("org.freedesktop.portal.Session"),
                                          QStringLiteral("Closed"), this, SIGNAL(closed()));
}

void DesktopKeySignals::close(const QString& session) {
    auto bus = QDBusConnection::sessionBus();
    const auto interface = QStringLiteral("org.freedesktop.portal.Session");
    bus.disconnect(portal::kService, session, interface, QStringLiteral("Closed"), this, SIGNAL(closed()));
    bus.asyncCall(QDBusMessage::createMethodCall(portal::kService, session, interface, QStringLiteral("Close")));
}

void DesktopKeySignals::activated(const QDBusObjectPath& session, const QString& id, qulonglong, const QVariantMap&) {
    Q_EMIT used(session.path(), id, true);
}

void DesktopKeySignals::deactivated(const QDBusObjectPath& session, const QString& id, qulonglong, const QVariantMap&) {
    Q_EMIT used(session.path(), id, false);
}

void DesktopKeySignals::shortcutsChanged(const QDBusMessage& message) {
    if (message.arguments().size() >= 2)
        Q_EMIT changed(message.arguments().at(0).value<QDBusObjectPath>().path(),
                       message.arguments().at(1).value<QDBusArgument>());
}

}  // namespace openspeak::app

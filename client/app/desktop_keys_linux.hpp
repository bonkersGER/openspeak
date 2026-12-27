#pragma once

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QList>
#include <QObject>
#include <QVariant>

#include <utility>

namespace openspeak::app {

/// A name of ours for each key, and what the portal and we tell each other about it.
using PortalShortcuts = QList<std::pair<QString, QVariantMap>>;

/// What the portal tells about keys, as signals of Qt.
class DesktopKeySignals : public QObject {
    Q_OBJECT

public:
    explicit DesktopKeySignals(QObject* parent);
    void follow(const QString& session);
    void close(const QString& session);

public Q_SLOTS:
    void activated(const QDBusObjectPath& session, const QString& id, qulonglong time, const QVariantMap& options);
    void deactivated(const QDBusObjectPath& session, const QString& id, qulonglong time, const QVariantMap& options);
    void shortcutsChanged(const QDBusMessage& message);

Q_SIGNALS:
    void used(const QString& session, const QString& id, bool down);
    void changed(const QString& session, const QDBusArgument& shortcuts);
    void closed();
};

}  // namespace openspeak::app

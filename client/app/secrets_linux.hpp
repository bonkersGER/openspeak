#pragma once

#include <QByteArray>
#include <QDBusArgument>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QObject>
#include <QString>

namespace openspeak::app {

/// A secret as keyrings exchange it.
struct KeyringSecret {
    QDBusObjectPath session;
    QByteArray parameters;  ///< Empty in a session that does not encrypt once more.
    QByteArray value;
    QString contentType;
};
QDBusArgument& operator<<(QDBusArgument& argument, const KeyringSecret& secret);
const QDBusArgument& operator>>(const QDBusArgument& argument, KeyringSecret& secret);

/// Hears how a question of the keyring to the user ended.
class KeyringPrompt : public QObject {
    Q_OBJECT

public:
    bool finished = false;
    bool dismissed = false;

public Q_SLOTS:
    void completed(bool wasDismissed, const QDBusVariant&) {
        finished = true;
        dismissed = wasDismissed;
        Q_EMIT done();
    }

Q_SIGNALS:
    void done();
};

/// The parts of protect() and unprotect(), for tests.
QByteArray fetchKeyringKey();
QByteArray sealWith(const QByteArray& key, const QByteArray& plain);
QByteArray openWith(const QByteArray& key, const QByteArray& sealed);

}  // namespace openspeak::app

Q_DECLARE_METATYPE(openspeak::app::KeyringSecret)

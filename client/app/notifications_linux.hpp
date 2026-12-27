#pragma once

#include <QList>
#include <QObject>
#include <QString>

namespace openspeak::app {

/// Messages of the desktop, which every one shows, also those without a notification area.
/// See https://specifications.freedesktop.org/notification-spec/
class Notifications : public QObject {
    Q_OBJECT

public:
    explicit Notifications(QObject* parent = nullptr);

    /// Both are plain text, whoever has written them.
    void show(const QString& title, const QString& text);

Q_SIGNALS:
    /// A click on one of them.
    void clicked();

private Q_SLOTS:
    void invoked(uint id, const QString& action);
    void closed(uint id, uint reason);
    void allowed(uint id, const QString& token);

private:
    QList<uint> open_;     ///< Ours, as everybody hears of all.
    bool markup_ = true;   ///< Whether the desktop reads tags in the text, which most do.
    bool actions_ = true;  ///< Whether it tells about clicks.
};

}  // namespace openspeak::app

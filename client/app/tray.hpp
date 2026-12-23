#pragma once

#include <QMenu>
#include <QObject>
#include <QSystemTrayIcon>

namespace openspeak::app {

class Connection;

/// The icon in the notification area: shows whether we are heard and what we share, and turns
/// that on and off while the window is closed.
class Tray : public QObject {
    Q_OBJECT

public:
    explicit Tray(Connection& connection, QObject* parent = nullptr);

    /// Tests leave it out, as it would really appear.
    void show() { icon_.show(); }
    /// Tells something that nobody would see in the window, as it is closed or behind others.
    void tell(const QString& title, const QString& text);
    QMenu& menu() { return menu_; }
    QString toolTip() const { return icon_.toolTip(); }

Q_SIGNALS:
    void openRequested();
    void quitRequested();
    void told(const QString& title, const QString& text);
    /// A click on what was told last.
    void messageClicked();

private:
    void update();

    Connection& connection_;
    QMenu menu_;
    QAction* muted_;
    QAction* deafened_;
    QAction* stopSharing_;
    QAction* stopCamera_;
    QSystemTrayIcon icon_;  // After the menu, which it uses.
};

}  // namespace openspeak::app

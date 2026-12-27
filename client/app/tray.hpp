#pragma once

#include <QElapsedTimer>
#include <QMenu>
#include <QObject>
#include <QSystemTrayIcon>

namespace openspeak::app {

class Connection;
class Notifications;

/// The icon in the notification area: shows whether we are heard, right now as well, and what we
/// share, and turns that on and off while the window is closed.
class Tray : public QObject {
    Q_OBJECT

public:
    /// Whether others hear us right now, and whether only some of them.
    enum class Speech : std::uint8_t { None, Speaking, Whispering };

    explicit Tray(Connection& connection, QObject* parent = nullptr);

    /// Tests leave it out, as it would really appear.
    void show();
    /// To be called again and again while connected. Pauses between words are not shown.
    void setSpeech(Speech speech);
    /// Tells something that nobody would see in the window, as it is closed or behind others.
    void tell(const QString& title, const QString& text);
    QMenu& menu() { return menu_; }
    QString toolTip() const { return icon_.toolTip(); }
    QIcon currentIcon() const { return icon_.icon(); }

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
    Speech speech_ = Speech::None;  ///< As shown.
    QElapsedTimer lastHeard_;
    Notifications* notifications_ = nullptr;  ///< Linux: not every desktop has a place for the icon.
    QSystemTrayIcon icon_;  // After the menu, which it uses.
};

}  // namespace openspeak::app

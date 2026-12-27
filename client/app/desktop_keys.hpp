#pragma once

#include <QMap>
#include <QObject>
#include <QString>

#include <memory>

namespace openspeak::app {

/// What a key can do while any program is in front.
enum class KeyAction { Talk, Whisper, Priority, Mute, Deafen };

/// Keys that the desktop follows for us. Wayland does not show programs what goes to others; there,
/// the user gives OpenSpeak its keys in a window of the desktop, which then tells when they are
/// pressed and let go. Everywhere else KeyWatcher does it.
class DesktopKeys : public QObject {
    Q_OBJECT

public:
    /// Whether this desktop offers it.
    static bool supported();

    explicit DesktopKeys(QObject* parent = nullptr);
    ~DesktopKeys() override;

    /// Asks the desktop for the keys. The first time, it lets the user choose them. Does nothing
    /// while it has them already.
    void start();
    /// Whether the desktop has given us keys.
    bool running() const;
    /// Whether configure() can show the window again in which keys are chosen. Older desktops only
    /// have their own settings for that.
    bool configurable() const;
    void configure();
    /// How the desktop calls the key for this, or empty if there is none.
    QString trigger(KeyAction action) const { return triggers_.value(action); }

Q_SIGNALS:
    void changed(openspeak::app::KeyAction action, bool down);
    void triggersChanged();
    /// The desktop has given us no keys, or the user did not want any.
    void failed();

private:
    struct Impl;
    QMap<KeyAction, QString> triggers_;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak::app

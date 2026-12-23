#include "app/tray.hpp"

#include <QApplication>

#include "app/connection.hpp"
#include "app/icons.hpp"

namespace openspeak::app {

Tray::Tray(Connection& connection, QObject* parent) : QObject{parent}, connection_{connection} {
    auto* open = menu_.addAction(tr("Open OpenSpeak"), this, &Tray::openRequested);
    open->setObjectName("trayOpen");
    menu_.setDefaultAction(open);
    menu_.addSeparator();
    muted_ = menu_.addAction(tr("Microphone off"));
    muted_->setObjectName("trayMuted");
    deafened_ = menu_.addAction(tr("Sound off"));
    deafened_->setObjectName("trayDeafened");
    for (auto* action : {muted_, deafened_})
        action->setCheckable(true);
    // The same as the buttons in the window.
    connect(muted_, &QAction::triggered, this,
            [this] { connection_.setMuted(!connection_.muted() && !connection_.deafened()); });
    connect(deafened_, &QAction::triggered, this, [this] { connection_.setDeafened(!connection_.deafened()); });
    // Only there while there is something to stop.
    stopSharing_ = menu_.addAction(tr("Stop sharing your screen"), &connection_, &Connection::stopSharing);
    stopSharing_->setObjectName("trayStopSharing");
    stopCamera_ = menu_.addAction(tr("Turn your camera off"), &connection_, &Connection::stopCamera);
    stopCamera_->setObjectName("trayStopCamera");
    menu_.addSeparator();
    menu_.addAction(tr("Quit OpenSpeak"), this, &Tray::quitRequested)->setObjectName("trayQuit");

    icon_.setContextMenu(&menu_);
    connect(&icon_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
            Q_EMIT openRequested();
    });
    connect(&icon_, &QSystemTrayIcon::messageClicked, this, &Tray::messageClicked);
    connect(&connection_, &Connection::stateChanged, this, &Tray::update);
    connect(&connection_, &Connection::serverChanged, this, &Tray::update);
    connect(&connection_, &Connection::sharingChanged, this, &Tray::update);
    connect(&connection_, &Connection::cameraChanged, this, &Tray::update);
    update();
}

void Tray::tell(const QString& title, const QString& text) {
    // Windows has room for about this much.
    const auto shorten = [](const QString& whole, qsizetype most) {
        const auto line = whole.simplified();
        if (line.size() <= most)
            return line;
        auto start = line.left(most - 1);
        if (start.back().isHighSurrogate())
            start.chop(1);
        return start + u'…';
    };
    const auto shortTitle = shorten(title, 60), shortText = shorten(text, 200);
    if (icon_.isVisible())
        icon_.showMessage(shortTitle, shortText, QApplication::windowIcon());
    Q_EMIT told(shortTitle, shortText);
}

void Tray::update() {
    const auto state = connection_.state();
    const bool reconnecting = state == Connection::State::Reconnecting;
    const bool onServer = state == Connection::State::Online || reconnecting;
    const bool deafened = onServer && connection_.deafened();
    const bool muted = onServer && (connection_.muted() || deafened);
    for (auto* action : {muted_, deafened_})
        action->setEnabled(onServer);
    muted_->setChecked(muted);
    deafened_->setChecked(deafened);
    const bool sharing = connection_.sharing(), camera = connection_.cameraOn();
    stopSharing_->setVisible(sharing);
    stopCamera_->setVisible(camera);

    // The task bar has colors of its own, so one that can be seen on light and dark.
    static const QColor red{0xe5, 0x48, 0x4d};
    icon_.setIcon(deafened  ? icon(QStringLiteral("headphones-off"), red)
                  : muted   ? icon(QStringLiteral("microphone-off"), red)
                  : sharing ? icon(QStringLiteral("screen"), red)
                  : camera  ? icon(QStringLiteral("camera"), red)
                            : QApplication::windowIcon());
    auto text = QStringLiteral("OpenSpeak");
    if (onServer)
        // Windows cuts off long ones, and what follows is more important.
        text += QStringLiteral(" – ") + QString::fromStdString(connection_.server().serverName).left(50);
    if (reconnecting)
        text += u'\n' + tr("Connection lost, trying again");
    else if (deafened)
        text += u'\n' + tr("Sound and microphone are off");
    else if (muted)
        text += u'\n' + tr("Your microphone is off");
    if (sharing && camera)
        text += u'\n' + tr("Your screen and camera are shared");
    else if (sharing)
        text += u'\n' + tr("Your screen is shared");
    else if (camera)
        text += u'\n' + tr("Your camera is on");
    // This is called for everything that happens on the server.
    if (icon_.toolTip() != text)
        icon_.setToolTip(text);
}

}  // namespace openspeak::app

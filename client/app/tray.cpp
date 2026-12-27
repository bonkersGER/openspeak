#include "app/tray.hpp"

#include <QApplication>
#include <QHash>
#include <QPainter>

#include <algorithm>
#include <utility>

#include "app/connection.hpp"
#include "app/icons.hpp"
#ifndef Q_OS_WIN
#include "app/notifications_linux.hpp"
#endif

namespace openspeak::app {
namespace {

/// How long somebody still counts as speaking, so that the frame does not flicker between words.
constexpr qint64 kPauseMs = 300;

// The task bar has colors of its own, so these can be seen on light and dark.
constexpr QColor kOff{0xe5, 0x48, 0x4d};
constexpr QColor kSpeaking{0x3d, 0xe0, 0x8a};
constexpr QColor kWhispering{0xa9, 0x7d, 0xff};

/// The icon with a frame, which lies over its edge or, with `apart`, around it.
QIcon framed(const QIcon& inside, const QColor& color, bool apart) {
    static QHash<std::pair<qint64, QRgb>, QIcon> cache;
    auto& result = cache[{inside.cacheKey(), color.rgb()}];
    if (!result.isNull())
        return result;
    for (const int size : {16, 20, 24, 32, 40, 48}) {
        QPixmap pixmap{size, size};
        pixmap.fill(Qt::transparent);
        QPainter painter{&pixmap};
        painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        const double width = std::max(2.0, size / 8.0), room = apart ? width : 0;
        const auto symbol = inside.pixmap(QSize{size, size}, 1.0);
        painter.drawPixmap(QRectF{room, room, size - 2 * room, size - 2 * room}, symbol, symbol.rect());
        painter.setPen(QPen{color, width});
        painter.drawRoundedRect(QRectF{width / 2, width / 2, size - width, size - width}, size * 0.22, size * 0.22);
        painter.end();
        result.addPixmap(pixmap);
    }
    return result;
}

}  // namespace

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

void Tray::show() {
    icon_.show();
#ifndef Q_OS_WIN
    notifications_ = new Notifications{this};
    connect(notifications_, &Notifications::clicked, this, &Tray::messageClicked);
#endif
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
#ifndef Q_OS_WIN
    if (notifications_)
        notifications_->show(shortTitle, shortText);
#else
    if (icon_.isVisible())
        icon_.showMessage(shortTitle, shortText, QApplication::windowIcon());
#endif
    Q_EMIT told(shortTitle, shortText);
}

void Tray::setSpeech(Speech speech) {
    if (speech != Speech::None)
        lastHeard_.start();
    else if (speech_ != Speech::None && !lastHeard_.hasExpired(kPauseMs))
        return;
    if (speech_ == speech)
        return;
    speech_ = speech;
    update();
}

void Tray::update() {
    const auto state = connection_.state();
    const bool reconnecting = state == Connection::State::Reconnecting;
    const bool onServer = state == Connection::State::Online || reconnecting;
    const bool deafened = onServer && connection_.deafened();
    const bool muted = onServer && (connection_.muted() || deafened);
    // Nobody hears us then, also not the rest of what was said last.
    if (muted || state != Connection::State::Online)
        speech_ = Speech::None;
    for (auto* action : {muted_, deafened_})
        action->setEnabled(onServer);
    muted_->setChecked(muted);
    deafened_->setChecked(deafened);
    const bool sharing = connection_.sharing(), camera = connection_.cameraOn();
    stopSharing_->setVisible(sharing);
    stopCamera_->setVisible(camera);

    auto symbol = deafened  ? icon(QStringLiteral("headphones-off"), kOff)
                  : muted   ? icon(QStringLiteral("microphone-off"), kOff)
                  : sharing ? icon(QStringLiteral("screen"), kOff)
                  : camera  ? icon(QStringLiteral("camera"), kOff)
                            : QApplication::windowIcon();
    if (speech_ != Speech::None)
        symbol = framed(symbol, speech_ == Speech::Whispering ? kWhispering : kSpeaking, sharing || camera);
    // This is called for everything that happens on the server.
    if (icon_.icon().cacheKey() != symbol.cacheKey())
        icon_.setIcon(symbol);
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
    else if (speech_ != Speech::None)
        text += u'\n' + (speech_ == Speech::Whispering ? tr("You are whispering") : tr("You are speaking"));
    if (sharing && camera)
        text += u'\n' + tr("Your screen and camera are shared");
    else if (sharing)
        text += u'\n' + tr("Your screen is shared");
    else if (camera)
        text += u'\n' + tr("Your camera is on");
    if (icon_.toolTip() != text)
        icon_.setToolTip(text);
}

}  // namespace openspeak::app

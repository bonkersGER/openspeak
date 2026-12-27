#include "app/remote_control.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QPointer>
#include <QTimer>

#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "core/log.hpp"

namespace openspeak::app {

namespace {

/// Whoever does not read what we send is let go once this much waits.
constexpr qint64 kUnread = 64 * 1024;

QString word(bool on) { return on ? QStringLiteral("on") : QStringLiteral("off"); }

QByteArray line(const QJsonObject& message) {
    return QJsonDocument{message}.toJson(QJsonDocument::Compact) + '\n';
}

}  // namespace

RemoteControl::RemoteControl(Handler handler, QObject* parent) : QObject{parent}, handler_{std::move(handler)} {
    // Nobody else on this computer, and nobody from the network.
    server_.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&server_, &QLocalServer::newConnection, this, &RemoteControl::accept);
}

RemoteControl::~RemoteControl() {
    // Closing them would report back to us.
    for (auto* socket : server_.findChildren<QLocalSocket*>())
        socket->disconnect(this);
    server_.close();
#ifdef Q_OS_WIN
    if (taken_)
        CloseHandle(taken_);
#endif
}

bool RemoteControl::listen(const QString& name) {
    if (server_.listen(name))
        return true;
    log::warning("no remote control: " + server_.errorString().toStdString());
    return false;
}

void RemoteControl::listenWhenFree(const QString& name, std::chrono::milliseconds retry) {
#ifdef Q_OS_WIN
    // Exists as long as somebody has it open, also after a crash of theirs.
    const auto path = QStringLiteral("Global\\") + name;
    const auto mutex = CreateMutexW(nullptr, FALSE, reinterpret_cast<const wchar_t*>(path.utf16()));
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex)
            CloseHandle(mutex);
        QTimer::singleShot(retry, this, [this, name, retry] { listenWhenFree(name, retry); });
        return;
    }
    taken_ = mutex;
#else
    (void)retry;
#endif
    listen(name);
}

void RemoteControl::setAllowed(std::optional<bool> allowed) {
    if (std::exchange(allowed_, allowed) != allowed)
        tellState();
}

void RemoteControl::setState(const State& state) {
    if (std::exchange(state_, state) != state && allowed_.value_or(false))
        tellState();
}

void RemoteControl::accept() {
    while (auto* socket = server_.nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        if (server_.findChildren<QLocalSocket*>().size() > kConnections) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        socket->setReadBufferSize(kLine);
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { read(socket); });
        log::info("remote control connected");
        send(socket, stateLine());
        if (!allowed_)
            Q_EMIT permissionWanted();
        read(socket);
    }
}

void RemoteControl::read(QLocalSocket* socket) {
    // What is done may take a while and handle events, in which the socket may go.
    const QPointer<QLocalSocket> there{socket};
    while (there && socket->canReadLine())
        answer(socket, socket->readLine(kLine + 1));
    if (there && socket->bytesAvailable() >= kLine) {
        log::warning("remote control: a line is too long");
        socket->abort();
    }
}

void RemoteControl::answer(QLocalSocket* socket, const QByteArray& text) {
    if (text.trimmed().isEmpty())
        return;
    const auto message = QJsonDocument::fromJson(text).object();
    const auto what = message.value(QLatin1StringView{"do"}).toString();
    const auto to = message.value(QLatin1StringView{"to"}).toString();
    const auto id = message.value(QLatin1StringView{"id"});
    const QPointer<QLocalSocket> there{socket};
    const auto reason = allowed_.value_or(false) ? handler_(what, to) : QStringLiteral("not-allowed");
    if (!there)
        return;
    QJsonObject result{{QStringLiteral("event"), reason.isEmpty() ? QStringLiteral("done") : QStringLiteral("refused")}};
    // To tell apart the answers; only what is short is given back.
    if (id.isDouble())
        result.insert(QStringLiteral("id"), id);
    if (!reason.isEmpty())
        result.insert(QStringLiteral("reason"), reason);
    send(socket, line(result));
}

void RemoteControl::send(QLocalSocket* socket, const QByteArray& text) {
    if (socket->state() != QLocalSocket::ConnectedState)
        return;
    if (socket->bytesToWrite() > kUnread) {
        socket->abort();
        return;
    }
    socket->write(text);
    socket->flush();
}

void RemoteControl::tellState() {
    const auto text = stateLine();
    for (auto* socket : server_.findChildren<QLocalSocket*>())
        send(socket, text);
}

QByteArray RemoteControl::stateLine() const {
    const bool allowed = allowed_.value_or(false);
    // Whoever may not control us learns nothing, either.
    const auto state = allowed ? state_ : State{};
    return line({{QStringLiteral("event"), QStringLiteral("state")},
                 {QStringLiteral("version"), QStringLiteral(OPENSPEAK_VERSION)},
                 {QStringLiteral("allowed"), allowed},
                 {QStringLiteral("connected"), state.connected},
                 {QStringLiteral("microphone"), word(state.microphone)},
                 {QStringLiteral("sound"), word(state.sound)},
                 {QStringLiteral("camera"), word(state.camera)},
                 {QStringLiteral("share"), word(state.share)},
                 {QStringLiteral("may"), QJsonObject{{QStringLiteral("camera"), state.mayCamera},
                                                     {QStringLiteral("share"), state.mayShare}}}});
}

}  // namespace openspeak::app

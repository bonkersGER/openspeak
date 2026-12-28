#include "app/server_finder.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QUdpSocket>
#include <QUuid>

#include <algorithm>
#include <utility>

#include "core/log.hpp"

namespace openspeak::app {
namespace {

/// Servers give no answer to anything shorter, see docs/protocol.md.
constexpr int kQuestionBytes = 512;
constexpr int kAnswerBytes = 2048;
constexpr int kNameLength = 32;
constexpr int kMostPeople = 9999;

/// The addresses of this computer, each with the one that reaches everybody in the same network.
std::map<QString, QHostAddress> networks() {
    std::map<QString, QHostAddress> found;
    for (const auto& card : QNetworkInterface::allInterfaces()) {
        const auto flags = card.flags();
        if (!flags.testFlags(QNetworkInterface::IsUp | QNetworkInterface::IsRunning) ||
            flags.testFlag(QNetworkInterface::IsLoopBack) || !flags.testFlag(QNetworkInterface::CanBroadcast))
            continue;
        for (const auto& entry : card.addressEntries()) {
            const auto bits = entry.prefixLength();
            // Smaller networks, such as those of some VPNs, have no address for everybody.
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol || bits < 1 || bits > 30)
                continue;
            found[entry.ip().toString()] = QHostAddress{entry.ip().toIPv4Address() | (~quint32{0} >> bits)};
        }
    }
    return found;
}

/// `from` is where the answer shall go: a server in Docker does not see who asks.
QByteArray question(const QString& id, const QString& from) {
    QJsonObject question{{"openspeak", "find"}, {"id", id}, {"reply_to", from}, {"padding", ""}};
    const auto bare = QJsonDocument{question}.toJson(QJsonDocument::Compact).size();
    question["padding"] = QString(kQuestionBytes - bare, u'x');
    return QJsonDocument{question}.toJson(QJsonDocument::Compact);
}

/// A name as others may see it: on one line, and without marks that change how the rest is shown.
QString cleaned(const QString& name) {
    QString clean;
    for (const auto c : name)
        if (c.category() != QChar::Other_Format)
            clean += c.category() == QChar::Other_Control ? u' ' : c;
    return clean.simplified().left(kNameLength);
}

}  // namespace

ServerFinder::ServerFinder(QObject* parent) : QObject{parent} {
    timer_.setInterval(std::chrono::seconds{3});
    connect(&timer_, &QTimer::timeout, this, &ServerFinder::ask);
}

ServerFinder::~ServerFinder() = default;

void ServerFinder::askOnly(const QHostAddress& address, quint16 port, std::chrono::milliseconds every,
                           std::chrono::milliseconds silent) {
    only_ = address;
    port_ = port;
    silent_ = silent;
    timer_.setInterval(every);
}

void ServerFinder::start() {
    if (timer_.isActive())
        return;
    id_ = QUuid::createUuid().toString(QUuid::Id128);
    timer_.start();
    ask();
}

void ServerFinder::stop() {
    timer_.stop();
    sockets_.clear();
    seen_.clear();
    update();
}

void ServerFinder::ask() {
    // Every time, as cables and wireless networks come and go.
    const auto places = only_.isNull() ? networks() : std::map<QString, QHostAddress>{{only_.toString(), only_}};
    std::erase_if(sockets_, [&](const auto& s) { return !places.contains(s.first); });
    for (const auto& [own, everybody] : places) {
        auto& socket = sockets_[own];
        if (!socket) {
            socket = std::make_unique<QUdpSocket>();
            connect(socket.get(), &QUdpSocket::readyRead, this, [this, s = socket.get()] { receive(*s); });
            if (!socket->bind(QHostAddress{own}, 0))
                log::info("cannot look for servers from " + own.toStdString() + ": " +
                          socket->errorString().toStdString());
        }
        if (socket->state() == QAbstractSocket::BoundState)
            socket->writeDatagram(question(id_, own + u':' + QString::number(socket->localPort())), everybody, port_);
    }
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(seen_, [&](const auto& s) { return now - s.second.last > silent_; });
    update();
}

void ServerFinder::receive(QUdpSocket& socket) {
    while (socket.hasPendingDatagrams()) {
        QByteArray answer{kAnswerBytes, Qt::Uninitialized};
        QHostAddress from;
        const auto size = socket.readDatagram(answer.data(), answer.size(), &from);
        // Windows reports here if nobody listened where we asked.
        if (size < 0)
            break;
        answer.truncate(size);
        take(answer, from);
    }
    update();
}

void ServerFinder::take(const QByteArray& answer, const QHostAddress& from) {
    const auto said = QJsonDocument::fromJson(answer).object();
    const auto port = said["port"].toInt();
    if (said["openspeak"].toString() != QStringLiteral("here") || said["id"].toString() != id_ || port < 1 ||
        port > 65535)
        return;
    auto host = from.toString();
    if (port != kPort)
        host += u':' + QString::number(port);
    const auto key = said["key"].toString();
    const bool own = sockets_.contains(from.toString());
    // A server on this computer answers from each of its networks. Others could only pretend to be
    // the same one, and must not hide it.
    const bool twice = own && std::ranges::any_of(seen_, [&](const auto& s) {
        return s.second.own && s.second.key == key && s.first != host;
    });
    if (twice || (!seen_.contains(host) && seen_.size() >= kMost))
        return;
    const FoundServer server{cleaned(said["name"].toString()), {host, true, {}},
                             std::clamp(said["people"].toInt(), 0, kMostPeople)};
    seen_[host] = {server, key, own, std::chrono::steady_clock::now()};
}

void ServerFinder::update() {
    QList<FoundServer> now;
    for (const auto& [host, seen] : seen_)
        now << seen.server;
    std::ranges::stable_sort(now, [](const FoundServer& a, const FoundServer& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    if (now == found_)
        return;
    found_ = std::move(now);
    Q_EMIT changed();
}

}  // namespace openspeak::app

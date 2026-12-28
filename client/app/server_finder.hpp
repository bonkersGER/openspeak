#pragma once

#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>
#include <map>
#include <memory>

#include "app/settings.hpp"

class QUdpSocket;

namespace openspeak::app {

/// A server that has answered in the local network. Anybody there can claim to be one, so this is
/// no reason to trust it: the first connection asks for that as with an address typed in.
struct FoundServer {
    QString name;  ///< What it calls itself; may be empty.
    ServerAddress address;
    int people = 0;  ///< How many are connected.
    bool operator==(const FoundServer& other) const {
        return name == other.name && address.host == other.address.host && people == other.people;
    }
};

/// Asks every network this computer is in for servers, again and again. See "Finding servers" in
/// docs/protocol.md.
class ServerFinder : public QObject {
    Q_OBJECT

public:
    static constexpr quint16 kPort = 9870;
    static constexpr int kMost = 20;  ///< Servers shown at once.

    explicit ServerFinder(QObject* parent = nullptr);
    ~ServerFinder() override;

    /// Asks only there, or every network if `address` is null, this often, and forgets servers that
    /// are silent for that long. For tests.
    void askOnly(const QHostAddress& address, quint16 port, std::chrono::milliseconds every,
                 std::chrono::milliseconds silent);
    void start();
    /// Also forgets what was found.
    void stop();
    /// By name.
    const QList<FoundServer>& found() const { return found_; }

Q_SIGNALS:
    void changed();

private:
    struct Seen {
        FoundServer server;
        QString key;       ///< Of its certificate, as it says itself.
        bool own = false;  ///< On this computer.
        std::chrono::steady_clock::time_point last;
    };

    void ask();
    void receive(QUdpSocket& socket);
    void take(const QByteArray& answer, const QHostAddress& from);
    void update();

    QTimer timer_;
    std::chrono::milliseconds silent_{std::chrono::seconds{10}};
    QHostAddress only_;  ///< Null for every network.
    quint16 port_ = kPort;
    QString id_;  ///< Answers repeat it.
    /// One for each address of this computer: otherwise only one of its networks would be asked.
    std::map<QString, std::unique_ptr<QUdpSocket>> sockets_;
    std::map<QString, Seen> seen_;  ///< By address.
    QList<FoundServer> found_;
};

}  // namespace openspeak::app

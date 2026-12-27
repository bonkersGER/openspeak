#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "app/theme.hpp"
#include "core/voice_gate.hpp"
#include "core/voice_processor.hpp"

namespace openspeak::app {

struct ServerAddress {
    QString host;  ///< "name", "name:port" or "[ipv6]:port"
    /// Only this computer may be reached without encryption, for tests and tools.
    bool encrypted = true;
    /// From a link: the key of the certificate to trust, see trustCertificate(). Not kept.
    QString fingerprint;

    /// Returns an empty string if the host makes no sense.
    QString url() const;
    /// Whether the connection never leaves this computer.
    bool isLocal() const;
    /// Whether both lead to the same server, whatever the spelling.
    bool sameServer(const ServerAddress& other) const;
};

/// A server in the list on the connect page.
struct SavedServer {
    QString name;  ///< Chosen by the user; empty to show the address.
    ServerAddress address;
    bool favorite = false;  ///< Kept; the others are the last ones used.
    QString serverName;     ///< What the server calls itself, as of the last connection.
    QString nickname;       ///< Used there the last time.
    std::optional<std::uint32_t> channel;  ///< The one last chosen there.
    QByteArray password;    ///< Of the server, from protect(); empty unless the user wants it kept.
    /// Of its channels, from protect(), as far as the user wants them kept.
    std::map<std::uint32_t, QByteArray> channelPasswords;

    /// The name the user chose, else the server's own; empty if there is neither.
    QString label() const { return name.isEmpty() ? serverName : name; }
    /// "Name (address)", or only the address while there is no name.
    QString title() const {
        const auto shown = label();
        return shown.isEmpty() ? address.host : shown + QStringLiteral(" (") + address.host + u')';
    }
};

/// The server a link such as "openspeak://voice.example.org:9870#key" leads to, or nothing if it
/// leads nowhere sensible. After "#" may come the key of its certificate. A server already in
/// `known` keeps how it is reached; others are encrypted unless the link says "?tls=0", which only
/// counts on this computer.
std::optional<ServerAddress> serverOfLink(const QString& link, const QList<SavedServer>& known);
/// Such a link. It brings `certificate` along if that is a key; others need none.
QString linkTo(const ServerAddress& server, const QString& certificate);

/// The certificate trusted for a server, as Session::Config::trustedKey takes it; empty for none.
QString trustedCertificate(const ServerAddress& server);
void trustCertificate(const ServerAddress& server, const QString& certificate);

/// Where servers were met before, as Session::Config::knownServers takes it.
std::map<std::string, std::set<std::string>> knownServers();
/// Notes that the server with this id was met at a URL, or with the key of a certificate.
void rememberServer(const std::string& id, const std::vector<std::string>& places);

/// What the user chose, remembered between runs. Passwords of servers only if asked to.
struct Settings {
    ServerAddress server;
    QString nickname;

    QString microphone;  ///< Device name; empty for the system default.
    QString speaker;
    int microphonePercent = 100;
    int speakerPercent = 100;

    VoiceGate::Settings gate;
    int pushToTalkCode = 0;  ///< 0 if none was chosen.
    QString pushToTalkName;
    int whisperCode = 0;
    QString whisperName;
    /// Speak with priority, if the server allows it. 0 if none.
    int priorityCode = 0;
    QString priorityName;
    /// Turn the microphone or all sound off and on again, in every program. 0 if none.
    int muteCode = 0;
    QString muteName;
    int deafenCode = 0;
    QString deafenName;
    VoiceProcessor::Settings processing;
    /// Speakers heard at the same time: 8, 12 or 16. Takes effect at the next connection.
    int slots = 12;
    int awayMinutes = 10;  ///< Without keyboard and mouse; 0 for never.
    int uploads = 3;       ///< Files that go out at once; the others wait.
    int downloads = 3;     ///< Files that come in at once.
    bool checkUpdates = true;
    bool installUpdates = false;  ///< Downloaded updates are installed on quitting, unasked.
    QString skippedVersion;  ///< Not offered again.
    QDateTime lastUpdateCheck;  ///< The last one that got an answer; invalid if there was none.
    bool closeToTray = false;     ///< Closing the window leaves OpenSpeak running.
    bool connectAtStart = false;  ///< To the server used last.
    /// Whether a Stream Deck may press our buttons, see RemoteControl; nothing until asked.
    std::optional<bool> remoteControl;
    /// The desktop has given us keys before, see DesktopKeys. Only then is it asked without the user
    /// having wanted a key just now.
    bool desktopKeys = false;

    /// Short sounds for what happens, at this share of the output volume; 0 for none.
    int soundPercent = 50;
    bool soundConnection = true;  ///< Connected, connection lost, disconnected.
    bool soundPeople = true;      ///< Somebody connects to the server or leaves it.
    bool soundChannel = true;     ///< Somebody comes into our channel or leaves it, or we go elsewhere.
    bool soundMessages = true;    ///< A message from somebody else.
    bool soundMute = true;        ///< Microphone or sound turned off or on.

    /// What Windows shows when a private message comes or somebody names us, while the window is
    /// not in front: nothing, who wrote, or the message as well.
    enum class Notify { Off, Who, Message };
    Notify notify = Notify::Message;

    Theme theme = Theme::System;
    /// Everything in the window, in percent; takes effect at the next start.
    int scalePercent = 100;
    /// Text, in percent of the system's size; takes effect at once.
    int textPercent = 100;
    /// The buttons at the bottom of the window with texts, as far as there is room, or only symbols.
    bool buttonTexts = true;
    /// Several watched screens side by side in one window, or each in its own.
    bool screensTogether = true;
    /// Shared screens are encoded in H.264 on the graphics card when it can, and all who
    /// watch can show it; otherwise in VP9 on the processor.
    bool screenHardware = true;
    /// The webcam to use; empty for the system's default.
    QString cameraDevice;
    /// How the own camera picture is turned, clockwise: 0, 90, 180 or 270 degrees; then
    /// mirrored left to right if wanted. Everybody sees it like that.
    int cameraDegrees = 0;
    bool cameraMirror = false;
    /// Where the webcam of somebody sharing a screen is drawn over it.
    enum class Corner { TopLeft, TopRight, BottomLeft, BottomRight };
    Corner pipCorner = Corner::BottomRight;
    bool pipLarge = false;
    bool pipHidden = false;

    /// Favorites first, then those used last.
    QList<SavedServer> servers;
    static constexpr int kRecentServers = 10;
    /// Puts the server at the top of those used last, or updates its favorite.
    void remember(const ServerAddress& address);
    /// The entry of a server in the list, or null.
    SavedServer* saved(const ServerAddress& address);
    /// Notes what a server in the list calls itself; true if that is new.
    bool nameServer(const ServerAddress& address, const QString& serverName);

    static Settings load();
    void save() const;
};

}  // namespace openspeak::app

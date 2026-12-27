#include "app/settings.hpp"

#include <QHostAddress>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>

#include "core/key_watcher.hpp"

namespace openspeak::app {
namespace {

constexpr int kDefaultPort = 9870;

QUrl parse(const ServerAddress& address) {
    const auto text = address.host.trimmed();
    if (text.isEmpty() || text.contains(u'/') || text.contains(u'@') || text.contains(u' '))
        return {};
    QUrl url{(address.encrypted ? QStringLiteral("wss://") : QStringLiteral("ws://")) + text +
                 QStringLiteral("/ws"),
             QUrl::StrictMode};
    if (!url.isValid() || url.host().isEmpty() || !url.query().isEmpty() || url.hasFragment())
        return {};
    if (url.port() == -1)
        url.setPort(kDefaultPort);
    // Everything else is encrypted, also servers saved before that was so.
    const auto host = url.host();
    if (host != QStringLiteral("localhost") && !QHostAddress{host}.isLoopback())
        url.setScheme(QStringLiteral("wss"));
    return url;
}

bool isFingerprint(const QString& text) {
    return text.size() == 43 && std::ranges::all_of(text, [](QChar c) {
               return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') ||
                      c == u'-' || c == u'_';
           });
}

/// Where certificates are kept: by server, whatever the spelling of its address.
QString certificateKey(const ServerAddress& server) {
    const auto url = parse(server);
    if (url.isEmpty())
        return {};
    // Slashes would make groups, and colons are fine.
    return QStringLiteral("certificates/") +
           (url.host().toLower() + u':' + QString::number(url.port())).replace(u'/', u'_');
}

}  // namespace

QString ServerAddress::url() const {
    return parse(*this).toString(QUrl::FullyEncoded);
}

bool ServerAddress::sameServer(const ServerAddress& other) const {
    auto a = parse(*this), b = parse(other);
    a.setScheme(QStringLiteral("ws"));
    b.setScheme(QStringLiteral("ws"));
    return !a.isEmpty() && a.toString().compare(b.toString(), Qt::CaseInsensitive) == 0;
}

std::optional<ServerAddress> serverOfLink(const QString& link, const QList<SavedServer>& known) {
    const QUrl url{link.trimmed(), QUrl::StrictMode};
    // Browsers may add a slash at the end. After "#" comes the key of the certificate.
    if (!url.isValid() || url.scheme().compare(QStringLiteral("openspeak"), Qt::CaseInsensitive) != 0 ||
        url.host().isEmpty() || !url.userInfo().isEmpty() || (!url.path().isEmpty() && url.path() != u'/'))
        return std::nullopt;
    const QUrlQuery query{url};
    for (const auto& [key, value] : query.queryItems())
        if (key != QStringLiteral("tls") || (value != u'0' && value != u'1'))
            return std::nullopt;
    auto host = url.host(QUrl::FullyEncoded);
    if (host.contains(u':'))
        host = u'[' + host + u']';
    if (url.port() != -1)
        host += u':' + QString::number(url.port());
    ServerAddress address{host, query.queryItemValue(QStringLiteral("tls")) != u'0', {}};
    if (address.url().isEmpty())
        return std::nullopt;
    // Other things may follow later versions.
    const auto fingerprint = url.fragment(QUrl::FullyEncoded);
    const auto same = std::ranges::find_if(known, [&](const SavedServer& s) { return s.address.sameServer(address); });
    if (same != known.end() && !query.hasQueryItem(QStringLiteral("tls")))
        address = same->address;
    if (isFingerprint(fingerprint))
        address.fingerprint = fingerprint;
    return address;
}

QString linkTo(const ServerAddress& server, const QString& certificate) {
    auto url = parse(server);
    if (url.isEmpty())
        return {};
    if (url.scheme() == QStringLiteral("ws"))
        url.setQuery(QStringLiteral("tls=0"));
    url.setScheme(QStringLiteral("openspeak"));
    url.setPath({});
    if (isFingerprint(certificate))
        url.setFragment(certificate);
    return url.toString(QUrl::FullyEncoded);
}

QString trustedCertificate(const ServerAddress& server) {
    const auto key = certificateKey(server);
    return key.isEmpty() ? QString{} : QSettings{}.value(key).toString();
}

void trustCertificate(const ServerAddress& server, const QString& certificate) {
    const auto key = certificateKey(server);
    if (!key.isEmpty() && !certificate.isEmpty())
        QSettings{}.setValue(key, certificate);
}

std::map<std::string, std::set<std::string>> knownServers() {
    std::map<std::string, std::set<std::string>> known;
    QSettings store;
    store.beginGroup(QStringLiteral("identities"));
    for (const auto& id : store.childKeys())
        for (const auto& place : store.value(id).toStringList())
            known[id.toStdString()].insert(place.toStdString());
    return known;
}

void rememberServer(const std::string& id, const std::vector<std::string>& places) {
    // Every server makes up 16 random bytes for itself. Others cannot be a server worth
    // pretending to be, and would not do as names of settings.
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != std::string::npos)
        return;
    // Certificates of authorities get a new key every few months.
    constexpr qsizetype kPlaces = 20;
    QSettings store;
    const auto key = QStringLiteral("identities/") + QString::fromStdString(id);
    const auto before = store.value(key).toStringList();
    auto now = before;
    for (const auto& place : places)
        if (const auto text = QString::fromStdString(place); !text.isEmpty() && !now.contains(text))
            now.append(text);
    while (now.size() > kPlaces)
        now.removeFirst();
    if (now != before)
        store.setValue(key, now);
}

bool ServerAddress::isLocal() const {
    const auto name = parse(*this).host();
    return name == QStringLiteral("localhost") || QHostAddress{name}.isLoopback();
}

Settings Settings::load() {
    QSettings store;
    Settings s;
    const auto text = [&](const char* key, const QString& fallback = {}) {
        return store.value(QLatin1StringView{key}, fallback).toString();
    };
    const auto flag = [&](const char* key, bool fallback) {
        return store.value(QLatin1StringView{key}, fallback).toBool();
    };
    const auto number = [&](const char* key, int fallback, int low, int high) {
        return std::clamp(store.value(QLatin1StringView{key}, fallback).toInt(), low, high);
    };
    s.server.host = text("server/host");
    s.server.encrypted = flag("server/encrypted", true);
    s.nickname = text("nickname");
    s.microphone = text("audio/microphone");
    s.speaker = text("audio/speaker");
    s.microphonePercent = number("audio/microphonePercent", 100, 0, 200);
    s.speakerPercent = number("audio/speakerPercent", 100, 0, 200);
    s.gate.mode = static_cast<TransmitMode>(
        number("transmit/mode", static_cast<int>(s.gate.mode), 0, 2));
    s.gate.thresholdDb = static_cast<float>(number("transmit/thresholdDb", -45, -70, -10));
    s.pushToTalkCode = number("transmit/keyCode", KeyWatcher::codeOf("F8").value_or(0), 0, 0xffff);
    s.pushToTalkName = text("transmit/keyName", QStringLiteral("F8"));
    s.whisperCode = number("whisper/keyCode", KeyWatcher::codeOf("F9").value_or(0), 0, 0xffff);
    s.whisperName = text("whisper/keyName", QStringLiteral("F9"));
    s.priorityCode = number("priority/keyCode", 0, 0, 0xffff);
    s.priorityName = text("priority/keyName");
    s.processing.echoCancellation = flag("processing/echo", true);
    s.processing.noiseSuppression = flag("processing/noise", true);
    s.processing.automaticGain = flag("processing/gain", true);
    s.slots = number("voice/slots", s.slots, 8, 16) / 4 * 4;
    s.awayMinutes = number("away/minutes", s.awayMinutes, 0, 240);
    s.uploads = number("files/uploads", s.uploads, 1, 10);
    s.downloads = number("files/downloads", s.downloads, 1, 10);
    s.checkUpdates = flag("updates/check", true);
    s.installUpdates = flag("updates/install", false);
    s.skippedVersion = text("updates/skipped", QString{});
    s.lastUpdateCheck = QDateTime::fromString(text("updates/checked"), Qt::ISODate);
    s.closeToTray = flag("window/closeToTray", false);
    s.connectAtStart = flag("server/connectAtStart", false);
    if (store.contains(QStringLiteral("remote/allowed")))
        s.remoteControl = flag("remote/allowed", false);
    s.desktopKeys = flag("keys/desktop", false);
    s.muteCode = number("keys/muteCode", 0, 0, 0xffff);
    s.muteName = text("keys/muteName");
    s.deafenCode = number("keys/deafenCode", 0, 0, 0xffff);
    s.deafenName = text("keys/deafenName");
    s.soundPercent = number("sounds/percent", s.soundPercent, 0, 100);
    s.soundConnection = flag("sounds/connection", true);
    s.soundPeople = flag("sounds/people", true);
    s.soundChannel = flag("sounds/channel", true);
    s.soundMessages = flag("sounds/messages", true);
    s.soundMute = flag("sounds/mute", true);
    s.notify = static_cast<Notify>(number("notify/messages", static_cast<int>(s.notify), 0, 2));
    s.theme = static_cast<Theme>(number("view/theme", 0, 0, static_cast<int>(Theme::TealLight)));
    s.scalePercent = number("view/scalePercent", 100, 50, 300);
    s.textPercent = number("view/textPercent", 100, 50, 300);
    s.buttonTexts = flag("view/buttonTexts", true);
    s.screensTogether = flag("view/screensTogether", true);
    s.screenHardware = flag("screen/hardware", true);
    s.cameraDevice = text("camera/device");
    s.cameraDegrees = number("camera/degrees", 0, 0, 270) / 90 * 90;
    s.cameraMirror = flag("camera/mirror", false);
    s.pipCorner = static_cast<Corner>(number("camera/corner", static_cast<int>(Corner::BottomRight), 0, 3));
    s.pipLarge = flag("camera/large", false);
    s.pipHidden = flag("camera/hidden", false);

    auto& reader = store;
    const int count = reader.beginReadArray(QStringLiteral("servers"));
    for (int i = 0; i < count; ++i) {
        reader.setArrayIndex(i);
        SavedServer server;
        server.name = reader.value(QStringLiteral("name")).toString();
        server.address.host = reader.value(QStringLiteral("host")).toString().trimmed();
        server.address.encrypted = reader.value(QStringLiteral("encrypted"), true).toBool();
        server.favorite = reader.value(QStringLiteral("favorite"), false).toBool();
        server.serverName = reader.value(QStringLiteral("serverName")).toString();
        server.nickname = reader.value(QStringLiteral("nickname")).toString();
        if (const auto channel = reader.value(QStringLiteral("channel")); channel.isValid())
            server.channel = channel.toUInt();
        server.password = QByteArray::fromBase64(reader.value(QStringLiteral("password")).toByteArray());
        reader.beginGroup(QStringLiteral("channelPasswords"));
        for (const auto& id : reader.childKeys())
            server.channelPasswords[id.toUInt()] = QByteArray::fromBase64(reader.value(id).toByteArray());
        reader.endGroup();
        if (!server.address.host.isEmpty())
            s.servers.append(server);
    }
    reader.endArray();
    // Those who used OpenSpeak before the list existed find their server in it.
    if (s.servers.isEmpty() && !s.server.host.isEmpty())
        s.remember(s.server);
    return s;
}

void Settings::save() const {
    QSettings store;
    const auto set = [&](const char* key, const QVariant& value) {
        store.setValue(QLatin1StringView{key}, value);
    };
    set("server/host", server.host);
    set("server/encrypted", server.encrypted);
    set("nickname", nickname);
    set("audio/microphone", microphone);
    set("audio/speaker", speaker);
    set("audio/microphonePercent", microphonePercent);
    set("audio/speakerPercent", speakerPercent);
    set("transmit/mode", static_cast<int>(gate.mode));
    set("transmit/thresholdDb", static_cast<int>(gate.thresholdDb));
    set("transmit/keyCode", pushToTalkCode);
    set("transmit/keyName", pushToTalkName);
    set("whisper/keyCode", whisperCode);
    set("whisper/keyName", whisperName);
    set("priority/keyCode", priorityCode);
    set("priority/keyName", priorityName);
    set("processing/echo", processing.echoCancellation);
    set("processing/noise", processing.noiseSuppression);
    set("processing/gain", processing.automaticGain);
    set("voice/slots", slots);
    set("away/minutes", awayMinutes);
    set("files/uploads", uploads);
    set("files/downloads", downloads);
    set("updates/check", checkUpdates);
    set("updates/install", installUpdates);
    set("updates/skipped", skippedVersion);
    set("updates/checked", lastUpdateCheck.toString(Qt::ISODate));
    set("window/closeToTray", closeToTray);
    set("server/connectAtStart", connectAtStart);
    if (remoteControl)
        set("remote/allowed", *remoteControl);
    set("keys/desktop", desktopKeys);
    set("keys/muteCode", muteCode);
    set("keys/muteName", muteName);
    set("keys/deafenCode", deafenCode);
    set("keys/deafenName", deafenName);
    set("sounds/percent", soundPercent);
    set("sounds/connection", soundConnection);
    set("sounds/people", soundPeople);
    set("sounds/channel", soundChannel);
    set("sounds/messages", soundMessages);
    set("sounds/mute", soundMute);
    set("notify/messages", static_cast<int>(notify));
    set("view/theme", static_cast<int>(theme));
    set("view/scalePercent", scalePercent);
    set("view/textPercent", textPercent);
    set("view/buttonTexts", buttonTexts);
    set("view/screensTogether", screensTogether);
    set("screen/hardware", screenHardware);
    set("camera/device", cameraDevice);
    set("camera/degrees", cameraDegrees);
    set("camera/mirror", cameraMirror);
    set("camera/corner", static_cast<int>(pipCorner));
    set("camera/large", pipLarge);
    set("camera/hidden", pipHidden);

    store.remove(QStringLiteral("servers"));
    store.beginWriteArray(QStringLiteral("servers"), static_cast<int>(servers.size()));
    for (int i = 0; i < servers.size(); ++i) {
        store.setArrayIndex(i);
        store.setValue(QStringLiteral("name"), servers[i].name);
        store.setValue(QStringLiteral("host"), servers[i].address.host);
        store.setValue(QStringLiteral("encrypted"), servers[i].address.encrypted);
        store.setValue(QStringLiteral("favorite"), servers[i].favorite);
        store.setValue(QStringLiteral("serverName"), servers[i].serverName);
        store.setValue(QStringLiteral("nickname"), servers[i].nickname);
        if (servers[i].channel)
            store.setValue(QStringLiteral("channel"), *servers[i].channel);
        if (!servers[i].password.isEmpty())
            store.setValue(QStringLiteral("password"), servers[i].password.toBase64());
        for (const auto& [id, password] : servers[i].channelPasswords)
            store.setValue(QStringLiteral("channelPasswords/%1").arg(id), password.toBase64());
    }
    store.endArray();
}

SavedServer* Settings::saved(const ServerAddress& address) {
    const auto host = address.host.trimmed();
    const auto found = std::ranges::find_if(
        servers, [&](const SavedServer& s) { return s.address.host.compare(host, Qt::CaseInsensitive) == 0; });
    return found == servers.end() ? nullptr : &*found;
}

bool Settings::nameServer(const ServerAddress& address, const QString& serverName) {
    auto* entry = saved(address);
    if (serverName.isEmpty() || !entry || entry->serverName == serverName)
        return false;
    entry->serverName = serverName;
    return true;
}

void Settings::remember(const ServerAddress& address) {
    const auto host = address.host.trimmed();
    if (host.isEmpty())
        return;
    const auto same = std::ranges::find_if(
        servers, [&](const SavedServer& s) { return s.address.host.compare(host, Qt::CaseInsensitive) == 0; });
    SavedServer entry;
    qsizetype place = -1;
    if (same != servers.end()) {
        entry = *same;
        place = same - servers.begin();
        servers.erase(same);
    }
    entry.address = address;
    entry.address.host = host;
    if (entry.favorite) {
        // Favorites keep their place.
        servers.insert(place, entry);
    } else {
        // The others come first among the others.
        servers.insert(std::ranges::find_if(servers, [](const SavedServer& s) { return !s.favorite; }) -
                           servers.begin(),
                       entry);
    }
    // Only so many of the others.
    int others = 0;
    servers.removeIf([&](const SavedServer& s) { return !s.favorite && ++others > kRecentServers; });
}

}  // namespace openspeak::app

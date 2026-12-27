#include "app/updates.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QVersionNumber>

#ifdef Q_OS_WIN
#include <windows.h>
// After windows.h.
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#endif

namespace openspeak::app {
namespace {

/// Where releases are published. The only place to change for another one.
constexpr auto kSource = "https://api.github.com/repos/bonkersGER/openspeak/releases/latest";
constexpr qint64 kMaxAnswer = 1024 * 1024;
constexpr qint64 kMaxInstaller = 512 * 1024 * 1024;
constexpr qsizetype kMaxNotes = 20000;
constexpr int kTimeoutMs = 30000;

QDir downloads() {
#ifdef Q_OS_WIN
    return QDir{QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/OpenSpeak")};
#else
    // The one for temporary files belongs to all users there, and is often in memory.
    return QDir{QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/updates")};
#endif
}

std::optional<QVersionNumber> versionOf(QString text) {
    if (text.startsWith(u'v'))
        text.remove(0, 1);
    static const QRegularExpression plain{QStringLiteral(R"(^\d{1,5}(\.\d{1,5}){0,3}$)")};
    if (!plain.match(text).hasMatch())
        return std::nullopt;
    return QVersionNumber::fromString(text);
}

/// Requests leave this computer only encrypted.
bool allowed(const QUrl& url) {
    if (url.scheme() == QLatin1StringView{"https"})
        return true;
    const QHostAddress host{url.host()};
    return url.scheme() == QLatin1StringView{"http"} &&
           (host.isLoopback() || url.host() == QLatin1StringView{"localhost"});
}

QNetworkRequest request(const QUrl& url) {
    QNetworkRequest request{url};
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("OpenSpeak/%1").arg(QCoreApplication::applicationVersion()));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(kTimeoutMs);
    // Downloads from GitHub are redirected, but never from https to http.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    return request;
}

}  // namespace

bool isNewer(const QString& version, const QString& current) {
    const auto a = versionOf(version);
    const auto b = versionOf(current);
    return a && b && QVersionNumber::compare(*a, *b) > 0;
}

std::optional<Release> parseRelease(const QByteArray& json) {
    const auto document = QJsonDocument::fromJson(json);
    if (!document.isObject())
        return std::nullopt;
    const auto object = document.object();
    if (object.value(QLatin1StringView{"draft"}).toBool() || object.value(QLatin1StringView{"prerelease"}).toBool())
        return std::nullopt;
    const auto version = versionOf(object.value(QLatin1StringView{"tag_name"}).toString());
    if (!version)
        return std::nullopt;
    Release release;
    release.version = version->toString();
    const QUrl page{object.value(QLatin1StringView{"html_url"}).toString()};
    if (page.scheme() == QLatin1StringView{"https"})
        release.page = page;
    release.notes = object.value(QLatin1StringView{"body"}).toString().left(kMaxNotes).trimmed();
    static const QRegularExpression digest{QStringLiteral(R"(^sha256:([0-9a-fA-F]{64})$)")};
    for (const auto& value : object.value(QLatin1StringView{"assets"}).toArray()) {
        const auto asset = value.toObject();
        if (asset.value(QLatin1StringView{"name"}).toString() != installerName(release.version))
            continue;
        const auto hash = digest.match(asset.value(QLatin1StringView{"digest"}).toString());
        const QUrl url{asset.value(QLatin1StringView{"browser_download_url"}).toString()};
        const auto size = asset.value(QLatin1StringView{"size"}).toInteger();
        // Without a checksum, the browser has to do.
        if (hash.hasMatch() && allowed(url) && size > 0 && size <= kMaxInstaller) {
            release.installer = url;
            release.sha256 = QByteArray::fromHex(hash.captured(1).toLatin1());
            release.size = size;
        }
        break;
    }
    return release;
}

QString plainNotes(QString markdown) {
    markdown.remove(u'\r').remove(QStringLiteral("**"));
    // Lines are broken for the source text. Only paragraphs, headings and entries of lists count.
    static const QRegularExpression wrapped{QStringLiteral(R"((?<!\n)\n(?![\n#]|\s*(?:[-*+]|\d+\.)\s)[ \t]*)")};
    return markdown.replace(wrapped, QStringLiteral(" "));
}

void removeOldInstallers() {
    auto folder = downloads();
    const auto any = installerName(QStringLiteral("*"));
    for (const auto& name : folder.entryList({any, any + QStringLiteral(".part")}, QDir::Files))
        folder.remove(name);
}

QString installerName(const QString& version) {
#ifdef Q_OS_WIN
    return QStringLiteral("OpenSpeak-Setup-%1.exe").arg(version);
#else
    // Without the version: the file keeps its name when it becomes another one.
    Q_UNUSED(version);
    return QStringLiteral("OpenSpeak-x86_64.AppImage");
#endif
}

QString ownAppImage() {
#ifndef Q_OS_WIN
    const auto image = qEnvironmentVariable("APPIMAGE"), folder = qEnvironmentVariable("APPDIR");
    // Programs that another AppImage starts see these as well. Theirs is not ours to replace.
    if (!image.isEmpty() && !folder.isEmpty() &&
        QCoreApplication::applicationFilePath().startsWith(QDir{folder}.canonicalPath() + u'/'))
        return QFileInfo{image}.canonicalFilePath();
#endif
    return {};
}

bool updatesSupported() {
#ifdef Q_OS_WIN
    return true;
#else
    return !ownAppImage().isEmpty();
#endif
}

bool updatesInstallable() {
#ifdef Q_OS_WIN
    return true;
#else
    const QFileInfo file{ownAppImage()};
    return file.isWritable() && QFileInfo{file.path()}.isWritable();
#endif
}

bool replaceProgram(const QString& from, const QByteArray& sha256, const QString& target) {
    QFile source{from};
    QSaveFile file{target};  // Has the permissions of the one that is there.
    if (!QFileInfo::exists(target) || !source.open(QIODevice::ReadOnly) || !file.open(QIODevice::WriteOnly))
        return false;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    while (!source.atEnd()) {
        const auto data = source.read(1024 * 1024);
        if (data.isEmpty() || file.write(data) != data.size())
            return false;
        hash.addData(data);
    }
    return hash.result() == sha256 && file.commit();
}

bool updatesForbidden() {
#ifdef Q_OS_WIN
    for (const auto* hive : {"HKEY_LOCAL_MACHINE", "HKEY_CURRENT_USER"}) {
        const QSettings policy{QStringLiteral("%1\\Software\\OpenSpeak\\Policy").arg(QLatin1StringView{hive}),
                               QSettings::NativeFormat};
        if (policy.value(QStringLiteral("NoUpdateCheck")).toInt() != 0)
            return true;
    }
#endif
    return false;
}

std::shared_ptr<void> lockInstaller(const QString& path, const QByteArray& sha256) {
    auto file = std::make_shared<QFile>(path);
#ifdef Q_OS_WIN
    // Others may only read, which starting it needs. QFile alone would let them write.
    const HANDLE handle = CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), GENERIC_READ,
                                      FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    const std::shared_ptr<void> lock{handle, CloseHandle};
#else
    const std::shared_ptr<void> lock = file;
#endif
    QCryptographicHash hash{QCryptographicHash::Sha256};
    if (!file->open(QIODevice::ReadOnly) || !hash.addData(file.get()) || hash.result() != sha256)
        return {};
    return lock;
}

QString signerOf(const QString& path) {
#ifdef Q_OS_WIN
    const auto wide = QDir::toNativeSeparators(path).toStdWString();
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof file;
    file.pcwszFilePath = wide.c_str();
    WINTRUST_DATA data{};
    data.cbStruct = sizeof data;
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    QString name;
    if (WinVerifyTrust(nullptr, &action, &data) == ERROR_SUCCESS) {
        auto* provider = WTHelperProvDataFromStateData(data.hWVTStateData);
        auto* signer = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
        if (signer && signer->csCertChain > 0 && signer->pasCertChain) {
            wchar_t buffer[256] = {};
            if (CertGetNameStringW(signer->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, buffer,
                                   static_cast<DWORD>(std::size(buffer))) > 1)
                name = QString::fromWCharArray(buffer);
        }
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &data);
    return name;
#else
    Q_UNUSED(path);
    return {};
#endif
}

QUrl Updates::defaultSource() {
    const auto configured = qEnvironmentVariable("OPENSPEAK_UPDATE_URL");
    return QUrl{configured.isEmpty() ? QString::fromLatin1(kSource) : configured};
}

Updates::Updates(QUrl source, QString current, QObject* parent)
    : QObject{parent}, network_{new QNetworkAccessManager{this}}, source_{std::move(source)}, current_{std::move(current)} {}

Updates::~Updates() {
    cancelDownload();
}

void Updates::check(bool asked) {
    if (check_)
        return;
    if (!allowed(source_)) {
        Q_EMIT checkFailed(tr("the address for updates is not encrypted"));
        return;
    }
    check_ = network_->get(request(source_));
    connect(check_, &QNetworkReply::downloadProgress, check_, [reply = check_.data()](qint64 bytes, qint64) {
        if (bytes > kMaxAnswer)
            reply->abort();
    });
    connect(check_, &QNetworkReply::finished, this, [this, asked, reply = check_.data()] {
        reply->deleteLater();
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 404) {
            Q_EMIT checkFailed(tr("no version has been published yet"));
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            Q_EMIT checkFailed(reply->errorString());
            return;
        }
        const auto release = parseRelease(reply->readAll());
        if (!release) {
            Q_EMIT checkFailed(tr("the answer makes no sense"));
        } else if (isNewer(release->version, current_)) {
            Q_EMIT available(*release, asked);
        } else {
            Q_EMIT upToDate();
        }
    });
}

void Updates::download(const Release& release) {
    if (release.installer.isEmpty())
        return;
    cancelDownload();  // Of another version, which is not the newest any more.
    const auto folder = downloads();
    if (!folder.mkpath(QStringLiteral("."))) {
        Q_EMIT downloadFailed(tr("there is no room for it on this computer"));
        return;
    }
    release_ = release;
    file_ = std::make_unique<QFile>(folder.filePath(installerName(release.version) + QStringLiteral(".part")));
    if (!file_->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file_.reset();
        Q_EMIT downloadFailed(tr("there is no room for it on this computer"));
        return;
    }
    hash_ = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    download_ = network_->get(request(release.installer));
    connect(download_, &QNetworkReply::readyRead, this, [this] {
        const auto data = download_->readAll();
        if (file_->size() + data.size() > release_.size) {
            failDownload(tr("it is bigger than announced"));
            return;
        }
        hash_->addData(data);
        if (file_->write(data) != data.size())
            failDownload(tr("there is no room for it on this computer"));
    });
    connect(download_, &QNetworkReply::downloadProgress, this,
            [this](qint64 bytes, qint64) { Q_EMIT progress(bytes, release_.size); });
    connect(download_, &QNetworkReply::finished, this, &Updates::finishDownload);
}

void Updates::finishDownload() {
    if (!download_)
        return;
    if (download_->error() != QNetworkReply::NoError) {
        failDownload(download_->errorString());
        return;
    }
    if (const auto rest = download_->readAll(); !rest.isEmpty()) {
        hash_->addData(rest);
        file_->write(rest);
    }
    file_->close();
    if (file_->size() != release_.size || hash_->result() != release_.sha256) {
        failDownload(tr("it is not the file that was announced"));
        return;
    }
    // Once the program is signed, only the same publisher may replace it.
    const auto own = signerOf(QCoreApplication::applicationFilePath());
    if (!own.isEmpty() && signerOf(file_->fileName()) != own) {
        failDownload(tr("it is not signed by the publisher of OpenSpeak"));
        return;
    }
    auto path = file_->fileName();
    path.chop(5);  // ".part"
    QFile::remove(path);
    if (!file_->rename(path)) {
        failDownload(tr("there is no room for it on this computer"));
        return;
    }
    download_->deleteLater();
    download_ = nullptr;
    file_.reset();
    hash_.reset();
    Q_EMIT downloaded(path);
}

void Updates::failDownload(const QString& reason) {
    cancelDownload();
    Q_EMIT downloadFailed(reason);
}

void Updates::cancelDownload() {
    if (!download_)
        return;
    download_->disconnect(this);
    download_->abort();
    download_->deleteLater();
    download_ = nullptr;
    if (file_) {
        file_->close();
        file_->remove();
        file_.reset();
    }
    hash_.reset();
}

}  // namespace openspeak::app

#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include <memory>
#include <optional>

class QCryptographicHash;
class QFile;
class QNetworkAccessManager;
class QNetworkReply;

namespace openspeak::app {

/// A version of OpenSpeak that is published.
struct Release {
    QString version;     ///< "1.2.3"
    QUrl page;           ///< What is new, for the browser.
    QString notes;       ///< What is new, in Markdown. May be empty.
    QUrl installer;      ///< Empty if there is none that can be checked.
    QByteArray sha256;   ///< Of the installer.
    qint64 size = 0;     ///< Of the installer.
};

/// Whether `version` comes after `current`. Both look like "1.2.3", with or without "v".
bool isNewer(const QString& version, const QString& current);
/// Reads an answer like GitHub's for the latest release. Nothing if it makes no sense.
std::optional<Release> parseRelease(const QByteArray& json);
/// The notes of a release as plain text. Read as Markdown, they could bring pictures from other
/// computers and links that say something else than where they lead.
QString plainNotes(QString markdown);
/// Whether updates can be installed by the program itself, which needs the installer for Windows.
bool updatesSupported();
/// Whether the check was turned off for this computer, with /NOUPDATECHECK at installation.
bool updatesForbidden();
/// Removes installers of earlier updates, which have done their job. Those still in use stay.
void removeOldInstallers();
/// Keeps the installer as it is until the result is gone: nobody can change or replace it
/// meanwhile. Nothing if it is not the one with this checksum any more.
std::shared_ptr<void> lockInstaller(const QString& path, const QByteArray& sha256);
/// The publisher a file is signed by, or nothing if it is not validly signed. Windows only.
QString signerOf(const QString& path);

/// Asks where releases are published whether there is a newer one, and fetches its installer.
/// Sends nothing but the requests themselves.
class Updates : public QObject {
    Q_OBJECT

public:
    /// GitHub's latest release of OpenSpeak, or OPENSPEAK_UPDATE_URL for tests.
    static QUrl defaultSource();

    /// `source` answers like GitHub. Only https is used, or http on this computer.
    explicit Updates(QUrl source, QString current, QObject* parent = nullptr);
    ~Updates() override;

    /// `asked`: for the person or a server, so that also a skipped version is offered.
    void check(bool asked);
    /// Fetches the installer into a temporary folder, and keeps it only if it is the one announced.
    /// Another download still running ends.
    void download(const Release& release);
    void cancelDownload();
    bool downloading() const { return download_ != nullptr; }

Q_SIGNALS:
    void available(const openspeak::app::Release& release, bool asked);
    void upToDate();
    void checkFailed(const QString& reason);
    void progress(qint64 bytes, qint64 total);
    void downloaded(const QString& path);
    void downloadFailed(const QString& reason);

private:
    void finishDownload();
    void failDownload(const QString& reason);

    QNetworkAccessManager* network_;
    QUrl source_;
    QString current_;
    QPointer<QNetworkReply> check_;
    QPointer<QNetworkReply> download_;
    Release release_;
    std::unique_ptr<QFile> file_;
    std::unique_ptr<QCryptographicHash> hash_;
};

}  // namespace openspeak::app

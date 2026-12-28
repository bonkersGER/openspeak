#include "app/main_window.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#include "app/connect_page.hpp"
#include "app/flow_layout.hpp"
#include "app/log_file.hpp"
#include "app/menu_parts.hpp"
#include "app/meeting_window.hpp"
#include "app/profile_store.hpp"
#include "app/screen_window.hpp"
#include "app/secrets.hpp"
#include "app/server_finder.hpp"
#include "app/share_dialog.hpp"
#include "core/key_watcher.hpp"

namespace openspeak::app {

namespace {

/// A message that may hold what others chose, such as names: never read as HTML.
QMessageBox::StandardButton showPlain(QWidget* parent, QMessageBox::Icon icon, const QString& title,
                                      const QString& text, QMessageBox::StandardButtons buttons,
                                      const QString& details = {}) {
    QMessageBox box{icon, title, text, buttons, parent};
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(details);
    return static_cast<QMessageBox::StandardButton>(box.exec());
}

/// The key of a certificate in groups of four letters, which are easier to compare.
QString grouped(const QString& fingerprint) {
    QString text;
    for (qsizetype i = 0; i < fingerprint.size(); i += 4)
        text += (i ? QStringLiteral(" ") : QString{}) + fingerprint.mid(i, 4);
    return text;
}

}  // namespace

MainWindow::MainWindow(bool useDevices, QWidget* parent)
    : QMainWindow{parent},
      useDevices_{useDevices},
      settings_{Settings::load()},
      audio_{useDevices},
      connection_{audio_},
      sounds_{audio_, connection_},
      tray_{connection_},
      remote_{[this](const QString& what, const QString& to) { return control(what, to); }},
      font_{QApplication::font()},
      capture_{connection_.screen()},
      soundCapture_{connection_.screenSound()},
      cameraCapture_{connection_.camera()},
      pages_{new QStackedWidget},
      connectPage_{new ConnectPage{settings_}},
      serverPage_{new ServerPage{connection_, audio_}},
      updates_{Updates::defaultSource(), QStringLiteral(OPENSPEAK_VERSION)},
      updateBar_{new QFrame},
      updateText_{new QLabel},
      updateProgress_{new QProgressBar},
      updateNow_{new QPushButton},
      updateOnQuit_{new QPushButton{tr("Install when quitting")}},
      updateNotes_{new QPushButton{tr("What is new?")}},
      updateLater_{new QPushButton},
      updateSkip_{new QPushButton{tr("Skip this version")}} {
    // Tests must not depend on what else is in their network.
    if (useDevices)
        connectPage_->setFinder(new ServerFinder{connectPage_});
    pages_->addWidget(connectPage_);
    pages_->addWidget(serverPage_);

    updateBar_->setObjectName("updateBar");
    static_cast<QFrame*>(updateBar_)->setFrameShape(QFrame::StyledPanel);
    updateText_->setObjectName("updateText");
    updateText_->setWordWrap(true);
    updateText_->setTextFormat(Qt::PlainText);
    updateProgress_->setTextVisible(false);
    updateNow_->setObjectName("updateNow");
    updateOnQuit_->setObjectName("updateOnQuit");
    updateNotes_->setObjectName("updateNotes");
    updateLater_->setObjectName("updateLater");
    updateSkip_->setObjectName("updateSkip");
    auto* barLayout = new QVBoxLayout{updateBar_};
    barLayout->addWidget(updateText_);
    barLayout->addWidget(updateProgress_);
    auto* barButtons = new FlowLayout;
    for (auto* button : {updateNow_, updateOnQuit_, updateNotes_, updateLater_, updateSkip_})
        barButtons->addWidget(button);
    barLayout->addLayout(barButtons);
    auto* central = new QWidget;
    auto* centralLayout = new QVBoxLayout{central};
    centralLayout->setContentsMargins({});
    centralLayout->setSpacing(0);
    centralLayout->addWidget(updateBar_);
    centralLayout->addWidget(pages_, 1);
    setCentralWidget(central);
    showUpdate(UpdateStep::Hidden);
    resize(460, 620);
    setMinimumSize(380, 420);
    restoreGeometry(QSettings{}.value(QStringLiteral("window/geometry")).toByteArray());

    connect(connectPage_, &ConnectPage::connectRequested, this, &MainWindow::connectToServer);
    connect(connectPage_, &ConnectPage::cancelRequested, &connection_, &Connection::close);
    connect(connectPage_, &ConnectPage::settingsRequested, this, [this] { openSettings(); });
    connect(serverPage_, &ServerPage::settingsRequested, this, [this] { openSettings(); });
    connect(serverPage_, &ServerPage::shareRequested, this, &MainWindow::askWhatToShare);
    connect(&connection_, &Connection::sharingChanged, this, [this] {
        if (!connection_.sharing()) {
            capture_.stop();
            soundCapture_.stop();
            shared_ = {};  // The desktop may show that we see it as long as we keep this.
        }
    });
    connect(&soundCapture_, &SoundCapture::failed, this, [this](const QString& reason) {
        serverPage_->log(tr("The sound of your screen is not shared: %1").arg(reason));
    });
    connect(&capture_, &ScreenCapture::failed, this, [this](const QString& reason) {
        connection_.stopSharing();
        serverPage_->log(tr("Your screen is not shared any more: %1").arg(reason));
    });
    connect(&connection_, &Connection::watchingChanged, this, &MainWindow::showWatching);
    connect(serverPage_, &ServerPage::cameraRequested, this, &MainWindow::toggleCamera);
    connect(serverPage_, &ServerPage::camerasRequested, this, &MainWindow::showCameras);
    connect(serverPage_, &ServerPage::deviceMenuRequested, this, &MainWindow::showDeviceMenu);
    connect(&connection_, &Connection::cameraChanged, this, [this] {
        if (!connection_.cameraOn() && cameraCapture_.running()) {
            cameraCapture_.stop();
            if (meeting_)
                meeting_->setOwnPicture({});
        }
    });
    connect(&cameraCapture_, &CameraCapture::failed, this, [this](const QString& reason) {
        connection_.stopCamera();
        log::warning("camera ended: " + reason.toStdString());
        serverPage_->log(tr("Your camera is off: %1").arg(reason));
    });
    connect(&cameraCapture_, &CameraCapture::preview, this, [this](const QImage& picture) {
        if (meeting_ && connection_.cameraOn())
            meeting_->setOwnPicture(picture);
    });
    connect(&connection_, &Connection::cameraPictureArrived, this, [this](std::uint32_t id, const QImage& picture) {
        if (meeting_)
            meeting_->setPicture(id, picture);
        for (const auto& window : screenWindows_)
            window->setCameraPicture(id, picture);
    });
    connect(&connection_, &Connection::serverChanged, this, &MainWindow::updateCameras);
    connect(&connection_, &Connection::stateChanged, this, &MainWindow::updateCameras);
    connect(&connection_, &Connection::camerasChanged, this, [this] {
        const std::set<std::uint32_t> received{connection_.cameras().begin(), connection_.cameras().end()};
        for (const auto& window : screenWindows_)
            window->keepCameras(received);
    });
    meetingTimer_.setInterval(150);
    connect(&meetingTimer_, &QTimer::timeout, this, [this] {
        if (!meeting_ || !meeting_->isVisible())
            return meetingTimer_.stop();
        std::set<std::uint32_t> speaking;
        for (const auto& speaker : audio_.engine().speakers())
            speaking.insert(speaker.sessionId);
        meeting_->setSpeaking(speaking);
    });
    newScreenWindow();
    connect(&connection_, &Connection::pictureArrived, this, [this](std::uint32_t sharer, const SharedPicture& picture) {
        pictures_[sharer] = picture;
        const auto codec = connection_.screen().codecOf(sharer);
        for (const auto& window : screenWindows_) {
            window->setPicture(sharer, picture);
            if (codec)
                window->setCodec(sharer, *codec == VideoCodec::H264 ? tr("H.264 (graphics card)") : tr("VP9 (processor)"));
        }
    });
    connect(&connection_, &Connection::stateChanged, this, &MainWindow::showState);
    // An administrator may rename the server while we are connected.
    connect(&connection_, &Connection::serverChanged, this, [this] {
        showTitle();
        nameServer();
    });
    connect(&connection_, &Connection::closed, connectPage_, &ConnectPage::showError);
    connect(&audio_, &Audio::problem, serverPage_, &ServerPage::log);
    // What people are told goes into the log file too, in their language.
    connect(&audio_, &Audio::problem, this, [](const QString& text) { log::warning(text.toStdString()); });
    connect(&connection_, &Connection::closed, this, [](const QString& text) {
        if (!text.isEmpty())
            log::warning("told: " + log::brief(text.toStdString()));
    });
    connect(&capture_, &ScreenCapture::failed, this,
            [](const QString& reason) { log::warning("screen capture ended: " + reason.toStdString()); });
    connect(&updates_, &Updates::checkFailed, this,
            [](const QString& reason) { log::warning("update check failed: " + reason.toStdString()); });
    connect(&updates_, &Updates::downloadFailed, this,
            [](const QString& reason) { log::warning("update download failed: " + reason.toStdString()); });
    connect(&updates_, &Updates::available, this, [](const Release& release) {
        log::info("OpenSpeak " + release.version.toStdString() + " is available");
    });
    const auto checked = [this] {
        settings_.lastUpdateCheck = QDateTime::currentDateTimeUtc();
        settings_.save();
    };
    connect(&updates_, &Updates::upToDate, this, checked);
    connect(&updates_, &Updates::available, this, checked);
    away_.setBusy([this] { return speaks() || looksOn(); });
    speechTimer_.setInterval(100);
    connect(&speechTimer_, &QTimer::timeout, this, [this] { tray_.setSpeech(speech()); });
    connect(&away_, &AwayDetector::changed, this, [this](bool away) {
        connection_.setAway(away);
        if (connection_.state() == Connection::State::Online)
            serverPage_->log(away ? tr("Others see you as away now") : tr("You are back"));
    });
    connect(serverPage_, &ServerPage::awayRequested, &away_, &AwayDetector::setManual);
    serverPage_->setIdleSource(
        [this] { return std::chrono::duration_cast<std::chrono::seconds>(away_.idle()); });
    // The same as the buttons, from any program.
    // Also while reconnecting: whoever mutes then must not be heard afterwards.
    const auto connected = [this] {
        return connection_.state() == Connection::State::Online ||
               connection_.state() == Connection::State::Reconnecting;
    };
    connect(&audio_, &Audio::muteKeyPressed, this, [this, connected] {
        if (connected())
            connection_.setMuted(!connection_.muted() && !connection_.deafened());
    });
    connect(&audio_, &Audio::deafenKeyPressed, this, [this, connected] {
        if (connected())
            connection_.setDeafened(!connection_.deafened());
    });
    connect(&audio_, &Audio::desktopKeysChanged, this, [this] {
        showKeys();
        // From now on it does not ask the user again.
        if (audio_.desktopKeys()->running() && !std::exchange(settings_.desktopKeys, true))
            settings_.save();
    });
    connect(&remote_, &RemoteControl::permissionWanted, this, &MainWindow::askAboutRemote);
    connect(&connection_, &Connection::stateChanged, this, &MainWindow::tellRemote);
    connect(&connection_, &Connection::serverChanged, this, &MainWindow::tellRemote);
    connect(&connection_, &Connection::sharingChanged, this, &MainWindow::tellRemote);
    connect(&connection_, &Connection::cameraChanged, this, &MainWindow::tellRemote);
    connect(connectPage_, &ConnectPage::serversChanged, this, [this](const QList<SavedServer>& servers) {
        settings_.servers = servers;
        settings_.save();
    });

    if (useDevices_)
        removeOldInstallers();
    // The first check soon after the start, then once a day.
    updateTimer_.setInterval(std::chrono::seconds{10});
    connect(&updateTimer_, &QTimer::timeout, this, [this] {
        updateTimer_.setInterval(std::chrono::hours{24});
        checkForUpdates(false);
    });
    connect(&updates_, &Updates::available, this, &MainWindow::offerUpdate);
    // A server that needs a newer version: fetch it right away, even if it was skipped.
    connect(&connection_, &Connection::updateNeeded, this, [this] { checkForUpdates(true); });
    connect(&connection_, &Connection::certificateUnknown, this, &MainWindow::askToTrust);
    connect(&connection_, &Connection::certificateNowPublic, this, &MainWindow::askAboutPublicCertificate);
    connect(&connection_, &Connection::serverKnownElsewhere, this, &MainWindow::askAboutKnownServer);
    connect(&updates_, &Updates::progress, this, [this](qint64 bytes, qint64 total) {
        updateProgress_->setRange(0, 1000);
        updateProgress_->setValue(total > 0 ? static_cast<int>(bytes * 1000 / total) : 0);
    });
    connect(&updates_, &Updates::downloaded, this, [this](const QString& path) {
        installer_ = path;
        if (settings_.installUpdates)
            installOnQuit_ = true;
        if (std::exchange(installNow_, false))
            installUpdate();
        else
            showUpdate(UpdateStep::Ready);
    });
    connect(&updates_, &Updates::downloadFailed, this, [this](const QString& reason) {
        installNow_ = false;
        showUpdate(UpdateStep::Failed, reason);
    });
    connect(updateNow_, &QPushButton::clicked, this, [this] {
        if (!offered_)
            return;
        if (!installer_.isEmpty()) {
            installUpdate();
        } else if (offered_->installer.isEmpty()) {
            QDesktopServices::openUrl(offered_->page);
        } else {
            installNow_ = true;
            showUpdate(UpdateStep::Downloading);
            if (!updates_.downloading())
                updates_.download(*offered_);
        }
    });
    connect(updateOnQuit_, &QPushButton::clicked, this, [this] {
        installOnQuit_ = true;
        showUpdate(UpdateStep::Ready);
    });
    connect(updateNotes_, &QPushButton::clicked, this, [this] {
        if (!offered_)
            return;
        if (offered_->notes.isEmpty()) {
            QDesktopServices::openUrl(offered_->page);
            return;
        }
        QMessageBox box{QMessageBox::Information, tr("New in OpenSpeak %1").arg(offered_->version),
                        plainNotes(offered_->notes), QMessageBox::Close, this};
        box.setObjectName("updateNotesBox");
        box.setTextFormat(Qt::PlainText);
        box.exec();
    });
    connect(updateLater_, &QPushButton::clicked, this, [this] {
        // A download that runs on its own may finish; one that was asked for stops.
        if (installer_.isEmpty()) {
            updates_.cancelDownload();
            installNow_ = false;
        }
        showUpdate(UpdateStep::Hidden);
    });
    connect(updateSkip_, &QPushButton::clicked, this, [this] {
        if (offered_) {
            settings_.skippedVersion = offered_->version;
            settings_.save();
        }
        showUpdate(UpdateStep::Hidden);
    });
    install_ = [this](const QString& path, bool restart) {
        if (const auto image = ownAppImage(); !image.isEmpty()) {
            if (!replaceProgram(path, offered_->sha256, image))
                return false;
            restartWanted_ = restart;
            if (restart)
                quit();
            return true;
        }
        // The installer remembers whether it was for everybody and asks for the rights it needs,
        // and closes what is still running. Started on quitting, it shows nothing.
        QStringList arguments{restart ? QStringLiteral("/SILENT") : QStringLiteral("/VERYSILENT"),
                              QStringLiteral("/SUPPRESSMSGBOXES"), QStringLiteral("/NORESTART"),
                              QStringLiteral("/CLOSEAPPLICATIONS")};
        if (restart)
            arguments << QStringLiteral("/RESTARTAPP");
        if (!QProcess::startDetached(path, arguments))
            return false;
        if (restart)
            quit();
        return true;
    };
    connect(qApp, &QCoreApplication::aboutToQuit, this, &MainWindow::installOnQuit);
    // Windows shuts down or an installer wants the program gone: closing must work then.
    // An update waits until the next time then: Windows would end the installer halfway.
    connect(
        qApp, &QGuiApplication::commitDataRequest, this, [this] { quitting_ = sessionEnding_ = true; },
        Qt::DirectConnection);
    connect(&tray_, &Tray::openRequested, this, &MainWindow::bringToFront);
    connect(&tray_, &Tray::quitRequested, this, &MainWindow::quit);
    connect(&connection_, &Connection::closed, this, [this](const QString& reason) {
        if (!reason.isEmpty() && !isVisible())
            tray_.tell(QStringLiteral("OpenSpeak"), reason);
    });
    connect(&tray_, &Tray::messageClicked, this, [this] {
        bringToFront();
        serverPage_->showAttention();
    });
    connect(serverPage_, &ServerPage::attentionWanted, this, [this](const QString& title, const QString& text) {
        // Whoever watches our whole screen would read it, too.
        const bool seen = connection_.sharing() && !ScreenCapture::isWindow(shared_);
        if (settings_.notify == Settings::Notify::Off || seen || (isActiveWindow() && !isMinimized()))
            return;
        if (settings_.notify == Settings::Notify::Message)
            tray_.tell(title, text);
        else
            tray_.tell(QStringLiteral("OpenSpeak"), title);
    });
    connect(&connection_, &Connection::channelChosen, this, [this](std::uint32_t id) {
        const auto& channels = connection_.server().channels;
        const auto channel = channels.find(id);
        auto* saved = settings_.saved(settings_.server);
        // A temporary one is gone the next time.
        if (!saved || saved->channel == id || channel == channels.end() || channel->second.temporary)
            return;
        saved->channel = id;
        settings_.save();
        connectPage_->setServers(settings_.servers);
    });
    connect(&connection_, &Connection::channelPasswordWorked, this,
            [this](const std::vector<std::uint32_t>& ids, const QString& password) {
                const auto& channels = connection_.server().channels;
                const auto sealed = canProtect() ? protect(password.toUtf8()) : QByteArray{};
                auto* saved = settings_.saved(settings_.server);
                if (!saved || sealed.isEmpty())
                    return;
                for (const auto id : ids)
                    if (const auto channel = channels.find(id); channel != channels.end() && !channel->second.temporary)
                        saved->channelPasswords[id] = sealed;
                settings_.save();
                connectPage_->setServers(settings_.servers);
            });
    connect(&connection_, &Connection::channelPasswordOutdated, this, [this](std::uint32_t id) {
        auto* saved = settings_.saved(settings_.server);
        if (!saved || saved->channelPasswords.erase(id) == 0)
            return;
        settings_.save();
        connectPage_->setServers(settings_.servers);
    });
    if (useDevices_)
        tray_.show();
    applySettings(settings_);
    showState();
}

MainWindow::~MainWindow() {
    QSettings{}.setValue(QStringLiteral("window/geometry"), saveGeometry());
    // Widgets are destroyed after the members they refer to, so take them down first.
    delete takeCentralWidget();
    disconnect(&connection_, nullptr, this, nullptr);
}

void MainWindow::askAboutCrashes(const QStringList& reports) {
    if (reports.isEmpty())
        return;
    log::warning("found " + std::to_string(reports.size()) + " new crash report(s)");
    // Once the window is there to stand in front of.
    QTimer::singleShot(0, this, [this] {
        const auto answer = QMessageBox::question(
            this, tr("OpenSpeak crashed"),
            tr("OpenSpeak crashed or stopped responding last time and wrote a report about it. If you tell the developers, "
               "please attach the newest crash file and openspeak.log from the log folder. Open the "
               "folder now?"));
        if (answer == QMessageBox::Yes)
            openLogFolder();
    });
}

bool MainWindow::openLink(const QString& link) {
    const auto address = serverOfLink(link, settings_.servers);
    // Not the whole link: somebody may have put a password into it.
    log::info(address ? "link to " + address->host.toStdString() + " opened"
                      : std::string{"link opened that does not lead to a server"});
    bringToFront();
    if (!address) {
        showPlain(this, QMessageBox::Warning, tr("Link"), tr("This link does not lead to a server:\n%1").arg(link),
                  QMessageBox::Ok);
        return false;
    }
    const bool connected = connection_.state() != Connection::State::Offline;
    if (connected && settings_.server.sameServer(*address))
        return true;
    const bool known = std::ranges::any_of(settings_.servers, [&](const SavedServer& s) {
        return s.address.sameServer(*address);
    });
    if (connected || !known) {
        const auto question =
            connected ? tr("Leave %1 and join %2?")
                            .arg(QString::fromStdString(connection_.server().serverName), address->host)
                      : tr("Join the server %1? You have not been there before.").arg(address->host);
        // Whoever comes by a link is not asked about the key again, so it is shown here.
        QString key;
        if (!address->fingerprint.isEmpty() && trustedCertificate(*address).isEmpty() &&
            address->url().startsWith(QStringLiteral("wss:")))
            key = tr("The link brings the key that this server must have. It is only as trustworthy as "
                     "whoever gave you the link:") +
                  u'\n' + grouped(address->fingerprint);
        if (showPlain(this, QMessageBox::Question, tr("Join server"), question,
                      QMessageBox::Yes | QMessageBox::No, key) != QMessageBox::Yes)
            return false;
    }
    // A link may bring a key, which is trusted on its own only for a server not met before.
    const auto trusted = trustedCertificate(*address);
    if (!address->fingerprint.isEmpty() && !trusted.isEmpty() && trusted != address->fingerprint &&
        !askToTrustLink(*address))
        return false;
    if (connected)
        connection_.close();
    connectPage_->setServer(*address);
    if (connectPage_->nickname().isEmpty()) {
        connectPage_->showError(tr("Enter the name that others will see."));
        return false;
    }
    connectToServer();
    return true;
}

bool MainWindow::askToTrustLink(const ServerAddress& address) {
    QMessageBox box{QMessageBox::Warning, tr("Another key"),
                    tr("This link brings another key for %1 than the one trusted so far. That is right if "
                       "whoever runs the server made a new certificate. It may also be somebody trying to "
                       "listen in. Trust the new key only if whoever runs the server told you so.")
                        .arg(address.host),
                    QMessageBox::NoButton, this};
    box.setObjectName("linkKeyBox");
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(grouped(address.fingerprint));
    auto* trust = box.addButton(tr("Trust the new key"), QMessageBox::AcceptRole);
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    if (box.clickedButton() != trust)
        return false;
    log::warning("trusting another key for " + address.host.toStdString() + " from a link");
    trustCertificate(address, address.fingerprint);
    return true;
}

void MainWindow::askToTrust(const ServerAddress& server, const QString& fingerprint) {
    QMessageBox box{QMessageBox::Question, tr("Trust this server?"),
                    tr("This is the first connection to %1. It encrypts with a certificate it made "
                       "for itself. To be sure it is the right server, compare this key with the one "
                       "on the overview page of its web interface or in its log:")
                        .arg(server.host),
                    QMessageBox::NoButton, this};
    box.setObjectName("trustBox");
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(grouped(fingerprint));
    auto* trust = box.addButton(tr("Trust and connect"), QMessageBox::AcceptRole);
    // As in the other questions about trust. The Enter key that connected could answer it otherwise.
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    if (box.clickedButton() == trust) {
        connectPage_->showError({});
        connection_.trustAndRetry(server, fingerprint);
    }
}

void MainWindow::askAboutPublicCertificate(const ServerAddress& server) {
    QMessageBox box{QMessageBox::Warning, tr("Another certificate"),
                    tr("So far you trusted the key of the certificate %1 made for itself. Now it has a "
                       "certificate that an authority signed for this address, with another key. That is right if "
                       "whoever runs the server set it up. It may also be somebody trying to listen in. Trust it "
                       "only if whoever runs the server told you so.")
                        .arg(server.host),
                    QMessageBox::NoButton, this};
    box.setObjectName("publicCertificateBox");
    box.setTextFormat(Qt::PlainText);
    auto* trust = box.addButton(tr("Trust the new certificate"), QMessageBox::AcceptRole);
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    if (box.clickedButton() == trust) {
        connectPage_->showError({});
        connection_.trustAndRetry(server, QString::fromLatin1(kPublicCertificate));
    }
}

void MainWindow::askAboutKnownServer(const ServerAddress& server, const QString& serverId, const QStringList& hosts) {
    QMessageBox box{QMessageBox::Warning, tr("Is this the same server?"),
                    tr("%1 says it is a server that you know from another address: %2. That is right if the "
                       "same server can be reached in both ways. If not, it is trying to log in to the other "
                       "server as you, with all your rights there. Connect only if whoever runs the server "
                       "told you about this address.")
                        .arg(server.host, hosts.join(QStringLiteral(", "))),
                    QMessageBox::NoButton, this};
    box.setObjectName("knownServerBox");
    box.setTextFormat(Qt::PlainText);
    auto* accept = box.addButton(tr("It is the same server"), QMessageBox::AcceptRole);
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    if (box.clickedButton() == accept) {
        connectPage_->showError({});
        connection_.acceptServerAndRetry(server, serverId);
    }
}

bool MainWindow::event(QEvent* event) {
    if (event->type() == QEvent::ThemeChange)
        followSystem();
    return QMainWindow::event(event);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    // Without a place for the icon, there would be no way back.
    if (!quitting_ && settings_.closeToTray && (!useDevices_ || QSystemTrayIcon::isSystemTrayAvailable())) {
        event->ignore();
        hide();
        return;
    }
    event->accept();
    if (!quitting_)
        quit();
}

void MainWindow::quit() {
    quitting_ = true;
    Q_EMIT quitRequested();
}

void MainWindow::bringToFront() {
    setWindowState(windowState() & ~Qt::WindowMinimized);
    show();
    raise();
    activateWindow();
}

void MainWindow::connectAtStart() {
    if (!settings_.connectAtStart || !settings_.saved(settings_.server) || connectPage_->nickname().isEmpty() ||
        connection_.state() != Connection::State::Offline)
        return;
    log::info("connecting to the last server, as set");
    connectToServer();
}

void MainWindow::connectToServer() {
    settings_.server = connectPage_->server();
    settings_.nickname = connectPage_->nickname();
    settings_.save();
    serverPage_->clear();
    if (!profile_)
        profile_ = ensureProfile(this, settings_.nickname);
    const auto* saved = settings_.saved(settings_.server);
    Connection::ChannelPasswords passwords;
    if (saved)
        for (const auto& [id, sealed] : saved->channelPasswords)
            if (const auto password = unprotect(sealed); !password.isEmpty())
                passwords[id] = QString::fromUtf8(password);
    connection_.open(settings_.server, settings_.nickname, connectPage_->password(), *profile_,
                     saved ? saved->channel : std::nullopt, passwords);
}

void MainWindow::askWhatToShare() {
    const bool changing = connection_.sharing();
    const auto current = changing ? std::optional{shared_} : std::nullopt;
    ShareDialog dialog{ScreenCapture::sources(current), connection_.server().maxScreenKbps, this, current};
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto begin = [this, changing, quality = dialog.quality(), sound = dialog.sound()](const auto& source) {
        // Not to begin anew: it may have ended because we are in another channel now.
        if (changing && !connection_.sharing())
            serverPage_->log(tr("Sharing had already ended, so nothing was changed."));
        else
            share(source, quality, sound);
    };
    if (!ScreenCapture::hasToAsk(dialog.source()))
        return begin(dialog.source());
    ScreenCapture::ask(this, [this, begin](const std::optional<ScreenCapture::Source>& source, const QString& reason) {
        if (source)
            begin(*source);
        else if (!reason.isEmpty())
            serverPage_->log(tr("Your screen cannot be shared: %1").arg(reason));
    });
}

void MainWindow::share(const ScreenCapture::Source& source, const ScreenEngine::Quality& quality, bool sound) {
    // Also if a Stream Deck began to share while we were asked what to.
    if (connection_.sharing()) {
        // First of all, so that nothing of it comes after the change.
        capture_.stop();
        soundCapture_.stop();
        connection_.changeSharing(quality, sound);
    } else {
        connection_.startSharing(quality, sound);
    }
    shared_ = source;
    // The connection may have ended meanwhile, or not allow it.
    if (connection_.sharing()) {
        capture_.start(source, quality.fps);
        serverPage_->setSharedSource(source.name, ScreenCapture::isWindow(source));
        if (sound)
            soundCapture_.start(source);
    } else {
        shared_ = {};
    }
}

QString MainWindow::control(const QString& what, const QString& to) {
    // Windows does not see it as input, but whoever presses a key is there.
    away_.noteActivity();
    const bool front = what == QStringLiteral("share") && to == QStringLiteral("front");
    if (!front && to != QStringLiteral("on") && to != QStringLiteral("off") && to != QStringLiteral("toggle"))
        return QStringLiteral("unknown");
    const auto wanted = [&to](bool now) { return to == QStringLiteral("toggle") ? !now : to == QStringLiteral("on"); };
    const auto state = connection_.state();
    // The same as for the keys: whoever mutes while reconnecting must not be heard afterwards.
    if (state != Connection::State::Online && state != Connection::State::Reconnecting)
        return QStringLiteral("not-connected");

    if (what == QStringLiteral("microphone")) {
        const bool now = !connection_.muted() && !connection_.deafened();
        if (const bool on = wanted(now); on != now)
            connection_.setMuted(!on);
        return {};
    }
    if (what == QStringLiteral("sound")) {
        const bool now = !connection_.deafened();
        if (const bool on = wanted(now); on != now)
            connection_.setDeafened(!on);
        return {};
    }
    if (what == QStringLiteral("camera")) {
        const bool on = wanted(connection_.cameraOn());
        if (on != connection_.cameraOn())
            toggleCamera();
        return on == connection_.cameraOn() ? QString{} : QStringLiteral("no-right");
    }
    if (what != QStringLiteral("share"))
        return QStringLiteral("unknown");
    const bool sharing = connection_.sharing();
    if (front && !sharing)
        return QStringLiteral("not-sharing");
    if (!front) {
        const bool on = wanted(sharing);
        if (!on)
            connection_.stopSharing();
        if (on == sharing || !on)
            return {};
        if (!connection_.mayShare())
            return QStringLiteral("no-right");
    }
    const auto source = inFront_();
    if (!source)
        return QStringLiteral("no-window");
    // Said, as nothing changes: the key shows it.
    if (front && ScreenCapture::same(*source, shared_))
        return QStringLiteral("already-shared");
    share(*source, ShareDialog::rememberedQuality(connection_.server().maxScreenKbps), ShareDialog::rememberedSound());
    if (!connection_.sharing())
        return QStringLiteral("no-right");
    // Nobody was asked, and our window may be behind that one: say what the others see now.
    tray_.tell(tr("You are sharing this window now"), source->name);
    return {};
}

void MainWindow::tellRemote() {
    const auto state = connection_.state();
    RemoteControl::State told;
    told.connected = state == Connection::State::Online || state == Connection::State::Reconnecting;
    if (told.connected) {
        told.microphone = !connection_.muted() && !connection_.deafened();
        told.sound = !connection_.deafened();
        told.camera = connection_.cameraOn();
        told.share = connection_.sharing();
        told.mayCamera = connection_.mayShowCamera();
        told.mayShare = connection_.mayShare();
    }
    remote_.setState(told);
}

void MainWindow::askAboutRemote() {
    if (settings_.remoteControl || remoteBox_)
        return;
    // It could not be answered behind another question.
    if (QApplication::activeModalWidget()) {
        QTimer::singleShot(std::chrono::seconds{1}, this, &MainWindow::askAboutRemote);
        return;
    }
    remoteBox_ = new QMessageBox{QMessageBox::Question, tr("Stream Deck"),
                                 tr("A Stream Deck wants to control OpenSpeak. Its keys could then turn microphone, "
                                    "sound and camera on and off and share the window in front, without asking again. "
                                    "Allow this? You can change it in the settings."),
                                 QMessageBox::Yes | QMessageBox::No, this};
    remoteBox_->setObjectName("remoteBox");
    remoteBox_->setAttribute(Qt::WA_DeleteOnClose);
    remoteBox_->setDefaultButton(QMessageBox::No);
    connect(remoteBox_, &QMessageBox::finished, this, [this](int answer) {
        settings_.remoteControl = answer == QMessageBox::Yes;
        settings_.save();
        remote_.setAllowed(settings_.remoteControl);
    });
    // Not to stop everything else until it is answered.
    remoteBox_->setModal(false);
    remoteBox_->show();
}

void MainWindow::toggleCamera() {
    if (connection_.cameraOn()) {
        connection_.stopCamera();
        return;
    }
    connection_.startCamera();
    // The connection may not allow it.
    if (connection_.cameraOn())
        cameraCapture_.start(settings_.cameraDevice);
}

void MainWindow::turnCamera(int quarters) {
    settings_.cameraDegrees = (((settings_.cameraDegrees + quarters * 90) % 360) + 360) % 360;
    cameraCapture_.setTurn(settings_.cameraDegrees, settings_.cameraMirror);
    settings_.save();
}

void MainWindow::mirrorCamera(bool mirror) {
    settings_.cameraMirror = mirror;
    cameraCapture_.setTurn(settings_.cameraDegrees, settings_.cameraMirror);
    settings_.save();
}

void MainWindow::chooseCamera(const QString& id) {
    if (id == settings_.cameraDevice)
        return;
    settings_.cameraDevice = id;
    if (connection_.cameraOn())
        cameraCapture_.start(id);
    settings_.save();
}

void MainWindow::showDeviceMenu(ServerPage::Device device, const QPoint& where, bool above) {
    QMenu menu{this};
    fillDeviceMenu(menu, device);
    if (!above) {
        menu.exec(where);
        return;
    }
    // A second click on the arrow closes the menu, and must not open it again.
    menu.setAttribute(Qt::WA_NoMouseReplay);
    menu.ensurePolished();
    menu.exec(where - QPoint{0, menu.sizeHint().height() + 4});
}

void MainWindow::fillDeviceMenu(QMenu& menu, ServerPage::Device device) {
    QList<MenuParts::Device> devices;
    if (device == ServerPage::Device::Camera) {
        for (const auto& camera : CameraCapture::devices())
            devices.append({camera.id, camera.name});
        MenuParts::addDevices(menu, devices, devices.isEmpty() ? QString{} : devices.first().name, settings_.cameraDevice,
                              tr("Chosen camera (not connected)"), [this](const QString& id) { chooseCamera(id); });
        menu.addSeparator();
        fillCameraMenu(menu);
        menu.addAction(tr("Settings…"), this, [this] { openSettings(SettingsDialog::Page::Window); });
        return;
    }

    const bool microphone = device == ServerPage::Device::Microphone;
    auto& chosen = microphone ? settings_.microphone : settings_.speaker;
    auto& percent = microphone ? settings_.microphonePercent : settings_.speakerPercent;
    QString standard;
    for (const auto& info : audio_.devices(microphone)) {
        // By their names, as nothing else stays the same.
        const auto name = QString::fromStdString(info.name);
        devices.append({name, name});
        if (info.isDefault)
            standard = name;
    }
    MenuParts::addDevices(menu, devices, standard, chosen, tr("%1 (not connected)").arg(chosen),
                          [this, &chosen](const QString& name) {
                              chosen = name;
                              audio_.apply(settings_);
                              settings_.save();
                          });
    menu.addSeparator();
    MenuParts::addVolume(menu, percent, [this, &percent](int value) {
        percent = value;
        audio_.apply(settings_);
    });
    if (microphone)
        MenuParts::addLevel(menu, [this] { return audio_.engine().microphoneDb(); },
                            settings_.gate.mode == TransmitMode::VoiceActivation
                                ? std::optional{static_cast<int>(settings_.gate.thresholdDb)}
                                : std::nullopt);
    // Not with every step of the slider.
    connect(&menu, &QMenu::aboutToHide, this, [this] { settings_.save(); });
    menu.addSeparator();
    menu.addAction(tr("Settings…"), this, [this] { openSettings(); });
}

void MainWindow::fillCameraMenu(QMenu& menu) {
    menu.addAction(tr("Turn to the right"), this, [this] { turnCamera(1); });
    menu.addAction(tr("Turn to the left"), this, [this] { turnCamera(-1); });
    auto* mirror = menu.addAction(tr("Mirror"));
    mirror->setCheckable(true);
    mirror->setChecked(settings_.cameraMirror);
    connect(mirror, &QAction::toggled, this, &MainWindow::mirrorCamera);
    auto* reset = menu.addAction(tr("As the camera sees it"), this, [this] {
        turnCamera(-settings_.cameraDegrees / 90);
        mirrorCamera(false);
    });
    reset->setEnabled(settings_.cameraDegrees != 0 || settings_.cameraMirror);
    menu.addSeparator();
    // The own picture is shown there, to see what the others see.
    menu.addAction(tr("Show the cameras"), this, &MainWindow::showCameras);
}

void MainWindow::showCameras() {
    if (!meeting_) {
        meeting_ = std::make_unique<MeetingWindow>();
        // Like the screens, which tests keep off the screen.
        meeting_->setAttribute(Qt::WA_DontShowOnScreen, screenWindows_.front()->testAttribute(Qt::WA_DontShowOnScreen));
        connect(meeting_.get(), &MeetingWindow::shownChanged, this,
                [this] {
                    // A closed window still follows who is there, but needs no pictures.
                    if (meeting_->isVisible())
                        connection_.watchCameras(QStringLiteral("meeting"), meeting_->shown());
                });
        connect(meeting_.get(), &MeetingWindow::closedByUser, this,
                [this] { connection_.watchCameras(QStringLiteral("meeting"), {}); });
    }
    updateCameras();
    meeting_->show();
    meeting_->raise();
    meeting_->activateWindow();
    connection_.watchCameras(QStringLiteral("meeting"), meeting_->shown());
    meetingTimer_.start();
}

void MainWindow::updateCameras() {
    const auto& server = connection_.server();
    if (meeting_) {
        std::vector<MeetingWindow::Person> people;
        for (const auto& [id, user] : server.users)
            if (connection_.mayWatchCamera(user))
                people.push_back({id, QString::fromStdString(user.nickname)});
        meeting_->setRoom(connection_.cameraRoom());
        meeting_->setPeople(std::move(people));
        if (!connection_.cameraOn())
            meeting_->setOwnPicture({});
    }
    // Webcams over the screens of those sharing them.
    std::vector<std::uint32_t> pip;
    if (!settings_.pipHidden)
        for (const auto id : connection_.watching())
            if (const auto user = server.users.find(id); user != server.users.end() && connection_.mayWatchCamera(user->second))
                pip.push_back(id);
    connection_.watchCameras(QStringLiteral("pip"), std::move(pip));
}

ScreenWindow* MainWindow::newScreenWindow() {
    auto* window = screenWindows_.emplace_back(std::make_unique<ScreenWindow>()).get();
    // Like the first, which tests keep off the screen.
    if (screenWindows_.size() > 1)
        window->setAttribute(Qt::WA_DontShowOnScreen, screenWindows_.front()->testAttribute(Qt::WA_DontShowOnScreen));
    connect(window, &ScreenWindow::closedByUser, this, [this, window] {
        // A copy, as each one that ends changes what the window shows.
        const auto screens = window->screens();
        for (const auto& screen : screens)
            connection_.stopWatching(screen.sharer);
    });
    // Pictures for the graphics card are of no use then.
    connect(window, &ScreenWindow::drawingFailed, this, [this] { connection_.screen().setDecodeOnCard(false); });
    connect(window, &ScreenWindow::stopRequested, this,
            [this](std::uint32_t sharer) { connection_.stopWatching(sharer); });
    connect(window, &ScreenWindow::volumeChanged, this, [this](std::uint32_t sharer, int percent, bool muted) {
        const auto& users = connection_.server().users;
        if (const auto user = users.find(sharer); user != users.end())
            connection_.setScreenVolumeOf(user->second, percent, muted);
    });
    window->setPip(settings_.pipCorner, settings_.pipLarge, settings_.pipHidden);
    window->setGpu(settings_.screenHardware);
    connect(window, &ScreenWindow::pipRequested, this, [this](Settings::Corner corner, bool large, bool hidden) {
        settings_.pipCorner = corner;
        settings_.pipLarge = large;
        settings_.pipHidden = hidden;
        settings_.save();
        for (const auto& w : screenWindows_)
            w->setPip(corner, large, hidden);
        updateCameras();
    });
    connect(window, &ScreenWindow::togetherRequested, this, [this](bool together) {
        settings_.screensTogether = together;
        settings_.save();
        // Later, as the window that asked is still in its menu.
        QTimer::singleShot(0, this, &MainWindow::showWatching);
    });
    return window;
}

std::vector<ScreenWindow*> MainWindow::screenWindows() const {
    std::vector<ScreenWindow*> result;
    for (const auto& window : screenWindows_)
        if (!window->screens().empty())
            result.push_back(window.get());
    return result;
}

bool MainWindow::looksOn() const {
    const auto open = [](const QWidget& window) { return window.isVisible() && !window.isMinimized(); };
    return std::ranges::any_of(screenWindows(), [&](const auto* window) { return open(*window); }) ||
           (meeting_ && open(*meeting_) && !connection_.cameras().empty());
}

void MainWindow::showWatching() {
    updateCameras();
    const auto& users = connection_.server().users;
    const auto& watching = connection_.watching();
    std::erase_if(pictures_, [&](const auto& p) { return std::ranges::find(watching, p.first) == watching.end(); });
    std::vector<ScreenWindow::Screen> screens;
    for (const auto id : watching) {
        const auto user = users.find(id);
        screens.push_back({id, user != users.end() ? QString::fromStdString(user->second.nickname) : QString{}});
    }

    // Which window shows what. Each screen stays in the window it is already in, if it can.
    const bool together = settings_.screensTogether;
    std::vector<std::vector<ScreenWindow::Screen>> plan(screenWindows_.size());
    if (together) {
        plan[0] = screens;
    } else {
        std::vector<ScreenWindow::Screen> placeLater;
        for (const auto& screen : screens) {
            const auto window = std::ranges::find_if(screenWindows_, [&](const auto& w) {
                return w->screens().size() == 1 && w->shows(screen.sharer);
            });
            if (window != screenWindows_.end())
                plan[static_cast<std::size_t>(window - screenWindows_.begin())] = {screen};
            else
                placeLater.push_back(screen);
        }
        for (const auto& screen : placeLater) {
            auto free = std::ranges::find_if(plan, [](const auto& p) { return p.empty(); });
            if (free == plan.end()) {
                newScreenWindow();
                plan.emplace_back();
                free = std::prev(plan.end());
            }
            *free = {screen};
        }
    }
    for (std::size_t i = 0; i < screenWindows_.size(); ++i) {
        auto& window = *screenWindows_[i];
        for (const auto& screen : plan[i])
            if (const auto user = users.find(screen.sharer); user != users.end())
                window.setVolume(screen.sharer, connection_.screenVolumeOf(user->second),
                                 connection_.screenMutedOf(user->second));
        window.setScreens(plan[i], together);
        for (const auto& screen : plan[i])
            if (const auto picture = pictures_.find(screen.sharer); picture != pictures_.end())
                window.setPicture(screen.sharer, picture->second);
    }
}

void MainWindow::openSettings(SettingsDialog::Page page) {
    SettingsDialog dialog{settings_, audio_, this};
    dialog.showPage(page);
    connect(&dialog, &SettingsDialog::changed, this, &MainWindow::applyDialog);
    connect(&dialog, &SettingsDialog::updateCheckRequested, this, [this] { checkForUpdates(true); });
    // Asking for a name belongs to connecting, not to the settings.
    if (!profile_)
        profile_ = loadProfile();
    const auto showProfile = [this, &dialog] {
        dialog.showProfile(profile_ ? QString::fromStdString(profile_->name) : QString{});
        // It is another one on every server, so there is none to show without a connection.
        const auto* self = connection_.self();
        dialog.showFingerprint(self ? QString::fromStdString(self->fingerprint) : QString{},
                               QString::fromStdString(connection_.server().serverName));
    };
    showProfile();
    connect(&connection_, &Connection::serverChanged, &dialog, showProfile);
    connect(&connection_, &Connection::stateChanged, &dialog, showProfile);
    connect(&dialog, &SettingsDialog::exportProfileRequested, this, [this, &dialog] {
        if (profile_)
            exportProfileTo(&dialog, *profile_);
    });
    connect(&dialog, &SettingsDialog::importProfileRequested, this, [this, &dialog, showProfile] {
        const auto answer = QMessageBox::question(
            &dialog, tr("Import profile"),
            tr("The profile on this computer is replaced, together with the rights it has on servers. "
               "Export it first if you might need it again. Continue?"));
        if (answer != QMessageBox::Yes)
            return;
        if (auto imported = importProfileFrom(&dialog)) {
            profile_ = std::move(*imported);
            showProfile();
            log::info("imported a profile");
        }
    });
    connect(&updates_, &Updates::upToDate, &dialog, [this, &dialog] {
        dialog.showUpdateStatus(tr("You have the newest version."));
        dialog.showLastCheck(settings_.lastUpdateCheck);
    });
    connect(&updates_, &Updates::checkFailed, &dialog, [&dialog](const QString& reason) {
        dialog.showUpdateStatus(tr("Could not check: %1").arg(reason));
    });
    connect(&updates_, &Updates::available, &dialog, [this, &dialog](const Release& release) {
        dialog.showUpdateStatus(tr("OpenSpeak %1 is available, see the main window.").arg(release.version));
        dialog.showLastCheck(settings_.lastUpdateCheck);
    });
    dialog.exec();
    settings_.save();
}

void MainWindow::applyDialog(Settings chosen) {
    // Everything the dialog has no control for may have changed in the meantime, for example by
    // a connection that came up, or by a link.
    chosen.server = settings_.server;
    chosen.servers = settings_.servers;
    chosen.nickname = settings_.nickname;
    chosen.skippedVersion = settings_.skippedVersion;
    chosen.lastUpdateCheck = settings_.lastUpdateCheck;
    chosen.desktopKeys = settings_.desktopKeys;
    chosen.screensTogether = settings_.screensTogether;
    chosen.pipCorner = settings_.pipCorner;
    chosen.pipLarge = settings_.pipLarge;
    chosen.pipHidden = settings_.pipHidden;
    applySettings(chosen);
}

void MainWindow::applySettings(const Settings& settings) {
    const bool otherCamera = settings.cameraDevice != settings_.cameraDevice;
    settings_ = settings;
    if (otherCamera && connection_.cameraOn())
        cameraCapture_.start(settings_.cameraDevice);
    audio_.apply(settings_);
    sounds_.apply(settings_);
    remote_.setAllowed(settings_.remoteControl);
    // Answered in the settings.
    if (settings_.remoteControl && remoteBox_)
        remoteBox_->deleteLater();
    applyTheme(settings_.theme, font_, settings_.textPercent);
    // Tests choose for themselves, whatever the computer is doing.
    away_.setMinutes(useDevices_ ? settings_.awayMinutes : 0);
    connection_.setTransferLimits(settings_.uploads, settings_.downloads);
    connection_.screen().setHardware(settings_.screenHardware);
    connection_.camera().setHardware(settings_.screenHardware);
    connection_.screen().setDecodeOnCard(settings_.screenHardware && ScreenWindow::canDrawFromCard());
    for (const auto& window : screenWindows_)
        window->setGpu(settings_.screenHardware);
    cameraCapture_.setTurn(settings_.cameraDegrees, settings_.cameraMirror);
    showKeys();
    serverPage_->setButtonTexts(settings_.buttonTexts);
    // Tests check by hand.
    const bool checkUpdates = useDevices_ && settings_.checkUpdates && updatesSupported() && !updatesForbidden();
    if (!checkUpdates)
        updateTimer_.stop();
    else if (!updateTimer_.isActive())
        updateTimer_.start();
}

void MainWindow::showKeys() {
    serverPage_->setWhisperKey(audio_.keyName(KeyAction::Whisper));
    serverPage_->setPriorityKey(audio_.keyName(KeyAction::Priority));
    switch (settings_.gate.mode) {
    case TransmitMode::VoiceActivation:
        serverPage_->setTransmitHint(tr("Transmits when you speak"));
        break;
    case TransmitMode::PushToTalk: {
        const auto key = audio_.keyName(KeyAction::Talk);
        serverPage_->setTransmitHint(key.isEmpty() ? tr("Choose a key to talk in the settings")
                                                   : tr("Hold %1 to talk").arg(key));
        break;
    }
    case TransmitMode::Continuous:
        serverPage_->setTransmitHint(tr("Always transmits"));
        break;
    }
}

void MainWindow::checkForUpdates(bool asked) {
    if (updatesSupported() && !updatesForbidden())
        updates_.check(asked);
}

void MainWindow::offerUpdate(const Release& found, bool asked) {
    auto release = found;
    if (!updatesInstallable())
        release.installer.clear();  // The page has it.
    if (!asked && release.version == settings_.skippedVersion)
        return;
    // What is already on its way stays.
    if (offered_ && offered_->version == release.version) {
        if (!installer_.isEmpty()) {
            showUpdate(UpdateStep::Ready);
            return;
        }
        if (updates_.downloading()) {
            if (asked)
                showUpdate(UpdateStep::Downloading);
            return;
        }
    }
    offered_ = release;
    installer_.clear();
    installNow_ = false;
    installOnQuit_ = false;
    if (release.installer.isEmpty()) {
        showUpdate(UpdateStep::Offered);
        return;
    }
    // Comes in the background, and is offered once it is here. Asked for, it shows how far it is.
    if (asked)
        showUpdate(UpdateStep::Downloading);
    updates_.download(release);
}

void MainWindow::installOnQuit() {
    if (sessionEnding_ || !installOnQuit_ || installer_.isEmpty() || !offered_)
        return;
    installOnQuit_ = false;
    const auto intact = lockInstaller(installer_, offered_->sha256);
    if (!intact) {
        log::error("the installer is not the one that was downloaded any more, not installing it");
        return;
    }
    log::info("installing OpenSpeak " + offered_->version.toStdString() + " on quitting");
    if (!install_(installer_, false))
        log::error("that did not work");
}

void MainWindow::installUpdate() {
    const auto state = connection_.state();
    if (state == Connection::State::Online || state == Connection::State::Reconnecting) {
        const auto answer = QMessageBox::question(
            this, tr("Update OpenSpeak"),
            tr("Installing OpenSpeak %1 disconnects you for a moment. Install it now?").arg(offered_->version));
        if (answer != QMessageBox::Yes) {
            showUpdate(UpdateStep::Ready);
            return;
        }
    }
    // It may have waited for days in a folder that every program of this user can write to.
    const auto intact = lockInstaller(installer_, offered_->sha256);
    if (!intact) {
        log::error("the installer is not the one that was downloaded any more, not starting it");
        installer_.clear();
        installOnQuit_ = false;
        showUpdate(UpdateStep::Failed, tr("the downloaded file was changed or is gone; it is fetched again next time"));
        return;
    }
    log::info("starting the installer of OpenSpeak " + offered_->version.toStdString());
    if (!install_(installer_, true)) {
        showUpdate(UpdateStep::Failed, ownAppImage().isEmpty() ? tr("the installer could not be started")
                                                               : tr("the file of OpenSpeak cannot be replaced"));
        return;
    }
    // It ends this program, which must not start another one on the way out.
    installOnQuit_ = false;
}

void MainWindow::showUpdate(UpdateStep step, const QString& reason) {
    updateBar_->setVisible(step != UpdateStep::Hidden && offered_);
    if (!offered_)
        return;
    const auto version = offered_->version;
    updateProgress_->setVisible(step == UpdateStep::Downloading);
    updateNow_->setVisible(step != UpdateStep::Downloading);
    updateOnQuit_->setVisible(step == UpdateStep::Ready && !installOnQuit_);
    updateNotes_->setVisible(!offered_->page.isEmpty() || !offered_->notes.isEmpty());
    updateSkip_->setVisible((step == UpdateStep::Offered || step == UpdateStep::Ready) && !installOnQuit_);
    updateLater_->setText(step == UpdateStep::Downloading ? tr("Cancel") : tr("Later"));
    switch (step) {
    case UpdateStep::Hidden:
        break;
    case UpdateStep::Offered:
        updateText_->setText(tr("OpenSpeak %1 is available. You have %2.").arg(version, QStringLiteral(OPENSPEAK_VERSION)));
        updateNow_->setText(offered_->installer.isEmpty() ? tr("Download") : tr("Update now"));
        break;
    case UpdateStep::Downloading:
        updateText_->setText(tr("Downloading OpenSpeak %1…").arg(version));
        updateProgress_->setRange(0, 0);
        break;
    case UpdateStep::Ready:
        updateText_->setText(installOnQuit_ ? tr("OpenSpeak %1 is installed when you quit OpenSpeak.").arg(version)
                                            : tr("OpenSpeak %1 is ready to be installed. You have %2.")
                                                  .arg(version, QStringLiteral(OPENSPEAK_VERSION)));
        updateNow_->setText(tr("Install now"));
        break;
    case UpdateStep::Failed:
        updateText_->setText(tr("OpenSpeak %1 could not be installed: %2").arg(version, reason));
        updateNow_->setText(tr("Try again"));
        break;
    }
}

bool MainWindow::speaks() {
    const auto& engine = audio_.engine();
    return engine.transmitting() && (settings_.gate.mode != TransmitMode::Continuous ||
                                     engine.microphoneDb() >= settings_.gate.thresholdDb);
}

Tray::Speech MainWindow::speech() {
    const auto* self = connection_.self();
    if (!self || self->silenced || !connection_.voiceReady() || !speaks())
        return Tray::Speech::None;
    if (audio_.engine().whispering())
        return Tray::Speech::Whispering;
    return connection_.can(permission::kSpeak, self->channelId) ? Tray::Speech::Speaking : Tray::Speech::None;
}

void MainWindow::showState() {
    const auto state = connection_.state();
    if (state == Connection::State::Online)
        speechTimer_.start();
    else
        speechTimer_.stop();
    // A server that worked goes to the top of the list.
    if (state == Connection::State::Online && !std::exchange(wasOnline_, true)) {
        settings_.remember(settings_.server);
        if (auto* saved = settings_.saved(settings_.server)) {
            saved->nickname = settings_.nickname;
            const auto password = connectPage_->password();
            saved->password = connectPage_->rememberPassword() && !password.isEmpty() ? protect(password.toUtf8())
                                                                                      : QByteArray{};
        }
        settings_.nameServer(settings_.server, QString::fromStdString(connection_.server().serverName));
        settings_.save();
        connectPage_->setServers(settings_.servers);
    } else if (state != Connection::State::Online && state != Connection::State::Reconnecting) {
        wasOnline_ = false;
    }
    connectPage_->setConnecting(state == Connection::State::Connecting);
    const bool onServer = state == Connection::State::Online || state == Connection::State::Reconnecting;
    pages_->setCurrentWidget(onServer ? static_cast<QWidget*>(serverPage_) : connectPage_);
    showTitle();
}

void MainWindow::nameServer() {
    if (connection_.state() != Connection::State::Online)
        return;
    if (settings_.nameServer(settings_.server, QString::fromStdString(connection_.server().serverName))) {
        settings_.save();
        connectPage_->setServers(settings_.servers);
    }
}

void MainWindow::showTitle() {
    const auto state = connection_.state();
    const bool onServer = state == Connection::State::Online || state == Connection::State::Reconnecting;
    const auto server = QString::fromStdString(connection_.server().serverName);
    setWindowTitle(onServer && !server.isEmpty() ? server + QStringLiteral(" – OpenSpeak")
                                                 : QStringLiteral("OpenSpeak"));
}

}  // namespace openspeak::app

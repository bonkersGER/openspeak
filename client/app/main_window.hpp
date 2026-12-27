#pragma once

#include <QFont>
#include <QMainWindow>
#include <QPointer>
#include <QTimer>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>
#include <optional>

#include "app/audio.hpp"
#include "app/away.hpp"
#include "app/connection.hpp"
#include "app/camera_capture.hpp"
#include "app/remote_control.hpp"
#include "app/screen_capture.hpp"
#include "app/server_page.hpp"
#include "app/sound_capture.hpp"
#include "app/settings.hpp"
#include "app/settings_dialog.hpp"
#include "app/sounds.hpp"
#include "app/tray.hpp"
#include "app/updates.hpp"
#include "core/profile.hpp"

class QLabel;
class QMenu;
class QMessageBox;
class QProgressBar;
class QPushButton;
class QStackedWidget;

namespace openspeak::app {

class ConnectPage;
class MeetingWindow;
class ScreenWindow;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    /// `useDevices` is off in tests, which must not touch microphone or speakers.
    explicit MainWindow(bool useDevices = true, QWidget* parent = nullptr);
    ~MainWindow() override;

    Connection& connection() { return connection_; }
    AwayDetector& awayDetector() { return away_; }
    Audio& audio() { return audio_; }
    /// The first; with each screen in its own, that of the screen watched first.
    ScreenWindow& screenWindow() { return *screenWindows_.front(); }
    /// Those that show screens right now.
    std::vector<ScreenWindow*> screenWindows() const;
    /// Whether screens or webcams of others are on show, in a window that is not minimized.
    bool looksOn() const;
    Sounds& sounds() { return sounds_; }
    /// The webcams of the channel; created when first asked for.
    MeetingWindow* meetingWindow() const { return meeting_.get(); }
    CameraCapture& cameraCapture() { return cameraCapture_; }
    /// What the camera button does.
    void toggleCamera();
    /// Turns the own camera picture by quarter turns, clockwise for positive `quarters`.
    void turnCamera(int quarters);
    void mirrorCamera(bool mirror);
    /// Which camera to use; at once if it is on. Empty for the default of the system.
    void chooseCamera(const QString& id);
    void showCameras();
    /// What a right click on the button for a device offers.
    void fillDeviceMenu(QMenu& menu, ServerPage::Device device);
    const Settings& settings() const { return settings_; }

    /// Asks whether there is a newer version. Only a check that was `asked` for offers a version
    /// that was skipped.
    void checkForUpdates(bool asked);
    /// What starts a downloaded installer, or replaces the AppImage; tests replace it. True if that
    /// worked. With `restart`, it also ends the program, which starts again afterwards.
    void setInstaller(std::function<bool(const QString& path, bool restart)> install) { install_ = std::move(install); }
    /// When the program ends: installs an update that is waiting for that.
    void installOnQuit();
    /// Whether whoever started the program shall start it again once it has ended, as another
    /// version. On Windows, the installer does.
    bool restartWanted() const { return restartWanted_; }
    /// Ends the program, even if closing the window does not.
    void quit();
    /// After a crash: offers to open the folder with the `reports`, if there are any.
    void askAboutCrashes(const QStringList& reports);
    /// Who we are on servers. Tests give every window one of its own.
    void setProfile(Profile profile) { profile_ = std::move(profile); }
    /// Joins the server of an "openspeak://" link, asking first unless it is one we know and
    /// nothing else is connected. Returns whether it connects.
    bool openLink(const QString& link);
    /// At the start of the program: connects to the server used last, if the user wants that.
    void connectAtStart();
    /// Shows the window again, whether it is minimized or closed while the program goes on.
    void bringToFront();
    Tray& tray() { return tray_; }
    /// For the Stream Deck; whoever starts the program lets it listen.
    RemoteControl& remoteControl() { return remote_; }
    /// What tells which window is in front; tests replace it.
    void setWindowInFront(std::function<std::optional<ScreenCapture::Source>()> inFront) { inFront_ = std::move(inFront); }
    /// As if this were shared, for tests that show nobody a real screen.
    void setShared(ScreenCapture::Source source) { shared_ = std::move(source); }

Q_SIGNALS:
    /// The program shall end: the window was closed for good, or an installer replaces it.
    void quitRequested();

protected:
    bool event(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void offerUpdate(const Release& release, bool asked);
    void installUpdate();
    /// From the settings dialog, which only knows what the rest was when it was opened.
    void applyDialog(Settings chosen);
    /// Tells everywhere which keys there are.
    void showKeys();
    /// The bar above everything else that tells about a new version.
    enum class UpdateStep { Hidden, Offered, Downloading, Ready, Failed };
    void showUpdate(UpdateStep step, const QString& reason = {});

    void connectToServer();
    /// Asks once whether to trust a certificate the server made for itself.
    void askToTrust(const ServerAddress& server, const QString& fingerprint);
    /// Asks whether a server may be one that is known from other addresses.
    void askAboutPublicCertificate(const ServerAddress& server);
    void askAboutKnownServer(const ServerAddress& server, const QString& serverId, const QStringList& hosts);
    /// Whether a key from a link may replace the one trusted so far; trusts it if so.
    bool askToTrustLink(const ServerAddress& address);
    void openSettings(SettingsDialog::Page page = SettingsDialog::Page::Voice);
    void askWhatToShare();
    /// Begins to share, or changes to this if something is shared already.
    void share(const ScreenCapture::Source& source, const ScreenEngine::Quality& quality, bool sound);
    /// See RemoteControl::Handler.
    QString control(const QString& what, const QString& to);
    void tellRemote();
    /// Asks once whether a Stream Deck may control us.
    void askAboutRemote();
    void showWatching();
    /// Who the meeting window shows, and which webcams are drawn over screens.
    void updateCameras();
    void showDeviceMenu(ServerPage::Device device, const QPoint& where, bool above);
    void fillCameraMenu(QMenu& menu);
    ScreenWindow* newScreenWindow();
    void applySettings(const Settings& settings);
    void showState();
    /// Whether we say something. Whoever always sends does so only while there is something to hear.
    bool speaks();
    /// Who hears that.
    Tray::Speech speech();
    void showTitle();
    /// Notes the name of the server we are on in the list of servers.
    void nameServer();

    bool useDevices_;
    Settings settings_;
    /// Created when first needed, unless the program did so at its start.
    std::optional<Profile> profile_;
    Audio audio_;
    Connection connection_;
    Sounds sounds_;
    AwayDetector away_;
    Tray tray_;
    QTimer speechTimer_;  ///< Tells the tray whether we speak, also while the window is closed.
    RemoteControl remote_;
    QPointer<QMessageBox> remoteBox_;  ///< While that is asked.
    std::function<std::optional<ScreenCapture::Source>()> inFront_ = [] { return ScreenCapture::inFront(); };
    bool quitting_ = false;  ///< Closing the window must not be refused any more.
    QFont font_;  ///< Of the system, which the chosen text size is a share of.
    bool wasOnline_ = false;
    ScreenCapture capture_;
    ScreenCapture::Source shared_;  ///< While sharing.
    SoundCapture soundCapture_;
    CameraCapture cameraCapture_;
    std::unique_ptr<MeetingWindow> meeting_;
    /// Who speaks, for the meeting window while it is open.
    QTimer meetingTimer_;
    /// Never fewer than one. Those not needed are hidden, not destroyed, as they may be
    /// what asked for the change.
    std::vector<std::unique_ptr<ScreenWindow>> screenWindows_;
    std::map<std::uint32_t, SharedPicture> pictures_;  ///< The last of each screen we watch.
    QStackedWidget* pages_;
    ConnectPage* connectPage_;
    ServerPage* serverPage_;

    Updates updates_;
    QTimer updateTimer_;
    std::optional<Release> offered_;
    QString installer_;    ///< Downloaded and checked.
    bool installNow_ = false;    ///< Installs as soon as the download is done.
    bool installOnQuit_ = false;
    bool restartWanted_ = false;
    bool sessionEnding_ = false;  ///< Windows shuts down, or ends this program for an installer.
    std::function<bool(const QString&, bool)> install_;
    QWidget* updateBar_;
    QLabel* updateText_;
    QProgressBar* updateProgress_;
    QPushButton* updateNow_;
    QPushButton* updateOnQuit_;
    QPushButton* updateNotes_;
    QPushButton* updateLater_;
    QPushButton* updateSkip_;
};

}  // namespace openspeak::app

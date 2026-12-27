#include <QApplication>
#include <QFile>
#include <QIcon>
#include <QImageReader>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSettings>
#include <QSocketNotifier>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTimer>
#include <QTranslator>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#ifdef Q_OS_WIN
#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>
#else
#include <fcntl.h>
#include <linux/close_range.h>
#include <unistd.h>

#include <csignal>
#endif

#include "app/first_picture.hpp"
#include "app/log_file.hpp"
#include "app/main_window.hpp"
#include "app/menu_entry.hpp"
#include "app/updates.hpp"

namespace {

/// Prints the version, and checks that the parts loaded at runtime are there: the
/// installer test runs this. A program without a console has nowhere to print unless its
/// output is redirected or it borrows the console it was started from.
int printVersion() {
#ifdef Q_OS_WIN
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    if ((output == nullptr || output == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::FILE* ignored = nullptr;
        freopen_s(&ignored, "CONOUT$", "w", stdout);
        freopen_s(&ignored, "CONOUT$", "w", stderr);
    }
#endif
    std::printf("OpenSpeak %s\n", OPENSPEAK_VERSION);
    const char* missing = nullptr;
    if (!QImageReader::supportedImageFormats().contains("svg"))
        missing = "the plugin for SVG pictures";
    else if (QIcon{QStringLiteral(":/icons/openspeak.svg")}.pixmap(32).isNull())
        missing = "the plugin for SVG icons";
    else if (!QSslSocket::supportsSsl())
        missing = "the plugin for encryption, which the search for updates needs,";
    if (missing)
        std::fprintf(stderr, "%s is missing\n", missing);
    std::fflush(stdout);
    std::fflush(stderr);
    return missing ? 1 : 0;
}

/// What the program was started with, without its own name.
QStringList givenArguments(int argc, char** argv) {
    QStringList given;
#ifdef Q_OS_WIN
    int count = 0;
    if (auto** all = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i)
            given << QString::fromWCharArray(all[i]);
        LocalFree(all);
    }
    (void)argc, (void)argv;
#else
    for (int i = 1; i < argc; ++i)
        given << QString::fromLocal8Bit(argv[i]);
#endif
    return given;
}

/// For the test of crash reports: breaks down the way named, with something on the stack that the
/// report must not contain.
int crashOnPurpose(const QString& how) {
    openspeak::log::info("crashing on purpose: " + how.toStdString());
    volatile unsigned char secret[32];
    for (unsigned char i = 0; i < 32; ++i)
        secret[i] = static_cast<unsigned char>(0xa5 ^ i * 7);
    if (secret[0] == 0xa5 && how == QStringLiteral("abort"))
        std::abort();
    *static_cast<volatile int*>(nullptr) = 1;
    return 0;
}

/// The size of everything in the window, chosen in the settings. Qt takes it only before it starts,
/// and only if nobody set it from outside. True if it did something.
bool applyScale() {
    if (qEnvironmentVariableIsSet("QT_SCALE_FACTOR"))
        return false;
    const int percent = QSettings{}.value(QStringLiteral("view/scalePercent"), 100).toInt();
    return percent != 100 && percent >= 50 && percent <= 300 &&
           qputenv("QT_SCALE_FACTOR", QByteArray::number(percent / 100.0));
}

/// Where a running OpenSpeak takes links that the system opens in a new one, for this user.
QString linkServerName() {
#ifdef Q_OS_WIN
    return QStringLiteral("OpenSpeak-links-") + qEnvironmentVariable("USERNAME");
#else
    // In a folder that nobody else gets into.
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + QStringLiteral("/OpenSpeak-links");
#endif
}

/// What a running OpenSpeak needs to come to the front in our place: the user has just clicked
/// something that started this one.
void passFocus([[maybe_unused]] QLocalSocket& socket) {
#ifdef Q_OS_WIN
    AllowSetForegroundWindow(ASFW_ANY);
#else
    if (const auto token = qgetenv("XDG_ACTIVATION_TOKEN"); !token.isEmpty() && !token.contains('\n'))
        socket.write("token " + token + '\n');
#endif
}

/// Hands the link to an OpenSpeak that runs already. True if one took it.
bool passToRunning(const QString& link) {
    QLocalSocket socket;
    socket.connectToServer(linkServerName());
    if (!socket.waitForConnected(1000))
        return false;
    passFocus(socket);
    socket.write(link.toUtf8() + '\n');
    const bool sent = socket.waitForBytesWritten(2000);
    socket.disconnectFromServer();
    return sent;
}

/// Brings back the window of an OpenSpeak that runs in the notification area only. True if there
/// was one: whoever starts the program then wants that one, not a second.
bool wakeRunning() {
    QLocalSocket socket;
    socket.connectToServer(linkServerName());
    if (!socket.waitForConnected(1000))
        return false;
    passFocus(socket);
    socket.write("show\n");
    return socket.waitForBytesWritten(2000) && socket.waitForReadyRead(2000) && socket.readAll().startsWith("shown");
}

/// Takes links from programs started later, see passToRunning.
void receiveLinks(QLocalServer& server, openspeak::app::MainWindow& window) {
    server.setSocketOptions(QLocalServer::UserAccessOption);
    const auto name = linkServerName();
    bool listening = server.listen(name);
#ifndef Q_OS_WIN
    // One that crashed has left its socket behind, and nobody answers there.
    if (QLocalSocket other; !listening && server.serverError() == QAbstractSocket::AddressInUseError) {
        other.connectToServer(name);
        listening = !other.waitForConnected(1000) && QLocalServer::removeServer(name) && server.listen(name);
    }
#endif
    if (!listening) {
        // Another OpenSpeak of this user takes them already.
        openspeak::log::info("not taking links: " + server.errorString().toStdString());
        return;
    }
    QObject::connect(&server, &QLocalServer::newConnection, &server, [&server, &window] {
        while (auto* socket = server.nextPendingConnection()) {
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QLocalSocket::readyRead, &window, [socket, &window] {
                while (socket->canReadLine()) {
                    const auto line = QString::fromUtf8(socket->readLine(4096)).trimmed();
                    if (line.startsWith(QStringLiteral("token "))) {
                        qputenv("XDG_ACTIVATION_TOKEN", line.sliced(6).toUtf8());  // Qt looks for it there.
                    } else if (line == QStringLiteral("show")) {
                        const bool closed = !window.isVisible();
                        if (closed)
                            window.bringToFront();
                        socket->write(closed ? "shown\n" : "open already\n");
                    } else {
                        // May ask the user, and whoever sent the link is gone meanwhile, and the socket with it.
                        window.openLink(line);
                        return;
                    }
                }
            });
        }
    });
}

/// AppRun may have told us where some libraries are. Programs that we start must not look there.
void giveBackLibraryPath() {
    constexpr auto kept = "OPENSPEAK_LIBRARY_PATH", name = "LD_LIBRARY_PATH";
    if (!qEnvironmentVariableIsSet(kept))
        return;
    const auto before = qgetenv(kept).sliced(4);  // After "was:".
    if (before.isEmpty())
        qunsetenv(name);
    else
        qputenv(name, before);
    qunsetenv(kept);
}

#ifndef Q_OS_WIN
int endings[2] = {-1, -1};

/// Whoever logs out or uses "kill" ends the program as if its window had been closed for good: the
/// server hears of it, and an update that waits for the end gets installed.
void endOnSignals(openspeak::app::MainWindow& window) {
    if (pipe2(endings, O_CLOEXEC | O_NONBLOCK) != 0)
        return;
    auto* notifier = new QSocketNotifier{endings[0], QSocketNotifier::Read, &window};
    QObject::connect(notifier, &QSocketNotifier::activated, &window, [notifier, &window] {
        notifier->setEnabled(false);
        openspeak::log::info("asked to end by a signal");
        window.quit();
    });
    struct sigaction action {};
    action.sa_handler = [](int) { [[maybe_unused]] const auto written = write(endings[1], "", 1); };
    // Asked for a second time, it ends in any case.
    action.sa_flags = static_cast<int>(SA_RESETHAND) | SA_RESTART;
    for (const int signal : {SIGTERM, SIGINT, SIGHUP})
        sigaction(signal, &action, nullptr);
}

/// Goes on as the program in the AppImage, which has been replaced. Comes back only if that does
/// not work.
void startReplaced() {
    auto file = QFile::encodeName(openspeak::app::ownAppImage());
    char* arguments[] = {file.data(), nullptr};
    // The old AppImage stays mounted as long as anybody has this open, which nobody needs any more.
    close_range(3, ~0U, CLOSE_RANGE_CLOEXEC);
    execv(file.constData(), arguments);
    openspeak::log::warning("could not start again");
}
#endif

}  // namespace

/// Windows 11 makes the timers of a program coarse while its window is covered or minimized. Then
/// fewer pictures of a shared screen would be sent, just when the game is in front.
void keepTimersExact() {
#ifdef Q_OS_WIN
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    // Older versions of Windows do not know it, and do not need it.
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
#endif
}

int main(int argc, char** argv) {
    keepTimersExact();
    giveBackLibraryPath();
    QApplication::setOrganizationName(QStringLiteral("OpenSpeak"));
    QApplication::setApplicationName(QStringLiteral("OpenSpeak"));
    // The name of our .desktop file, by which desktops know whose windows, keys and permissions these are.
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.bonkersger.OpenSpeak"));
    [[maybe_unused]] const bool scaled = applyScale();
    // Whoever makes a link decides about more than one argument. Qt must not see any: some make it
    // load parts of the program from other folders.
    const auto given = givenArguments(argc, argv);
    int own = 1;
    QApplication app{own, argv};
    QApplication::setApplicationVersion(QStringLiteral(OPENSPEAK_VERSION));
    QApplication::setWindowIcon(QIcon{QStringLiteral(":/icons/openspeak.svg")});
    if (given == QStringList{QStringLiteral("--version")})
        return printVersion();
    // The system starts "openspeak <link>" for a link like openspeak://voice.example.org. If
    // OpenSpeak runs already, that one joins; before logging, whose file a new start replaces.
    QString link;
    if (given.size() == 1 && given[0].startsWith(QStringLiteral("openspeak:"), Qt::CaseInsensitive))
        link = given[0];
    if (!link.isEmpty() ? passToRunning(link) : given.isEmpty() && wakeRunning())
        return 0;
    openspeak::app::startLogging();
    if (given.size() == 2 && given[0] == QStringLiteral("--test-crash"))
        return crashOnPurpose(given[1]);
    openspeak::app::removeUnfilteredReports(openspeak::app::logFolder());

    QTranslator texts, qtTexts;
    if (texts.load(QLocale{}, QStringLiteral("openspeak"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        QApplication::installTranslator(&texts);
    // Those of Qt itself, for example in the menu of text fields. They lie next to the program.
    if (qtTexts.load(QLocale{}, QStringLiteral("qt"), QStringLiteral("_"),
                     QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        QApplication::installTranslator(&qtTexts);

#ifndef Q_OS_WIN
    openspeak::app::menu::refresh();
    if (openspeak::app::menu::offerOnce()) {
        // The desktop has looked for the entry already. Whoever has one gets more from it, see DesktopKeys.
        const auto start = qEnvironmentVariable("APPDIR") + QStringLiteral("/AppRun");
        execv(QFile::encodeName(start).constData(), argv);
        openspeak::log::warning("could not start again");
    }
#endif

    openspeak::app::showWindowsOncePainted(app);
    // The window decides: it may be closed while the program goes on, and other windows may
    // still be open when it ends.
    QApplication::setQuitOnLastWindowClosed(false);
    // Not on the stack, which goes into crash reports: it knows the secret of the profile.
    auto window = std::make_unique<openspeak::app::MainWindow>();
    QObject::connect(window.get(), &openspeak::app::MainWindow::quitRequested, &app, &QApplication::quit,
                     Qt::QueuedConnection);
    window->show();
    QLocalServer links;
    receiveLinks(links, *window);
#ifndef Q_OS_WIN
    endOnSignals(*window);
#else
    window->remoteControl().listenWhenFree(QStringLiteral("OpenSpeak-control-") + qEnvironmentVariable("USERNAME"));
#endif
    if (!link.isEmpty())
        QTimer::singleShot(0, window.get(), [&window, link] { window->openLink(link); });
    else
        QTimer::singleShot(0, window.get(), &openspeak::app::MainWindow::connectAtStart);
    openspeak::app::watchForHangs();
    window->askAboutCrashes(openspeak::app::newCrashReports(openspeak::app::logFolder()));
    const int result = QApplication::exec();
    openspeak::log::info("OpenSpeak ended");
#ifndef Q_OS_WIN
    if (window->restartWanted()) {
        links.close();
        window.reset();  // Leaves the server, the devices and the screen first.
        if (scaled)
            qunsetenv("QT_SCALE_FACTOR");  // It may have changed since.
        startReplaced();
    }
#endif
    return result;
}

// Drives the real windows against a real server, without showing them or using the
// sound card. Needs server/target/release/openspeak-server, or its path in
// OPENSPEAK_SERVER; skipped otherwise. The test of accounts gives the server an SQLite file of
// its own. With OPENSPEAK_SCREENSHOTS=<folder> it also
// saves pictures of what it sees, in OPENSPEAK_LANGUAGE (en, de) and OPENSPEAK_COLORS
// (light, dark). With OPENSPEAK_CAPTURE set it briefly shows a window and captures that.

#include <QApplication>
#include <QBuffer>
#include <QMouseEvent>
#include <QCheckBox>
#include <QDateTime>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QLocalSocket>
#include <QListWidget>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QPainter>
#include <QTabWidget>
#include <QTextBrowser>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QScrollBar>
#include <QSlider>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QCryptographicHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <QUdpSocket>
#include <QTreeWidget>
#include <QMimeData>
#include <QDropEvent>

#include <chrono>

#include <algorithm>
#include <atomic>
#include <numbers>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>

#ifdef Q_OS_WIN
#include <windows.h>
// After windows.h, which it needs.
#include <d3d11_4.h>
#include <dwmapi.h>
#include <psapi.h>
#include <wrl/client.h>

#include "core/gpu_frame_windows.hpp"
// A macro of the Windows headers, a name here.
#undef small
#else
#include <unistd.h>
#endif

#include "app/level_meter.hpp"
#include "app/log_file.hpp"
#include "app/connect_page.hpp"
#include "app/connection_stats.hpp"
#include "app/connection_status.hpp"
#include "app/main_window.hpp"
#include "app/meeting_window.hpp"
#include "app/message_input.hpp"
#include "app/chat.hpp"
#include "app/remote_control.hpp"
#include "app/screen_window.hpp"
#include "app/secrets.hpp"
#include "app/server_finder.hpp"
#include "app/server_page.hpp"
#include "app/profile_store.hpp"
#include "app/settings_dialog.hpp"
#include "app/sounds.hpp"
#include "app/first_picture.hpp"
#include "app/icons.hpp"
#include "app/share_dialog.hpp"
#include "app/sound_capture.hpp"
#include "app/updates.hpp"
#include "app/video_view.hpp"
#include "core/audio_engine.hpp"
#include "core/h264_codec.hpp"
#include "core/session.hpp"

using namespace openspeak;
using namespace openspeak::app;

namespace {

QString serverProgram() {
    const auto configured = qEnvironmentVariable("OPENSPEAK_SERVER");
    return configured.isEmpty() ? QStandardPaths::findExecutable(
                                      QStringLiteral("openspeak-server"),
                                      {QStringLiteral(OPENSPEAK_SOURCE_DIR "/../server/target/release")})
                                : configured;
}

constexpr Theme kThemes[]{Theme::System, Theme::Black, Theme::NightBlue, Theme::TealDark, Theme::TealLight};

void picture(QWidget& widget, const QString& name) {
    const auto folder = qEnvironmentVariable("OPENSPEAK_SCREENSHOTS");
    if (!folder.isEmpty())
        widget.grab().save(QDir{folder}.filePath(name + QStringLiteral(".png")));
}

/// The windows that open while it exists. A widget made visible before it has a parent is one of them
/// for a moment, and flashes up on the screen.
struct OpenedWindows : QObject {
    QStringList names;

    OpenedWindows() { qApp->installEventFilter(this); }
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type() != QEvent::Show || event->spontaneous() || !object->isWidgetType())
            return false;
        if (const auto* widget = static_cast<QWidget*>(object); widget->isWindow()) {
            const auto* box = qobject_cast<const QGroupBox*>(widget);
            names << QStringLiteral("%1 “%2”").arg(QLatin1StringView{widget->metaObject()->className()},
                                                   box ? box->title() : widget->windowTitle());
        }
        return false;
    }
};

/// What a tab of the chat shows, with messages as "Anna: hello" and without their time.
QString chatText(const QTextBrowser* view) {
    static const QRegularExpression head{QStringLiteral("(^|\n)([^\n]+) \\d\\d:\\d\\d\n")};
    return view->toPlainText().replace(head, QStringLiteral("\\1\\2: "));
}

/// Whether the entry of a person tells that they share a screen.
bool offersScreen(const QTreeWidgetItem* item) { return !item->data(1, Qt::AccessibleTextRole).toString().isEmpty(); }

/// JSON written with single quotes, which are easier to read in C++.
QByteArray json(const char* text) {
    return QByteArray{text}.replace('\'', '"');
}

/// The API of the web interface, as its administrators use it.
struct Api {
    int port = 0;
    QByteArray token;
    QNetworkAccessManager network{};

    QJsonDocument operator()(const QByteArray& method, const QString& path, const QByteArray& body = {}) {
        QNetworkRequest request{QUrl{QStringLiteral("http://127.0.0.1:%1/api/v1%2").arg(port).arg(path)}};
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        if (!token.isEmpty())
            request.setRawHeader("Authorization", "Bearer " + token);
        auto* reply = network.sendCustomRequest(request, method, body);
        QElapsedTimer waited;
        waited.start();
        while (!reply->isFinished() && waited.elapsed() < 10000)
            QTest::qWait(10);
        const auto answer = QJsonDocument::fromJson(reply->readAll());
        reply->deleteLater();
        return answer;
    }
    /// As the account that addAdmin() has added.
    bool login() {
        token = (*this)("POST", QStringLiteral("/login"), json("{'name': 'Admin', 'password': 'correct horse'}"))
                    .object()[u"token"].toString().toUtf8();
        return !token.isEmpty();
    }
};

/// To a database that no server uses yet, which gets the channels "Lobby" and "Talk".
bool addAdmin(const QString& database) {
    QProcess process;
    process.start(serverProgram(), {"--database-url", database, "--channel", "Lobby", "--channel", "Talk",
                                    "account", "add", "Admin", "--group", "Admin"});
    process.write("correct horse\n");
    process.closeWriteChannel();
    return process.waitForFinished() && process.exitCode() == 0;
}

/// Answers like GitHub, from what the test puts into `files`.
struct FakeWeb : QTcpServer {
    struct Answer {
        int status = 200;
        QByteArray body;
    };
    std::map<QString, Answer> files;
    int requests = 0;
    QByteArray userAgent;

    FakeWeb() {
        if (!listen(QHostAddress::LocalHost))
            qFatal("no port for the fake web server");
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (auto* socket = nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    auto data = socket->property("data").toByteArray() + socket->readAll();
                    socket->setProperty("data", data);
                    if (!data.contains("\r\n\r\n"))
                        return;
                    ++requests;
                    const auto lines = data.split('\n');
                    for (const auto& line : lines)
                        if (line.toLower().startsWith("user-agent:"))
                            userAgent = line.mid(11).trimmed();
                    const auto path = QString::fromLatin1(lines.first().split(' ').value(1));
                    const auto found = files.find(path);
                    const auto answer = found == files.end() ? Answer{404, "{}"} : found->second;
                    socket->write(QStringLiteral("HTTP/1.1 %1 X\r\nContent-Length: %2\r\nConnection: close\r\n\r\n")
                                      .arg(answer.status)
                                      .arg(answer.body.size())
                                      .toLatin1() +
                                  answer.body);
                    socket->disconnectFromHost();
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }
    QString url(const QString& path) const {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(serverPort()).arg(path);
    }
    /// A release with an installer, whose checksum is `announced` or the real one.
    void publish(const QString& version, const QByteArray& installer, const QByteArray& announced = {}) {
        const auto name = installerName(version);
        const auto path = pathOf(version);
        files[path] = {200, installer};
        const auto hash =
            announced.isEmpty() ? QCryptographicHash::hash(installer, QCryptographicHash::Sha256) : announced;
        const auto release = QString::fromUtf8(json(
            "{'tag_name': 'v%1', 'html_url': 'https://example.org/v%1', 'body': '- **Schneller** als vorher', "
            "'assets': [{'name': '%2', "
            "'size': %3, 'browser_download_url': '%4', 'digest': 'sha256:%5'}]}"));
        files[QStringLiteral("/latest")] = {
            200, release.arg(version, name)
                     .arg(installer.size())
                     .arg(url(path), QString::fromLatin1(hash.toHex()))
                     .toUtf8()};
    }
    static QString pathOf(const QString& version) { return u'/' + version + u'/' + installerName(version); }
};

/// This program as if it had been started from an AppImage, which only counts on Linux.
struct AsAppImage {
    AsAppImage() {
        QFile file{path};
        if (!folder.isValid() || !file.open(QIODevice::WriteOnly) || file.write("old") != 3 ||
            !file.setPermissions(file.permissions() | QFile::ExeOwner))
            qFatal("no room for a program");
        qputenv("APPIMAGE", QFile::encodeName(path));
        qputenv("APPDIR", QFile::encodeName(QCoreApplication::applicationDirPath()));
    }
    ~AsAppImage() {
        qunsetenv("APPIMAGE");
        qunsetenv("APPDIR");
    }
    AsAppImage(const AsAppImage&) = delete;
    AsAppImage& operator=(const AsAppImage&) = delete;
    QByteArray content() const {
        QFile file{path};
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    }

    QTemporaryDir folder;
    QString path = folder.filePath(QStringLiteral("My OpenSpeak.AppImage"));
};

/// Reaches what the clipboard would.
struct Paster : MessageInput {
    using MessageInput::insertFromMimeData;
};

constexpr QColor kGreen{0x3d, 0xe0, 0x8a}, kViolet{0xa9, 0x7d, 0xff};

/// The color of the frame around the icon in the notification area; none if it has no frame.
QColor frameOf(const Tray& tray) {
    const auto image = tray.currentIcon().pixmap(QSize{32, 32}, 1.0).toImage();
    const auto edge = image.isNull() ? QColor{} : image.pixelColor(16, 1);
    return edge == kGreen || edge == kViolet ? edge : QColor{};
}

/// Saves it in the sizes that Windows uses, on a light and a dark task bar.
void trayPicture(const Tray& tray, const char* name) {
    const auto folder = qEnvironmentVariable("OPENSPEAK_SCREENSHOTS");
    if (folder.isEmpty())
        return;
    QPixmap sheet{200, 80};
    QPainter painter{&sheet};
    painter.fillRect(0, 0, 200, 40, QColor{0xee, 0xf1, 0xf5});
    painter.fillRect(0, 40, 200, 40, QColor{0x1c, 0x1c, 0x1c});
    int x = 10;
    for (const int size : {16, 20, 24, 32}) {
        for (const int y : {4, 44})
            painter.drawPixmap(x, y, tray.currentIcon().pixmap(QSize{size, size}, 1.0));
        x += size + 16;
    }
    painter.end();
    sheet.save(QDir{folder}.filePath(QStringLiteral("tray-%1.png").arg(QLatin1StringView{name})));
}

struct Window : MainWindow {
    Window() : MainWindow{false} {
        // Each window is somebody else, with a profile of their own.
        setProfile(Profile::create("test"));
        setAttribute(Qt::WA_DontShowOnScreen);
        screenWindow().setAttribute(Qt::WA_DontShowOnScreen);
        resize(460, 620);
        show();
    }
    template <typename T>
    T* get(const char* name) {
        auto* found = findChild<T*>(QLatin1StringView{name});
        if (!found)
            qFatal("no widget named %s", name);
        return found;
    }
    void login(int port, const QString& nickname, const QString& password = QStringLiteral("pw")) {
        // Without encryption, which only this computer may do: most tests are not about that.
        login({QStringLiteral("127.0.0.1:%1").arg(port), false, {}}, nickname, password);
    }
    void login(const ServerAddress& server, const QString& nickname, const QString& password) {
        findChild<ConnectPage*>()->setServer(server);
        get<QLineEdit>("nickname")->setText(nickname);
        get<QLineEdit>("password")->setText(password);
        get<QPushButton>("connect")->click();
    }
    QString error() { return get<QLabel>("error")->text(); }
    /// Sound for the microphone, in blocks of 10 ms.
    void speak(float volume, int blocks) {
        std::vector<float> block(kSampleRate / 100);
        for (int i = 0; i < blocks; ++i) {
            for (std::size_t s = 0; s < block.size(); ++s)
                block[s] = s / 50 % 2 == 0 ? volume : -volume;
            audio().engine().capture(block);
            QTest::qWait(10);
        }
    }
    QTreeWidgetItem* item(const QString& text) {
        const auto found = get<QTreeWidget>("tree")->findItems(text, Qt::MatchExactly | Qt::MatchRecursive);
        return found.isEmpty() ? nullptr : found.first();
    }
    /// Drops the person with this session onto an entry of the tree, as if dragged there.
    /// Tells whether the tree took it.
    bool drop(std::uint32_t session, const QString& text) {
        QMimeData data;
        data.setData(QString{ServerPage::kSessionMime}, QByteArray::number(session));
        return drop(data, text);
    }
    bool drop(const QMimeData& dragged, const QString& text) {
        auto* tree = get<QTreeWidget>("tree");
        const auto at = QPointF{tree->visualItemRect(item(text)).center()};
        QDragEnterEvent enter{at, Qt::MoveAction, &dragged, Qt::LeftButton, Qt::NoModifier};
        QCoreApplication::sendEvent(tree->viewport(), &enter);
        QDragMoveEvent move{at, Qt::MoveAction, &dragged, Qt::LeftButton, Qt::NoModifier};
        QCoreApplication::sendEvent(tree->viewport(), &move);
        if (!move.isAccepted())
            return false;
        QDropEvent drop{at, Qt::MoveAction, &dragged, Qt::LeftButton, Qt::NoModifier};
        QCoreApplication::sendEvent(tree->viewport(), &drop);
        return drop.isAccepted();
    }
    /// What the context menu of an entry offers.
    QStringList menu(const QString& text) {
        QMenu menu;
        findChild<ServerPage*>()->fillMenu(menu, item(text));
        QStringList entries;
        for (const auto* action : menu.actions())
            if (action->isEnabled() && !action->text().isEmpty())
                entries << action->text();
        return entries;
    }
    /// Chooses an entry of the context menu and fills in the window it opens.
    template <typename Fill>
    void choose(const QString& text, const QString& entry, const char* shot, Fill fill) {
        QMenu menu;
        findChild<ServerPage*>()->fillMenu(menu, item(text));
        QTimer::singleShot(0, this, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                qFatal("no window opened");
            fill(*dialog);
            QTest::qWait(50);
            picture(*dialog, QLatin1StringView{shot});
            for (auto* button : dialog->findChild<QDialogButtonBox*>()->buttons())
                if (dialog->findChild<QDialogButtonBox*>()->buttonRole(button) == QDialogButtonBox::AcceptRole)
                    button->click();
        });
        for (auto* action : menu.actions())
            if (action->text() == entry)
                return action->trigger();
        qFatal("no menu entry %s", qPrintable(entry));
    }
    std::uint32_t channel() { return connection().self() ? connection().self()->channelId : 0; }
    /// What stands to the right of a channel.
    QString note(const char* channel) {
        auto* found = item(QLatin1StringView{channel});
        return found ? found->data(0, Qt::UserRole + 2).toString() : QString{};
    }
    /// Double-clicks a channel and answers the questions for a password that follow, one after the
    /// other, until the channel opens or no answer is left. Tells what the questions said first,
    /// and their titles in `titles`.
    QStringList enter(const char* channel, const QStringList& passwords, bool keep) {
        QStringList hints;
        titles.clear();
        bool closed = false;
        QTimer answers;
        qsizetype next = 0;
        QPointer<QDialog> last;
        connect(&answers, &QTimer::timeout, this, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog || dialog == last)
                return;
            last = dialog;
            const auto* label = dialog->findChild<QLabel*>();
            hints << (label ? label->text() : QString{});
            titles << dialog->windowTitle();
            picture(*dialog, QStringLiteral("18-channel-password-%1").arg(next));
            if (next == passwords.size()) {
                closed = true;
                return dialog->reject();
            }
            dialog->findChild<QLineEdit*>()->setText(passwords[next++]);
            if (dialog->findChild<QCheckBox*>()->isChecked() != keep)
                dialog->findChild<QCheckBox*>()->click();
            dialog->accept();
        });
        answers.start(20);
        Q_EMIT get<QTreeWidget>("tree")->itemActivated(item(QLatin1StringView{channel}), 0);
        const auto wanted = item(QLatin1StringView{channel})->data(0, Qt::UserRole).toUInt();
        if (!QTest::qWaitFor([&] { return closed || this->channel() == wanted; }, 10000))
            return QStringList{QStringLiteral("nothing happened")};
        QTest::qWait(50);  // Then the tree shows it.
        return hints;
    }
    QStringList titles;
    /// "Lobby: a, b | Talk: c | Talk/Inner: "
    QString tree() {
        QStringList channels;
        const auto add = [&](const auto& self, const QTreeWidgetItem* parent, const QString& path) -> void {
            for (int c = 0; c < parent->childCount(); ++c) {
                const auto* channel = parent->child(c);
                if (channel->type() != QTreeWidgetItem::UserType)
                    continue;
                QStringList users;
                for (int u = 0; u < channel->childCount(); ++u)
                    if (channel->child(u)->type() != QTreeWidgetItem::UserType)
                        users << channel->child(u)->text(0);
                channels << path + channel->text(0) + QStringLiteral(": ") + users.join(QStringLiteral(", "));
                self(self, channel, path + channel->text(0) + QStringLiteral("/"));
            }
        };
        add(add, get<QTreeWidget>("tree")->invisibleRootItem(), {});
        return channels.join(QStringLiteral(" | "));
    }
};

/// Speaks with a RemoteControl as the plugin for the Stream Deck does.
struct Remote {
    QLocalSocket socket;
    QJsonObject state;
    QList<QJsonObject> answers;
    int states = 0;

    explicit Remote(const QString& name) {
        QObject::connect(&socket, &QLocalSocket::readyRead, &socket, [this] {
            while (socket.canReadLine()) {
                const auto message = QJsonDocument::fromJson(socket.readLine()).object();
                if (message["event"].toString() == QStringLiteral("state")) {
                    state = message;
                    ++states;
                } else {
                    answers << message;
                }
            }
        });
        socket.connectToServer(name);
    }
    /// Why it was refused, "done", or "nothing" if there was no answer.
    QString ask(const char* what, const char* to) {
        answers.clear();
        const int id = ++id_;
        socket.write(QJsonDocument{QJsonObject{{"id", id}, {"do", what}, {"to", to}}}.toJson(QJsonDocument::Compact) + '\n');
        if (!QTest::qWaitFor([&] { return !answers.isEmpty(); }) || answers.first()["id"].toInt() != id)
            return QStringLiteral("nothing");
        const auto reason = answers.first()["reason"].toString();
        return reason.isEmpty() ? answers.first()["event"].toString() : reason;
    }
    bool shows(const char* what, const char* value) {
        return QTest::qWaitFor([&] { return state[QLatin1StringView{what}].toString() == QLatin1StringView{value}; });
    }

private:
    int id_ = 0;
};

/// A name for a pipe that no other test uses.
QString pipeName(const char* test) {
    return QStringLiteral("OpenSpeak-test-%1-%2").arg(QLatin1StringView{test}).arg(QCoreApplication::applicationPid());
}

bool hasSource(const QString& name) {
    return std::ranges::any_of(ScreenCapture::sources(), [&](const auto& s) { return s.name == name; });
}

/// For windowsAreCaptured: changes its color and size as soon as it is told to.
int showWindow(const QString& title) {
    QWidget window;
    window.setWindowTitle(title);
    window.setStyleSheet(QStringLiteral("background: #2060a0"));
    window.setFixedSize(400, 300);
    window.show();
    std::jthread{[&window] {
        std::getchar();
        QMetaObject::invokeMethod(&window, [&window] {
            window.setStyleSheet(QStringLiteral("background: #c08020"));
            window.setFixedSize(600, 200);
        });
    }}.detach();
    return QApplication::exec();
}

}  // namespace

class AppTest : public QObject {
    Q_OBJECT

private:
    QProcess server_;
    int port_ = 0;

    void startServer(const QString& database = {}) {
        auto environment = QProcessEnvironment::systemEnvironment();
        if (!database.isEmpty())
            environment.insert(QStringLiteral("OPENSPEAK_DATABASE_URL"), database);
        server_.setProcessEnvironment(environment);
        server_.setProcessChannelMode(QProcess::MergedChannels);
        QStringList arguments{"--listen", QStringLiteral("127.0.0.1:%1").arg(port_), "--media-port", "0",
                              "--password", "pw", "--name", "Testserver <b>", "--channel", "Lobby",
                              "--channel", "Talk", "--afk-channel", "Talk", "--file-port", "0",
                              "--relay-ports", QStringLiteral("%1-%2").arg(port_ + 1).arg(port_ + 20)};
        // Otherwise the server would create a database file wherever the test runs.
        if (database.isEmpty())
            arguments << QStringLiteral("--no-database");
        server_.start(serverProgram(), arguments);
        QVERIFY(server_.waitForReadyRead(10000));
        QTRY_VERIFY_WITH_TIMEOUT(server_.readAll().contains("listening") || server_.state() == QProcess::Running, 5000);
        QTest::qWait(300);
    }
    void stopServer() {
        server_.kill();
        server_.waitForFinished();
    }

private Q_SLOTS:
    void initTestCase() {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost));
        port_ = probe.serverPort();
        probe.close();
        startServer();
    }
    void cleanupTestCase() { stopServer(); }
    void init() { QSettings{}.clear(); }

    void addressesBecomeUrls() {
        const auto url = [](const char* host, bool encrypted) {
            return ServerAddress{QString::fromLatin1(host), encrypted, {}}.url();
        };
        QCOMPARE(url("voice.example.org", true), "wss://voice.example.org:9870/ws");
        // Other computers only with encryption.
        QCOMPARE(url(" 10.0.0.1:1234 ", false), "wss://10.0.0.1:1234/ws");
        QCOMPARE(url("[::1]:5", false), "ws://[::1]:5/ws");
        QCOMPARE(url("localhost", false), "ws://localhost:9870/ws");
        for (const char* bad : {"", "a b", "host/path", "user@host", "host:99999", "host?x=1"})
            QCOMPARE(url(bad, true), "");
        QVERIFY((ServerAddress{QStringLiteral("127.0.0.1:1"), true, {}}.isLocal()));
        QVERIFY((!ServerAddress{QStringLiteral("example.org"), true, {}}.isLocal()));
    }

    void linksLeadToServers() {
        const QList<SavedServer> known{{QString{}, {QStringLiteral("127.0.0.1:4000"), false, {}}, false}};
        const auto host = [&](const char* link) {
            const auto address = serverOfLink(QString::fromLatin1(link), known);
            return address ? address->host + (address->url().startsWith(QStringLiteral("wss:")) ? QStringLiteral(" tls") : QString{})
                           : QStringLiteral("-");
        };
        QCOMPARE(host("openspeak://voice.example.org"), "voice.example.org tls");
        QCOMPARE(host("OpenSpeak://voice.example.org:1234/"), "voice.example.org:1234 tls");
        // Only this computer is reached without encryption.
        QCOMPARE(host("openspeak://192.168.1.10?tls=0"), "192.168.1.10 tls");
        QCOMPARE(host("openspeak://127.0.0.1:5?tls=0"), "127.0.0.1:5");
        QCOMPARE(host("openspeak://[::1]:9870"), "[::1]:9870 tls");
        // A server we know is reached as before, unless the link says otherwise.
        QCOMPARE(host("openspeak://127.0.0.1:4000"), "127.0.0.1:4000");
        QCOMPARE(host("openspeak://127.0.0.1:4000?tls=1"), "127.0.0.1:4000 tls");
        // After "#" the key of the certificate; later versions may put other things there.
        const auto withKey = serverOfLink(QStringLiteral("openspeak://voice.example.org#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"), known);
        QCOMPARE(withKey->fingerprint, QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
        QCOMPARE(serverOfLink(QStringLiteral("openspeak://127.0.0.1:4000#AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"), known)->fingerprint, QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
        QCOMPARE(host("openspeak://voice.example.org#key"), "voice.example.org tls");
        QVERIFY(serverOfLink(QStringLiteral("openspeak://voice.example.org#key"), known)->fingerprint.isEmpty());
        for (const char* bad : {"", "openspeak:", "openspeak://", "http://voice.example.org", "openspeak://a b",
                                "openspeak://user@host", "openspeak://host/channel", "openspeak://host:99999",
                                "openspeak://host?password=x", "openspeak://host?tls=maybe"})
            QVERIFY2(!serverOfLink(QString::fromLatin1(bad), known), bad);
        QVERIFY((ServerAddress{QStringLiteral("Voice.Example.org"), true, {}}.sameServer(
            {QStringLiteral("voice.example.org:9870"), false, {}})));
    }

    void serversAreReachedOverIpv6() {
        QTcpServer probe;
        if (!probe.listen(QHostAddress::LocalHostIPv6))
            QSKIP("no IPv6 here");
#ifndef Q_OS_WIN
        // Addresses are looked up with AI_ADDRCONFIG, and in containers nothing but ::1 has IPv6.
        if (std::ranges::none_of(QNetworkInterface::allAddresses(), [](const QHostAddress& a) {
                return a.protocol() == QAbstractSocket::IPv6Protocol && !a.isLoopback();
            }))
            QSKIP("no IPv6 here but for the computer itself");
#endif
        const auto port = probe.serverPort();
        probe.close();
        QProcess server;
        server.setProcessChannelMode(QProcess::MergedChannels);
        server.start(serverProgram(), {"--listen", QStringLiteral("[::1]:%1").arg(port), "--media-port", "0",
                                       "--password", "pw", "--file-port", "0", "--no-database"});
        const auto stop = qScopeGuard([&] {
            server.kill();
            server.waitForFinished();
        });
        // With the link that the server itself shows, encrypted and with its own certificate.
        QByteArray printed;
        QTRY_VERIFY_WITH_TIMEOUT((printed += server.readAll()).contains("link to join: ") &&
                                     printed.indexOf('\n', printed.indexOf("link to join: ")) > 0,
                                 10000);
        const auto start = printed.indexOf("openspeak://", printed.indexOf("link to join: "));
        const auto link = QString::fromUtf8(printed.mid(start, printed.indexOf('\n', start) - start)).trimmed();
        QVERIFY2(link.startsWith(QStringLiteral("openspeak://[::1]:%1#").arg(port)), qPrintable(link));
        const auto address = serverOfLink(link, {});
        QVERIFY(address && address->encrypted && !address->fingerprint.isEmpty());
        Window w;
        w.login(*address, QStringLiteral("Anna"), QStringLiteral("pw"));
        QTRY_VERIFY2(w.connection().self(), qPrintable(w.error()));
        w.connection().close();
    }

    void settingsSurviveARestart() {
        Settings s = Settings::load();
        QVERIFY(s.server.encrypted);
        QCOMPARE(s.slots, 12);
        s.slots = 16;
        s.nickname = QStringLiteral("Jörg");
        s.gate = {TransmitMode::PushToTalk, -30, 300};
        s.processing.noiseSuppression = false;
        s.microphonePercent = 150;
        QVERIFY(!s.lastUpdateCheck.isValid());
        s.lastUpdateCheck = QDateTime::fromString(QStringLiteral("2026-01-02T03:04:05Z"), Qt::ISODate);
        s.save();
        const auto loaded = Settings::load();
        QVERIFY(loaded.lastUpdateCheck.isValid());
        QCOMPARE(loaded.lastUpdateCheck, s.lastUpdateCheck);
        QCOMPARE(loaded.nickname, s.nickname);
        QCOMPARE(loaded.gate.mode, TransmitMode::PushToTalk);
        QCOMPARE(loaded.gate.thresholdDb, -30.0f);
        QVERIFY(!loaded.processing.noiseSuppression && loaded.processing.echoCancellation);
        QCOMPARE(loaded.microphonePercent, 150);
        QCOMPARE(loaded.slots, 16);
        // Only 8, 12 and 16 are offered; anything else stored becomes one of them.
        QSettings{}.setValue(QStringLiteral("voice/slots"), 13);
        QCOMPARE(Settings::load().slots, 12);
        QSettings{}.setValue(QStringLiteral("voice/slots"), 99);
        QCOMPARE(Settings::load().slots, 16);
        s.slots = 12;
        s.save();
    }

    void serversAreRemembered() {
        Settings s;
        const auto at = [](const QString& host) { return ServerAddress{host, false, {}}; };
        s.remember(at(QStringLiteral("one")));
        s.remember(at(QStringLiteral("two")));
        const auto hosts = [&s] {
            QStringList list;
            for (const auto& server : s.servers)
                list << server.address.host;
            return list;
        };
        QCOMPARE(hosts(), QStringList({QStringLiteral("two"), QStringLiteral("one")}));

        // A favorite keeps its place at the top, the others come after it, the latest first.
        s.servers[0].favorite = true;
        s.servers[0].name = QStringLiteral("Ours");
        s.remember(at(QStringLiteral("three")));
        s.remember(at(QStringLiteral("ONE")));
        s.remember(at(QStringLiteral("TWO")));
        QCOMPARE(hosts(), QStringList({QStringLiteral("TWO"), QStringLiteral("ONE"), QStringLiteral("three")}));
        QVERIFY(s.servers[0].favorite);
        QCOMPARE(s.servers[0].name, QStringLiteral("Ours"));

        // Only so many of the others, and none of the favorites, are forgotten.
        for (int i = 0; i < 20; ++i)
            s.remember(at(QStringLiteral("host%1").arg(i)));
        QCOMPARE(s.servers.size(), 1 + Settings::kRecentServers);
        QCOMPARE(s.servers[0].address.host, QStringLiteral("TWO"));
        QCOMPARE(s.servers[1].address.host, QStringLiteral("host19"));

        s.save();
        const auto loaded = Settings::load();
        QCOMPARE(loaded.servers.size(), s.servers.size());
        QVERIFY(loaded.servers[0].favorite);
        QCOMPARE(loaded.servers[0].name, QStringLiteral("Ours"));

        // What a server calls itself shows next to its address, unless the user chose a name.
        QCOMPARE(loaded.servers[1].title(), QStringLiteral("host19"));
        QVERIFY(s.nameServer(at(QStringLiteral("HOST19")), QStringLiteral("Keller")));
        QVERIFY(!s.nameServer(at(QStringLiteral("host19")), QStringLiteral("Keller")));
        QVERIFY(!s.nameServer(at(QStringLiteral("host19")), QString{}));
        QCOMPARE(s.servers[1].title(), QStringLiteral("Keller (host19)"));
        QVERIFY(s.nameServer(at(QStringLiteral("TWO")), QStringLiteral("Their name")));
        QCOMPARE(s.servers[0].title(), QStringLiteral("Ours (TWO)"));
        s.remember(at(QStringLiteral("host19")));
        QCOMPARE(s.servers[1].serverName, QStringLiteral("Keller"));
        s.save();
        QCOMPARE(Settings::load().servers[1].title(), QStringLiteral("Keller (host19)"));
    }

    void passwordsStayWithTheirServer() {
        Window w;
        auto* page = w.findChild<ConnectPage*>();
        auto* password = w.get<QLineEdit>("password");
        const ServerAddress first{QStringLiteral("first.example:9870"), true, {}};
        page->setServer(first);
        password->setText(QStringLiteral("geheim"));
        // The same server, spelled otherwise, keeps it.
        page->setServer({QStringLiteral("FIRST.example:9870"), true, {}});
        QCOMPARE(password->text(), QStringLiteral("geheim"));
        QCOMPARE(page->password(), QStringLiteral("geheim"));
        // Another one, from a link or the list, never gets it.
        page->setServer({QStringLiteral("second.example"), true, {}});
        QVERIFY(page->password().isEmpty());
        // Neither does one typed in.
        page->setServer(first);
        password->setText(QStringLiteral("geheim"));
        auto* host = w.get<QLineEdit>("host");
        host->setFocus();
        host->end(false);
        QTest::keyClicks(host, QStringLiteral("0"));
        QVERIFY(page->password().isEmpty());
        // A password typed after the address belongs to it.
        password->setText(QStringLiteral("neu"));
        QCOMPARE(page->password(), QStringLiteral("neu"));
    }

    void serversNearbyAreFound() {
        // Answers questions as servers do, here also as somebody who pretends to be one.
        struct Answer {
            QUdpSocket* from;
            QJsonObject said;
        };
        QUdpSocket ear, other;
        QVERIFY(ear.bind(QHostAddress{QStringLiteral("127.0.0.1")}, 0));
        QVERIFY(other.bind(QHostAddress{QStringLiteral("127.0.0.2")}, 0));
        QList<Answer> answers;
        int questions = 0;
        connect(&ear, &QUdpSocket::readyRead, &ear, [&] {
            while (ear.hasPendingDatagrams()) {
                QHostAddress from;
                quint16 port = 0;
                QByteArray question{4096, '\0'};
                question.truncate(std::max<qint64>(0, ear.readDatagram(question.data(), question.size(), &from, &port)));
                const auto asked = QJsonDocument::fromJson(question).object();
                if (question.size() != 512 || asked["openspeak"].toString() != QStringLiteral("find") ||
                    asked["reply_to"].toString() != QStringLiteral("127.0.0.1:%1").arg(port))
                    qFatal("no question: %s", question.constData());
                ++questions;
                for (auto [socket, said] : answers) {
                    if (!said.contains(u"id"))
                        said["id"] = asked["id"];
                    socket->writeDatagram(QJsonDocument{said}.toJson(QJsonDocument::Compact), from, port);
                }
            }
        });
        const auto here = [](const QString& name, int port, int people, const char* key) {
            return QJsonObject{{"openspeak", "here"}, {"name", name}, {"port", port}, {"people", people}, {"key", key}};
        };
        auto late = here(QStringLiteral("Late"), 9870, 0, "k");
        late["id"] = QStringLiteral("of another question");
        answers = {
            {&ear, here(QStringLiteral("LAN-Party"), 4711, 3, "k1")},
            // The same server from another network of this computer shows once.
            {&ear, here(QStringLiteral("LAN-Party"), 4712, 3, "k1")},
            // From another computer it does not hide the first one, whatever it says.
            {&other, here(QStringLiteral("lan-party\u202E\n%3 x"), 9870, -5, "k1")},
            {&other, late},
            {&other, here(QStringLiteral("Nowhere"), 0, 1, "k")},
            {&other, here(QStringLiteral("Nowhere"), 70000, 1, "k")},
        };

        Window w;
        auto* page = w.findChild<ConnectPage*>();
        auto* box = w.get<QWidget>("foundBox");
        auto* list = w.get<QListWidget>("foundServers");
        QVERIFY(!box->isVisible());
        page->setServers({{QStringLiteral("Zuhause"), {QStringLiteral("voice.example.org"), true, {}}, true},
                          {{}, {QStringLiteral("192.168.1.10"), true, {}}, false}});
        w.get<QListWidget>("servers")->setCurrentRow(0);
        w.get<QLineEdit>("password")->setText(QStringLiteral("geheim"));
        auto* finder = new ServerFinder{page};
        using namespace std::chrono_literals;
        finder->askOnly(QHostAddress{QStringLiteral("127.0.0.1")}, ear.localPort(), 50ms, 1000ms);
        page->setFinder(finder);

        const auto shown = [list] {
            QStringList texts;
            for (int i = 0; i < list->count(); ++i)
                texts << list->item(i)->text();
            return texts;
        };
        const QStringList both{QStringLiteral("LAN-Party (127.0.0.1:4711) · 3 online"),
                               QStringLiteral("lan-party %3 x (127.0.0.2) · 0 online")};
        QTRY_COMPARE(shown(), both);
        QVERIFY(box->isVisible());
        const int before = questions;
        QTRY_VERIFY(questions > before + 3);
        QCOMPARE(shown(), both);
        QVERIFY(!list->verticalScrollBar()->isVisible());
        picture(w, QStringLiteral("connect-found"));

        // Looking has changed nothing that was entered. Choosing one takes its address, but neither
        // the password meant for another nor the key it claims to have, so that we are asked for it.
        QCOMPARE(page->server().host, QStringLiteral("voice.example.org"));
        QCOMPARE(page->password(), QStringLiteral("geheim"));
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(0)).center());
        QCOMPARE(page->server().host, QStringLiteral("127.0.0.1:4711"));
        QVERIFY(page->server().encrypted);
        QVERIFY(page->server().fingerprint.isEmpty());
        QVERIFY(page->password().isEmpty());
        QCOMPARE(w.get<QListWidget>("servers")->currentRow(), -1);
        // It stays chosen while the list changes.
        answers[0].said["people"] = 4;
        answers.prepend({&other, here(QStringLiteral("<img src=x>"), 5000, 1, "k3")});
        QTRY_COMPARE(shown().value(1), QStringLiteral("LAN-Party (127.0.0.1:4711) · 4 online"));
        QCOMPARE(list->count(), 3);
        QCOMPARE(list->currentRow(), 1);
        // A name is never taken for formatting, which could load pictures from elsewhere.
        QCOMPARE(list->item(0)->text(), QStringLiteral("<img src=x> (127.0.0.2:5000) · 1 online"));
        QVERIFY(!list->item(0)->toolTip().contains(QStringLiteral("<img")));
        // Also in the smallest window, nothing is squeezed.
        w.resize(w.minimumSize());
        QTest::qWait(50);
        for (const char* name : {"host", "nickname", "password"})
            QCOMPARE(w.get<QLineEdit>(name)->height(), w.get<QLineEdit>(name)->sizeHint().height());
        picture(w, QStringLiteral("connect-found-small"));
        // What went wrong comes into view.
        w.get<QLineEdit>("nickname")->clear();
        w.get<QPushButton>("connect")->click();
        const auto* error = w.get<QLabel>("error");
        QTRY_COMPARE(error->visibleRegion().boundingRect(), error->rect());
        w.resize(460, 620);
        w.get<QListWidget>("servers")->setCurrentRow(1);
        QCOMPARE(list->currentRow(), -1);
        QCOMPARE(page->server().host, QStringLiteral("192.168.1.10"));
        list->setCurrentRow(1);

        // Somebody who answers for a thousand servers does not fill the window.
        answers.clear();
        for (int i = 0; i < 30; ++i)
            answers.append({&other, here(QStringLiteral("Server %1").arg(i), 6000 + i, 0, "k")});
        QTRY_COMPARE(list->count(), ServerFinder::kMost);
        QVERIFY(list->verticalScrollBar()->isVisible());
        QVERIFY(list->viewport()->height() <= 3 * list->sizeHintForRow(0) + 1);
        picture(w, QStringLiteral("connect-found-many"));

        // Who is silent goes, the address in the field stays.
        answers.clear();
        QTRY_VERIFY(!box->isVisible());
        QCOMPARE(list->count(), 0);
        QCOMPARE(page->server().host, QStringLiteral("127.0.0.1:4711"));

        // Nobody is asked while the page does not show.
        w.hide();
        QTest::qWait(100);
        const int quiet = questions;
        QTest::qWait(200);
        QCOMPARE(questions, quiet);
        w.show();
        QTRY_VERIFY(questions > quiet);
    }

    void everyNetworkIsAsked() {
        const auto cards = QNetworkInterface::allInterfaces();
        QStringList own;
        for (const auto& card : cards)
            for (const auto& entry : card.addressEntries())
                if (card.flags().testFlags(QNetworkInterface::IsUp | QNetworkInterface::IsRunning |
                                           QNetworkInterface::CanBroadcast) &&
                    !entry.ip().isLoopback() && entry.ip().protocol() == QAbstractSocket::IPv4Protocol &&
                    entry.prefixLength() <= 30)
                    own << entry.ip().toString();
        if (own.isEmpty())
            QSKIP("this computer is in no network");
        // On a port of its own, where no real server listens.
        QUdpSocket ear;
        QVERIFY(ear.bind(QHostAddress{QHostAddress::AnyIPv4}, 0));
        QStringList askers;
        connect(&ear, &QUdpSocket::readyRead, &ear, [&] {
            while (ear.hasPendingDatagrams()) {
                QHostAddress from;
                quint16 port = 0;
                QByteArray question{4096, '\0'};
                question.truncate(std::max<qint64>(0, ear.readDatagram(question.data(), question.size(), &from, &port)));
                if (!askers.contains(from.toString()))
                    askers << from.toString();
                const QJsonObject said{{"openspeak", "here"}, {"id", QJsonDocument::fromJson(question)["id"]},
                                       {"name", "Here"}, {"port", 9870}, {"people", 1}, {"key", "k"}};
                ear.writeDatagram(QJsonDocument{said}.toJson(QJsonDocument::Compact), from, port);
            }
        });
        using namespace std::chrono_literals;
        ServerFinder finder;
        finder.askOnly({}, ear.localPort(), 100ms, 5000ms);
        finder.start();
        QTRY_COMPARE(askers.size(), own.size());
        QTRY_COMPARE(finder.found().size(), 1);
        QTest::qWait(300);
        QCOMPARE(finder.found().size(), 1);
        QVERIFY2(own.contains(finder.found().first().address.host), qPrintable(finder.found().first().address.host));
    }

    void serversRememberTheLogin() {
        {
            Window w;
            w.get<QCheckBox>("rememberPassword")->click();
            w.login(port_, QStringLiteral("anna"));
            QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Online, 10000);
            const auto lobby = w.connection().self()->channelId;
            const auto& channels = w.connection().server().channels;
            const auto found = std::ranges::find_if(channels, [](const auto& c) { return c.second.name == "Talk"; });
            QVERIFY(found != channels.end() && found->first != lobby);
            const auto talk = found->first;  // Every change replaces the channels.
            w.connection().join(talk);
            QTRY_COMPARE(w.connection().self()->channelId, talk);
            QTRY_VERIFY(w.settings().servers.first().channel == talk);
        }
        if (!canProtect())
            QSKIP("there is no keyring to keep passwords with");
        const auto saved = Settings::load().servers.first();
        QCOMPARE(saved.nickname, QStringLiteral("anna"));
        QVERIFY(!saved.password.isEmpty());
        // Not that it contains it: two letters also turn up by chance in what is encrypted.
        QVERIFY(saved.password != QByteArray{"pw"});
        QCOMPARE(unprotect(saved.password), QByteArray{"pw"});
        // Another name used elsewhere does not matter.
        auto settings = Settings::load();
        settings.nickname = QStringLiteral("somebody");
        settings.save();
        {
            Window w;
            QCOMPARE(w.get<QLineEdit>("nickname")->text(), QStringLiteral("anna"));
            QCOMPARE(w.get<QLineEdit>("password")->text(), QStringLiteral("pw"));
            // Not without being asked to.
            w.connectAtStart();
            QCOMPARE(w.connection().state(), Connection::State::Offline);
        }
        settings.connectAtStart = true;
        settings.save();
        {
            Window w;
            w.connectAtStart();
            QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Online, 10000);
            QTRY_VERIFY(w.connection().self() && w.connection().self()->channelId == *saved.channel);
            w.connection().close();
            // Another server gets neither the password nor the wish to keep one.
            auto* page = w.findChild<ConnectPage*>();
            page->setServer({QStringLiteral("other.example"), true, {}});
            QVERIFY(page->password().isEmpty());
            QVERIFY(!page->rememberPassword());
            page->setServer(saved.address);
            QCOMPARE(page->password(), QStringLiteral("pw"));
            picture(w, QStringLiteral("connect-remembered"));
            // Forgotten at once.
            w.get<QCheckBox>("rememberPassword")->click();
            QVERIFY(Settings::load().servers.first().password.isEmpty());
        }
    }

    void closingQuitsOrKeepsRunning() {
        Window w;
        QSignalSpy quits{&w, &MainWindow::quitRequested};
        w.login(port_, QStringLiteral("anna"));
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Online, 10000);
        QTimer::singleShot(0, &w, [&] {
            auto* dialog = qobject_cast<SettingsDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto* closing = dialog->findChild<QComboBox*>(QStringLiteral("closing"));
            QCOMPARE(closing->currentData().toBool(), false);
            closing->setCurrentIndex(1);
            dialog->findChild<QTabWidget*>(QStringLiteral("pages"))->setCurrentIndex(2);
            picture(*dialog, QStringLiteral("settings-closing"));
            dialog->accept();
        });
        Q_EMIT w.findChild<ServerPage*>()->settingsRequested();
        QVERIFY(Settings::load().closeToTray);
        QVERIFY(!w.close());
        QVERIFY(!w.isVisible());
        QCOMPARE(quits.count(), 0);
        QCOMPARE(w.connection().state(), Connection::State::Online);

        const auto action = [&](const char* name) {
            return w.tray().menu().findChild<QAction*>(QLatin1StringView{name});
        };
        QVERIFY(action("trayMuted")->isEnabled());
        action("trayMuted")->trigger();
        QVERIFY(w.connection().muted());
        QVERIFY(action("trayMuted")->isChecked());
        QVERIFY(w.tray().toolTip().contains(QStringLiteral("Testserver")));
        action("trayDeafened")->trigger();
        QVERIFY(w.connection().deafened());
        action("trayMuted")->trigger();
        QVERIFY(!w.connection().muted() && !w.connection().deafened());
        QVERIFY(!action("trayMuted")->isChecked() && !action("trayDeafened")->isChecked());

        action("trayOpen")->trigger();
        QVERIFY(w.isVisible());
        w.close();
        action("trayQuit")->trigger();
        QCOMPARE(quits.count(), 1);
        // What ends the program closes all windows, which must work now.
        w.bringToFront();
        QVERIFY(w.close());
        QCOMPARE(quits.count(), 1);
    }

    void trayShowsWhatIsShared() {
        qputenv("OPENSPEAK_TEST_CAMERA", "1");
        struct Reset {
            ~Reset() { qunsetenv("OPENSPEAK_TEST_CAMERA"); }
        } reset;
        Window w;
        w.login(port_, QStringLiteral("anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);
        auto* stopSharing = w.tray().menu().findChild<QAction*>(QStringLiteral("trayStopSharing"));
        auto* stopCamera = w.tray().menu().findChild<QAction*>(QStringLiteral("trayStopCamera"));
        QVERIFY(stopSharing && stopCamera);
        QVERIFY(!stopSharing->isVisible() && !stopCamera->isVisible());
        const auto before = w.tray().toolTip();

        // Also with the window closed, one sees it there and can end it.
        w.connection().startSharing({});
        w.get<QPushButton>("camera")->click();
        QVERIFY(w.connection().sharing() && w.connection().cameraOn() && w.cameraCapture().running());
        w.hide();
        QVERIFY(stopSharing->isVisible() && stopCamera->isVisible());
        const auto both = w.tray().toolTip();
        QVERIFY(both.startsWith(before) && both != before);

        stopSharing->trigger();
        QVERIFY(!w.connection().sharing() && w.connection().cameraOn());
        QVERIFY(!stopSharing->isVisible() && stopCamera->isVisible());
        QVERIFY(w.tray().toolTip() != both && w.tray().toolTip() != before);
        stopCamera->trigger();
        QVERIFY(!w.connection().cameraOn() && !w.cameraCapture().running());
        QVERIFY(!stopCamera->isVisible());
        QCOMPARE(w.tray().toolTip(), before);
    }

    void devicesAreChosenNextToTheirButtons() {
        using Device = ServerPage::Device;
        auto settings = Settings::load();
        settings.gate.mode = TransmitMode::Continuous;
        settings.processing = {false, false, false};
        settings.save();
        Window w;
        const auto entries = [](const QMenu& menu) {
            QStringList texts;
            for (const auto* action : menu.actions())
                if (action->isCheckable())
                    texts << (action->isChecked() ? QStringLiteral("*") : QString{}) + action->text() +
                                 (action->isEnabled() ? QString{} : QStringLiteral(" -"));
            return texts;
        };
        const auto choose = [&](Device device, const QString& text) {
            QMenu menu;
            w.fillDeviceMenu(menu, device);
            for (auto* action : menu.actions())
                if (action->text() == text)
                    return action->trigger();
            qFatal("no entry %s", qPrintable(text));
        };
        const auto listed = [&](Device device) {
            QMenu menu;
            w.fillDeviceMenu(menu, device);
            return entries(menu);
        };
        // A computer without any sound device.
        QCOMPARE(listed(Device::Microphone), QStringList{QStringLiteral("*System default")});

        std::vector<DeviceInfo> microphones{{"Webcam"}, {"Headset", true}, {"Webcam"}};
        w.audio().setDeviceList([&](bool microphone) {
            return microphone ? microphones : std::vector<DeviceInfo>{{"Bang & Olufsen", true}, {"Monitor"}};
        });
        // Two with the same name are one, as they are known by it.
        QCOMPARE(listed(Device::Microphone),
                 (QStringList{QStringLiteral("*System default (Headset)"), QStringLiteral("Webcam"), QStringLiteral("Headset")}));
        QCOMPARE(listed(Device::Speaker),
                 (QStringList{QStringLiteral("*System default (Bang && Olufsen)"), QStringLiteral("Bang && Olufsen"),
                              QStringLiteral("Monitor")}));
        choose(Device::Microphone, QStringLiteral("Webcam"));
        choose(Device::Speaker, QStringLiteral("Bang && Olufsen"));
        QCOMPARE(w.settings().microphone, QStringLiteral("Webcam"));
        QCOMPARE(Settings::load().microphone, QStringLiteral("Webcam"));
        QCOMPARE(Settings::load().speaker, QStringLiteral("Bang & Olufsen"));
        QCOMPARE(listed(Device::Microphone)[1], QStringLiteral("*Webcam"));
        // Unplugged: still the chosen one, but nothing to choose.
        microphones = {{"Headset", true}};
        QCOMPARE(listed(Device::Microphone),
                 (QStringList{QStringLiteral("System default (Headset)"), QStringLiteral("Headset"),
                              QStringLiteral("*Webcam (not connected) -")}));
        choose(Device::Microphone, QStringLiteral("System default (Headset)"));
        QCOMPARE(Settings::load().microphone, QString{});

        // The volume counts while the slider moves, and is kept when the menu closes.
        w.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);
        w.speak(0.1f, 10);
        const float before = w.audio().engine().microphoneDb();
        const auto turn = [&](Device device, int percent) {
            QMenu menu;
            w.fillDeviceMenu(menu, device);
            auto* slider = menu.findChild<QSlider*>(QStringLiteral("volume"));
            QVERIFY(slider);
            QCOMPARE(slider->value(), 100);
            slider->setValue(percent);
            Q_EMIT menu.aboutToHide();
        };
        turn(Device::Microphone, 200);
        w.speak(0.1f, 10);
        QVERIFY(std::abs(w.audio().engine().microphoneDb() - before - 6) < 0.5f);
        QCOMPARE(Settings::load().microphonePercent, 200);
        const auto beep = [&] {
            w.audio().engine().play(std::vector<float>(kSampleRate / 10, 0.1f), 1);
            std::vector<float> out(kSampleRate / 10);
            w.audio().engine().render(out);
            return *std::ranges::max_element(out);
        };
        QTest::qWait(50);
        std::vector<float> away(kSampleRate);
        w.audio().engine().render(away);  // Sounds of connecting.
        const float loud = beep();
        turn(Device::Speaker, 50);
        QVERIFY(std::abs(beep() - loud / 2) < 0.01f);
        QCOMPARE(Settings::load().speakerPercent, 50);

        // The level moves while one speaks, which tells whether the microphone hears anything.
        {
            QMenu menu;
            w.fillDeviceMenu(menu, Device::Microphone);
            auto* meter = menu.findChild<LevelMeter*>();
            QVERIFY(meter);
            const auto filled = [&] {
                const auto shot = meter->grab().toImage();
                return shot.pixelColor(shot.width() / 2, shot.height() / 2);
            };
            w.speak(0, 20);
            const auto silent = filled();
            w.speak(0.2f, 10);
            QTRY_VERIFY(filled() != silent);
        }
        {
            QMenu menu;
            w.fillDeviceMenu(menu, Device::Speaker);
            QVERIFY(!menu.findChild<LevelMeter*>());
        }
        w.audio().setDeviceList([](bool microphone) {
            return microphone ? std::vector<DeviceInfo>{{"Microphone (HD Pro Webcam C920)"}, {"Headset (Jabra Evolve2)", true}}
                              : std::vector<DeviceInfo>{{"Speakers (Realtek Audio)", true}, {"Headphones (Jabra Evolve2)"}};
        });
        for (const auto theme : kThemes) {
            applyTheme(theme, QApplication::font());
            for (const auto device : {Device::Microphone, Device::Speaker, Device::Camera}) {
                QMenu menu;
                w.fillDeviceMenu(menu, device);
                menu.setActiveAction(menu.actions()[1]);
                menu.ensurePolished();
                menu.resize(menu.sizeHint());
                picture(menu, QStringLiteral("30-menu-%1-%2").arg(static_cast<int>(device)).arg(static_cast<int>(theme)));
            }
        }
        applyTheme(Theme::System, QApplication::font());

        // Looking does not turn anything on, and a right click asks for the menu.
        w.connection().setMuted(true);
        choose(Device::Microphone, QStringLiteral("Headset (Jabra Evolve2)"));
        QVERIFY(w.connection().muted());
        disconnect(w.findChild<ServerPage*>(), &ServerPage::deviceMenuRequested, nullptr, nullptr);
        QSignalSpy asked{w.findChild<ServerPage*>(), &ServerPage::deviceMenuRequested};
        for (const auto& [name, device] :
             {std::pair{"microphone", Device::Microphone}, {"sound", Device::Speaker}, {"camera", Device::Camera}}) {
            auto* button = w.get<QPushButton>(name);
            QContextMenuEvent click{QContextMenuEvent::Mouse, button->rect().center(), button->mapToGlobal(button->rect().center())};
            QCoreApplication::sendEvent(button, &click);
            QCOMPARE(asked.last()[0].value<Device>(), device);
            QCOMPARE(asked.last()[2].toBool(), false);
            // So does the arrow next to it, above both of them.
            auto* arrow = w.get<QPushButton>(QByteArray{name} + "Menu");
            QVERIFY(arrow->isVisible() && !arrow->accessibleName().isEmpty());
            arrow->click();
            QCOMPARE(asked.last()[0].value<Device>(), device);
            QCOMPARE(asked.last()[1].toPoint(), button->mapToGlobal(QPoint{0, 0}));
            QCOMPARE(asked.last()[2].toBool(), true);
            QVERIFY(button->nextInFocusChain() == arrow);
        }
        QCOMPARE(asked.count(), 6);
        QVERIFY(w.get<QPushButton>("microphoneMenu")->property("off").toBool());  // One button in two parts.
    }

    void camerasAreChosenNextToTheirButton() {
        qputenv("OPENSPEAK_TEST_CAMERA", "1");
        struct Reset {
            ~Reset() { qunsetenv("OPENSPEAK_TEST_CAMERA"); }
        } reset;
        auto settings = Settings::load();
        settings.cameraDevice = QStringLiteral("gone");
        settings.save();
        Window w;
        w.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);
        const auto entry = [](QMenu& menu, const QString& id) -> QAction* {
            for (auto* action : menu.actions())
                if (action->isCheckable() && action->data().isValid() && action->data().toString() == id)
                    return action;
            return nullptr;
        };
        QMenu menu;
        w.fillDeviceMenu(menu, ServerPage::Device::Camera);
        const auto* gone = entry(menu, QStringLiteral("gone"));
        QVERIFY(gone && gone->isChecked() && !gone->isEnabled());
        auto* test = entry(menu, QString::fromLatin1(CameraCapture::kTestDevice));
        QVERIFY(test && !test->isChecked());
        // While it is on, the picture goes on with the new one.
        w.get<QPushButton>("camera")->click();
        QVERIFY(w.connection().cameraOn());
        QSignalSpy pictures{&w.cameraCapture(), &CameraCapture::preview};
        test->trigger();
        QCOMPARE(Settings::load().cameraDevice, QString::fromLatin1(CameraCapture::kTestDevice));
        QVERIFY(w.connection().cameraOn() && w.cameraCapture().running());
        QTRY_VERIFY(!pictures.isEmpty());
        // Turning is still there.
        for (auto* action : menu.actions())
            if (action->text() == QStringLiteral("Mirror"))
                action->trigger();
        QVERIFY(w.settings().cameraMirror);
        w.mirrorCamera(false);
    }

    void trayShowsThatOneSpeaks() {
        QApplication::setWindowIcon(QIcon{QStringLiteral(":/icons/openspeak.svg")});
        // Always sends, which is no speaking as long as nothing is said.
        auto settings = Settings::load();
        settings.gate.mode = TransmitMode::Continuous;
        settings.processing = {false, false, false};
        settings.save();
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady() && a.item(QStringLiteral("Ben")), 10000);
        auto& tray = a.tray();
        const auto idle = tray.currentIcon().cacheKey();
        const auto quiet = tray.toolTip();
        a.hide();  // That is when one needs it.

        a.speak(0, 30);
        QVERIFY(a.audio().engine().transmitting());
        QCOMPARE(frameOf(tray), QColor{});
        a.speak(0.3f, 30);
        QCOMPARE(frameOf(tray), kGreen);
        QVERIFY(tray.toolTip().startsWith(quiet) && tray.toolTip().contains(QStringLiteral("You are speaking")));
        trayPicture(tray, "speaking");
        // Not a change for the task bar whenever something happens on the server.
        const auto shown = tray.currentIcon().cacheKey();
        Q_EMIT a.connection().serverChanged();
        QCOMPARE(tray.currentIcon().cacheKey(), shown);
        // A pause between two words is none, but the end is.
        tray.setSpeech(Tray::Speech::None);
        QCOMPARE(frameOf(tray), kGreen);
        QTRY_COMPARE(frameOf(tray), QColor{});
        QCOMPARE(tray.currentIcon().cacheKey(), idle);
        QCOMPARE(tray.toolTip(), quiet);

        // Together with what is shared, which stays to be seen.
        a.connection().startSharing({});
        const auto sharing = tray.currentIcon().cacheKey();
        QCOMPARE(frameOf(tray), QColor{});
        a.speak(0.3f, 30);
        QCOMPARE(frameOf(tray), kGreen);
        QVERIFY(tray.currentIcon().cacheKey() != shown && tray.currentIcon().cacheKey() != sharing);
        trayPicture(tray, "speaking-sharing");
        a.connection().stopSharing();
        QCOMPARE(tray.currentIcon().cacheKey(), shown);

        // Off is off at once, whatever one says.
        a.connection().setMuted(true);
        QCOMPARE(frameOf(tray), QColor{});
        a.speak(0.3f, 30);
        QCOMPARE(frameOf(tray), QColor{});
        trayPicture(tray, "muted");
        a.connection().setMuted(false);
        a.speak(0.3f, 30);
        QCOMPARE(frameOf(tray), kGreen);
        a.connection().setDeafened(true);
        QCOMPARE(frameOf(tray), QColor{});
        a.connection().setDeafened(false);

        // Not everybody in the channel hears a whisper, and nobody one without a listener.
        a.show();
        a.connection().setWhisperToUser(b.connection().server().ownSessionId, true);
        QTest::mousePress(a.get<QPushButton>("whisper"), Qt::LeftButton);
        a.speak(0.3f, 80);
        QCOMPARE(frameOf(tray), kViolet);
        QVERIFY(tray.toolTip().contains(QStringLiteral("You are whispering")));
        trayPicture(tray, "whispering");
        b.connection().close();
        QTRY_VERIFY(a.connection().whisperUsers().empty());
        a.speak(0.3f, 80);
        QCOMPARE(frameOf(tray), QColor{});
        QTest::mouseRelease(a.get<QPushButton>("whisper"), Qt::LeftButton);

        a.speak(0.3f, 80);
        QCOMPARE(frameOf(tray), kGreen);
        a.connection().close();
        QCOMPARE(frameOf(tray), QColor{});
        a.speak(0.3f, 30);
        QCOMPARE(tray.currentIcon().cacheKey(), idle);
        QVERIFY(!tray.toolTip().contains(QStringLiteral("speaking")));
        QApplication::setWindowIcon({});
    }

    void closingQuitsByDefault() {
        Window w;
        QVERIFY(!w.settings().closeToTray);
        QSignalSpy quits{&w, &MainWindow::quitRequested};
        QVERIFY(w.close());
        QCOMPARE(quits.count(), 1);
    }

    void mistakesAreExplained() {
        Window w;
        picture(w, QStringLiteral("1-connect"));
        w.login(port_, QString{});
        QVERIFY(!w.error().isEmpty());
        w.login(port_, QStringLiteral("a"), QStringLiteral("wrong"));
        QCOMPARE(w.connection().state(), Connection::State::Connecting);
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Offline, 10000);
        QVERIFY(!w.error().isEmpty());
        picture(w, QStringLiteral("2-wrong-password"));
    }

    void linksJoinServers() {
        Window a;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        const auto link = QStringLiteral("openspeak://127.0.0.1:%1/").arg(port_);
        // The one we are on already: nothing happens.
        const auto session = a.connection().self()->sessionId;
        QVERIFY(a.openLink(link));
        QCOMPARE(a.connection().self()->sessionId, session);

        // From somewhere else: a server we have been on is joined right away, as before.
        a.connection().close();
        QTRY_COMPARE(a.connection().state(), Connection::State::Offline);
        a.get<QLineEdit>("host")->setText(QStringLiteral("elsewhere.example.org"));
        QVERIFY(a.openLink(link));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QCOMPARE(a.get<QLineEdit>("host")->text(), QStringLiteral("127.0.0.1:%1").arg(port_));
    }

    void certificatesAreTrustedOnce() {
        Window a;
        // Answers questions as a person would, and counts those about certificates.
        int asked = 0, declined = 0;
        bool decline = false;
        QString shown;
        QTimer answer;
        connect(&answer, &QTimer::timeout, &a, [&] {
            for (auto* box : a.findChildren<QMessageBox*>()) {
                if (!box->isVisible())
                    continue;
                if (decline && box->objectName() == QStringLiteral("linkKeyBox")) {
                    ++declined;
                    shown = box->informativeText();
                    box->button(QMessageBox::Cancel)->click();
                    return;
                }
                for (auto* button : box->buttons())
                    if (box->buttonRole(button) == QMessageBox::AcceptRole) {
                        ++asked;
                        button->click();
                        return;
                    }
                if (auto* yes = box->button(QMessageBox::Yes))
                    yes->click();
            }
        });
        answer.start(50);
        const ServerAddress address{QStringLiteral("127.0.0.1:%1").arg(port_), true, {}};
        const auto connectEncrypted = [&] {
            a.findChild<ConnectPage*>()->setServer(address);
            a.get<QLineEdit>("nickname")->setText(QStringLiteral("Anna"));
            a.get<QLineEdit>("password")->setText(QStringLiteral("pw"));
            a.get<QPushButton>("connect")->click();
        };
        const auto leave = [&] {
            a.connection().close();
            QTRY_COMPARE(a.connection().state(), Connection::State::Offline);
        };

        // The first time, a question, and then the key is remembered.
        connectEncrypted();
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QCOMPARE(asked, 1);
        const auto key = trustedCertificate(address);
        QCOMPARE(key.size(), 43);
        leave();
        connectEncrypted();
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QCOMPARE(asked, 1);
        leave();

        // Another key than before: no connection, and no question either.
        trustCertificate(address, QString(43, u'A'));
        connectEncrypted();
        QTRY_VERIFY_WITH_TIMEOUT(a.error().contains(QStringLiteral("changed")), 10000);
        QCOMPARE(a.connection().state(), Connection::State::Offline);
        QCOMPARE(asked, 1);

        // A link with another key than the one trusted is a warning first, which can be declined.
        const auto link = QStringLiteral("openspeak://127.0.0.1:%1#%2").arg(port_).arg(key);
        decline = true;
        QVERIFY(!a.openLink(link));
        QCOMPARE(declined, 1);
        QCOMPARE(shown.remove(u' '), key);
        QCOMPARE(trustedCertificate(address), QString(43, u'A'));
        QCOMPARE(a.connection().state(), Connection::State::Offline);
        // Confirmed, it settles it.
        decline = false;
        QVERIFY(a.openLink(link));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QCOMPARE(asked, 2);
        QCOMPARE(trustedCertificate(address), key);
        // The key trusted already: no question.
        leave();
        QVERIFY(a.openLink(link));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QCOMPARE(asked, 2);

        // Connecting no longer replaces the key trusted with the one of an earlier link.
        leave();
        trustCertificate(address, QString(43, u'B'));
        a.findChild<ConnectPage*>()->setServer({address.host, true, key});
        a.get<QPushButton>("connect")->click();
        QTRY_VERIFY_WITH_TIMEOUT(a.error().contains(QStringLiteral("changed")), 10000);
        QCOMPARE(trustedCertificate(address), QString(43, u'B'));
    }

    void newKeysAreShownAndNotTrustedByDefault() {
        Window a;
        // Declines to join, and otherwise takes what the Enter key would.
        QString asked, shown;
        QTimer answer;
        connect(&answer, &QTimer::timeout, &a, [&] {
            for (auto* box : a.findChildren<QMessageBox*>()) {
                if (!box->isVisible())
                    continue;
                asked = box->objectName();
                shown = box->informativeText();
                if (auto* no = box->button(QMessageBox::No))
                    return no->click();
                if (auto* chosen = box->defaultButton())
                    return chosen->click();
            }
        });
        answer.start(50);

        // The key of a link to a new server is part of the question, and forgotten with a no.
        const ServerAddress address{QStringLiteral("127.0.0.1:%1").arg(port_), true, {}};
        const auto link = QStringLiteral("openspeak://%1").arg(address.host);
        QVERIFY(!a.openLink(link + u'#' + QString(43, u'A')));
        QVERIFY2(shown.endsWith(QStringLiteral("\nAAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAA")),
                 qPrintable(shown));
        QVERIFY(trustedCertificate(address).isEmpty());
        // Without a key, or without encryption, there is nothing to show.
        QVERIFY(!a.openLink(link));
        QVERIFY(shown.isEmpty());
        QVERIFY(!a.openLink(link + QStringLiteral("?tls=0#") + QString(43, u'A')));
        QVERIFY(shown.isEmpty());

        // At the first connection without a link, trusting takes a decision.
        a.login(address, QStringLiteral("Anna"), QStringLiteral("pw"));
        QTRY_COMPARE_WITH_TIMEOUT(asked, QStringLiteral("trustBox"), 10000);
        QTRY_COMPARE(a.connection().state(), Connection::State::Offline);
        QCOMPARE(shown.remove(u' ').size(), 43);
        QVERIFY(trustedCertificate(address).isEmpty());
    }

    void serversDoNotPassForOthers() {
        Window a;
        const ServerAddress address{QStringLiteral("127.0.0.1:%1").arg(port_), true, {}};
        bool accept = true;
        int asked = 0;
        QString text;
        QTimer answer;
        connect(&answer, &QTimer::timeout, &a, [&] {
            for (auto* box : a.findChildren<QMessageBox*>()) {
                if (!box->isVisible())
                    continue;
                if (box->objectName() == QStringLiteral("knownServerBox")) {
                    ++asked;
                    text = box->text();
                    if (!accept)
                        return box->button(QMessageBox::Cancel)->click();
                }
                for (auto* button : box->buttons())
                    if (box->buttonRole(button) == QMessageBox::AcceptRole)
                        return button->click();
            }
        });
        answer.start(50);
        const auto enter = [&] {
            a.findChild<ConnectPage*>()->setServer(address);
            a.get<QLineEdit>("nickname")->setText(QStringLiteral("Anna"));
            a.get<QLineEdit>("password")->setText(QStringLiteral("pw"));
            a.get<QPushButton>("connect")->click();
        };
        const auto leave = [&] {
            a.connection().close();
            QTRY_COMPARE(a.connection().state(), Connection::State::Offline);
        };
        enter();
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        leave();
        // Where it was met is remembered: the address and the key.
        const auto known = knownServers();
        QCOMPARE(known.size(), 1u);
        const auto id = known.begin()->first;
        QVERIFY(known.begin()->second.contains(address.url().toStdString()));
        QVERIFY(known.begin()->second.contains(trustedCertificate(address).toStdString()));
        enter();
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        leave();
        QCOMPARE(asked, 0);

        // As if that id belonged to a server somewhere else: no login without asking.
        const auto key = QStringLiteral("identities/") + QString::fromStdString(id);
        QSettings{}.setValue(key, QStringList{QStringLiteral("wss://voice.example.org:9870/ws"), QString(43, u'A')});
        accept = false;
        enter();
        QTRY_COMPARE_WITH_TIMEOUT(asked, 1, 10000);
        QTRY_COMPARE(a.connection().state(), Connection::State::Offline);
        QVERIFY2(text.contains(QStringLiteral("voice.example.org:9870")), qPrintable(text));
        QVERIFY(a.error().contains(QStringLiteral("claims to be another")));
        QCOMPARE(knownServers()[id].size(), 2u);
        // Whoever knows that it is the same is asked only once.
        accept = true;
        enter();
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QCOMPARE(asked, 2);
        leave();
        enter();
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QCOMPARE(asked, 2);
    }

    void peopleMeetInChannels() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        const auto self = a.connection().self();
        QVERIFY(self);
        // Reached by its address, the server is listed with its own name too.
        QTRY_COMPARE(a.get<QListWidget>("servers")->item(0)->text(),
                     QStringLiteral("Testserver <b> (127.0.0.1:%1)").arg(port_));
        b.login(port_, QStringLiteral("<i>Ben</i>"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        QTRY_VERIFY(a.tree().contains(QStringLiteral("<i>Ben</i>")));
        using Kind = Sounds::Kind;
        QTRY_VERIFY(a.sounds().lastPlayed() == Kind::Joined || a.sounds().lastPlayed() == Kind::Entered);
        QVERIFY(b.sounds().lastPlayed() == Kind::Connected);

        b.connection().join(2);
        QTRY_VERIFY(a.tree().endsWith(QStringLiteral("Talk: <i>Ben</i>")));
        QTRY_VERIFY(a.sounds().lastPlayed() == Kind::Departed);
        QTRY_VERIFY(b.sounds().lastPlayed() == Kind::Moved);
        b.get<QPushButton>("microphone")->click();
        QVERIFY(b.sounds().lastPlayed() == Kind::MicrophoneOff);
        QTRY_VERIFY(a.connection().server().users.rbegin()->second.muted);
        QVERIFY(b.connection().muted());
        b.get<QPushButton>("sound")->click();
        QVERIFY(b.connection().deafened());
        // Turning the microphone on again implies wanting to hear the others.
        b.get<QPushButton>("microphone")->click();
        QVERIFY(!b.connection().muted() && !b.connection().deafened());
        for (const char* name : {"microphone", "sound"})
            QVERIFY(!b.get<QPushButton>(name)->shortcut().isEmpty());
        b.get<QPushButton>("sound")->click();
        QTRY_VERIFY(a.connection().server().users.rbegin()->second.deafened);
        for (const char* name : {"microphone", "sound"})
            QVERIFY(!b.get<QPushButton>(name)->shortcut().isEmpty());
        picture(a, QStringLiteral("3-server"));
        picture(b, QStringLiteral("4-deafened"));
        QCOMPARE(a.get<QSplitter>("parts")->orientation(), Qt::Vertical);
        a.resize(1000, 620);
        QTRY_COMPARE(a.get<QSplitter>("parts")->orientation(), Qt::Horizontal);
        picture(a, QStringLiteral("4-wide"));
        a.resize(460, 620);
        QTRY_COMPARE(a.get<QSplitter>("parts")->orientation(), Qt::Vertical);

        b.connection().close();
        QTRY_VERIFY(!a.tree().contains(QStringLiteral("Ben")));
        QTRY_VERIFY(a.sounds().lastPlayed() == Kind::Left);
        QVERIFY(chatText(a.get<QTextBrowser>("log")).contains(QStringLiteral("<i>Ben</i>")));
        QVERIFY(b.error().isEmpty());
    }

    void namesInAnyScript() {
        Window a, b;
        a.login(port_, QStringLiteral("Jörg \U0001F3A7"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("日本語のなまえ"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        QTRY_VERIFY(a.item(QStringLiteral("日本語のなまえ")));
        QTRY_VERIFY(b.item(QStringLiteral("Jörg \U0001F3A7")));

        // Invisible characters could make a name look like somebody else's.
        Window c;
        c.login(port_, QStringLiteral("Jö\u200Brg"));
        QTRY_VERIFY_WITH_TIMEOUT(!c.error().isEmpty(), 10000);
        QVERIFY2(c.error().contains(QStringLiteral("nickname")), qPrintable(c.error()));
    }

    void peopleWriteToEachOther() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("B&n"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        QTRY_VERIFY(a.item(QStringLiteral("B&n")));

        const auto write = [](MessageInput* input, const QString& text) {
            QVERIFY(input && input->isEnabled());
            input->setText(text);
            QTest::keyClick(input, Qt::Key_Return);
            QVERIFY(input->text().isEmpty());
        };
        const auto text = [](Window& w) { return chatText(w.get<QTextBrowser>("log")); };
        write(a.get<MessageInput>("message"),
              QStringLiteral("<b>hi</b>  see https://example.org/?a=1&b=2, \U0001F469\u200D\U0001F467"));
        for (auto* w : {&a, &b})
            QTRY_VERIFY2(text(*w).contains(QStringLiteral(
                             "Anna: <b>hi</b>  see https://example.org/?a=1&b=2, \U0001F469\u200D\U0001F467")),
                         qPrintable(text(*w)));
        const auto html = b.get<QTextBrowser>("log")->toHtml();
        QVERIFY(html.contains(QStringLiteral("href=\"https://example.org/?a=1&amp;b=2\"")));
        // Script and file addresses stay text.
        write(a.get<MessageInput>("message"), QStringLiteral("javascript:x file:///c:/x"));
        QTRY_VERIFY(text(b).contains(QStringLiteral("file:///")));
        QCOMPARE(b.get<QTextBrowser>("log")->toHtml().count(QStringLiteral("href=")), 1);

        // A private message opens a tab, without taking away the one in use.
        auto* aTabs = a.get<QTabWidget>("conversations");
        auto* bTabs = b.get<QTabWidget>("conversations");
        a.get<MessageInput>("message")->setText(QStringLiteral("half written"));
        for (const auto& [id, user] : a.connection().server().users)
            if (user.nickname == "B&n")
                a.findChild<Chat*>()->openConversation(user);
        QCOMPARE(aTabs->currentIndex(), 1);
        write(aTabs->currentWidget()->findChild<MessageInput*>(), QStringLiteral("psst"));
        QTRY_COMPARE(bTabs->count(), 2);
        QCOMPARE(bTabs->currentIndex(), 0);
        QCOMPARE(bTabs->tabText(1), QStringLiteral("● Anna"));
        bTabs->setCurrentIndex(1);
        QCOMPARE(bTabs->tabText(1), QStringLiteral("Anna"));
        write(bTabs->currentWidget()->findChild<MessageInput*>(), QStringLiteral("what is it?"));
        auto* aView = aTabs->widget(1)->findChild<QTextBrowser*>();
        QTRY_VERIFY(chatText(aView).contains(QStringLiteral("B&n: what is it?")));
        QVERIFY(chatText(aView).contains(QStringLiteral("Anna: psst")));
        QVERIFY(!text(b).contains(QStringLiteral("psst")));
        QCOMPARE(a.get<MessageInput>("message")->text(), QStringLiteral("half written"));
        QCOMPARE(aTabs->tabText(1), QStringLiteral("B&&n"));
        picture(a, QStringLiteral("11-private"));
        aTabs->setCurrentIndex(0);
        picture(a, QStringLiteral("12-chat"));

        // Somebody who is gone cannot be written to, nor can a guest who takes the name.
        b.connection().close();
        auto* input = aTabs->widget(1)->findChild<MessageInput*>();
        QTRY_VERIFY(!input->isEnabled());
        Window c;
        c.login(port_, QStringLiteral("B&n"));
        QTRY_VERIFY(a.item(QStringLiteral("B&n")));
        QVERIFY(!input->isEnabled());
        Q_EMIT aTabs->tabCloseRequested(1);
        Q_EMIT aTabs->tabCloseRequested(0);
        QCOMPARE(aTabs->count(), 1);
    }

    void refusedMessagesComeBack() {
        Window a;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        auto* input = a.get<MessageInput>("message");
        QTRY_VERIFY(input->isEnabled());
        // Ten may follow each other directly.
        for (int n = 1; n <= 12 && input->text().isEmpty(); ++n) {
            input->setText(QStringLiteral("number %1").arg(n));
            QTest::keyClick(input, Qt::Key_Return);
        }
        QTRY_COMPARE(input->text(), QStringLiteral("number 12"));
    }

    void foldedChannelsStayFolded() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY(a.item(QStringLiteral("Ben")));
        auto* tree = a.get<QTreeWidget>("tree");
        tree->setCurrentItem(a.item(QStringLiteral("Ben")));
        a.item(QStringLiteral("Lobby"))->setExpanded(false);
        // Every change makes a new list, with the same entry chosen.
        Window c;
        c.login(port_, QStringLiteral("Cleo"));
        QTRY_VERIFY(a.item(QStringLiteral("Cleo")));
        QVERIFY(!a.item(QStringLiteral("Lobby"))->isExpanded());
        QVERIFY(a.item(QStringLiteral("Talk"))->isExpanded());
    }

    void messagesHaveSeveralLines() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        auto* input = a.get<MessageInput>("message");
        const auto log = [](Window& w) { return chatText(w.get<QTextBrowser>("log")); };
        const int one = input->height();
        QTest::keyClicks(input, QStringLiteral("first"));
        QTest::keyClick(input, Qt::Key_Return, Qt::ShiftModifier);
        QTest::keyClicks(input, QStringLiteral("second"));
        QCOMPARE(input->text(), QStringLiteral("first\nsecond"));
        QTRY_VERIFY(input->height() > one);
        const int two = input->height();
        // Pasted text keeps its lines, and is never formatted.
        QMimeData text;
        text.setHtml(QStringLiteral("<b>third</b>"));
        text.setText(QStringLiteral("\nthird\r\n\tfourth"));
        // What Ctrl+V does, without the clipboard that all programs share.
        const auto paste = [&](const QMimeData& data) { (input->*&Paster::insertFromMimeData)(&data); };
        paste(text);
        QCOMPARE(input->text(), QStringLiteral("first\nsecond\nthird\n\tfourth"));
        QTRY_VERIFY(input->height() > two);
        // Everything written is to be seen, in every look.
        const auto seen = [&] {
            const auto* around = input->parentWidget();
            const auto* below = a.get<QPushButton>("microphone");
            return around->rect().contains(input->geometry()) && below->height() >= below->minimumSizeHint().height() && !input->verticalScrollBar()->isVisible() &&
                   input->verticalScrollBar()->maximum() == 0 && input->firstLineShown() == 0;
        };
        QTRY_VERIFY(seen());
        picture(a, QStringLiteral("chat-lines"));
        for (const auto theme : {Theme::Black, Theme::NightBlue, Theme::TealDark, Theme::TealLight}) {
            applyTheme(theme, QApplication::font());
            QTRY_VERIFY(seen());
            picture(a, QStringLiteral("chat-lines-%1").arg(static_cast<int>(theme)));
        }
        applyTheme(Theme::System, QApplication::font());
        QTRY_VERIFY(seen());
        QTest::keyClick(input, Qt::Key_Return);
        QVERIFY(input->text().isEmpty());
        QTRY_COMPARE(input->height(), one);
        QTRY_VERIFY2(log(b).contains(QStringLiteral("Anna: first\nsecond\nthird\n")), qPrintable(log(b)));
        // It does not grow without end.
        input->setText(QString(40, u'\n'));
        QTRY_VERIFY(input->height() > two);
        QVERIFY(input->height() < 8 * one);
        // Only with something to say, and not more than the server takes.
        QTest::keyClick(input, Qt::Key_Return);
        input->setText(QString(2001, u'x'));
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(input->text().size(), 2001);
        QVERIFY(log(a).contains(QStringLiteral("2001")));
        input->clear();

        // A picture and files are asked about before anybody gets them.
        const auto answer = [&](bool send) {
            QTimer::singleShot(0, &a, [&a, send] {
                QTimer::singleShot(50, &a, [send] {
                    auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    QVERIFY(box);
                    QVERIFY2(box->text().contains(QStringLiteral("everyone in Lobby")), qPrintable(box->text()));
                    picture(*box, box->iconPixmap().isNull() || box->text().contains(QStringLiteral("got"))
                                      ? QStringLiteral("chat-paste-file") : QStringLiteral("chat-paste"));
                    for (auto* button : box->buttons())
                        if ((box->buttonRole(button) == QMessageBox::AcceptRole) == send)
                            return button->click();
                });
            });
        };
        QSignalSpy offered{&b.connection(), &Connection::fileOffered};
        QImage screenshot{800, 500, QImage::Format_RGB32};
        screenshot.fill(QColor{0x20, 0x60, 0xa0});
        QMimeData image;
        image.setImageData(screenshot);
        answer(false);
        paste(image);
        QTest::qWait(300);
        QCOMPARE(offered.count(), 0);
        QVERIFY(!log(a).contains(QStringLiteral(".png")));
        answer(true);
        paste(image);
        QTRY_COMPARE(offered.count(), 1);
        const auto offer = offered[0][0].value<FileOffer>();
        QVERIFY(QString::fromStdString(offer.name).endsWith(QStringLiteral(".png")));
        QTemporaryDir folder;
        const auto saved = folder.filePath(QStringLiteral("got.png"));
        b.connection().acceptFile(offer.offerId, saved);
        QTRY_VERIFY_WITH_TIMEOUT(!b.connection().transfers().empty() &&
                                     b.connection().transfers().front().status == Transfer::Status::Done, 20000);
        QCOMPARE(QImage{saved}.convertToFormat(QImage::Format_RGB32), screenshot);

        QMimeData files;
        files.setUrls({QUrl::fromLocalFile(saved)});
        answer(true);
        paste(files);
        QTRY_COMPARE(offered.count(), 2);
        QCOMPARE(offered[1][0].value<FileOffer>().name, std::string{"got.png"});
        // Text and a picture of it, as from a spreadsheet, is text.
        QMimeData cells;
        cells.setText(QStringLiteral("1\t2"));
        cells.setImageData(screenshot);
        paste(cells);
        QCOMPARE(input->text(), QStringLiteral("1\t2"));
    }

    void namesAreFoundInMessages() {
        const auto anna = QStringLiteral("Anna");
        for (const char* text : {"Anna", "hi anna!", "@Anna: look", "(ANNA)", "Annas or Anna"})
            QVERIFY2(mentions(QString::fromUtf8(text), anna), text);
        for (const char* text : {"", "Annas", "Susanna", "Hannah", "An na", "Anna2"})
            QVERIFY2(!mentions(QString::fromUtf8(text), anna), text);
        QVERIFY(mentions(QStringLiteral("ask B&n."), QStringLiteral("B&n")));
        QVERIFY(mentions(QStringLiteral("Hallo Jörg"), QStringLiteral("jÖrg")));
        // Short names are words, too.
        QVERIFY(!mentions(QStringLiteral("in an hour"), QStringLiteral("an")));
        QVERIFY(mentions(QStringLiteral("in @an hour"), QStringLiteral("an")));
        QVERIFY(!mentions(QStringLiteral("anything"), QString{}));
    }

    void messagesForUsAreTold() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        const auto anna = a.connection().self()->sessionId;
        QTRY_VERIFY(b.connection().server().users.contains(anna));
        QSignalSpy told{&a.tray(), &Tray::told}, toldBen{&b.tray(), &Tray::told};
        const auto log = [&] { return chatText(a.get<QTextBrowser>("log")); };
        a.hide();

        b.connection().writeToChannel(QStringLiteral("nobody in particular"));
        QTRY_VERIFY(log().contains(QStringLiteral("particular")));
        QCOMPARE(told.count(), 0);
        const auto plain = a.get<QTextBrowser>("log")->toHtml().count(QStringLiteral("background-color"));
        b.connection().writeToChannel(QStringLiteral("where is anna?"));
        QTRY_COMPARE(told.count(), 1);
        QCOMPARE(told[0][0].toString(), QStringLiteral("Ben mentions you"));
        QCOMPARE(told[0][1].toString(), QStringLiteral("where is anna?"));
        QVERIFY(a.get<QTextBrowser>("log")->toHtml().count(QStringLiteral("background-color")) > plain);
        picture(a, QStringLiteral("chat-mention"));

        // Nor does an announcement need a name.
        Q_EMIT a.connection().messageReceived({.from = 0, .to = {}, .text = "Pizza is here", .botName = "Testserver", .announcement = true});
        QCOMPARE(told.count(), 2);
        QCOMPARE(told[1][0].toString(), QStringLiteral("Announcement to everybody"));
        QCOMPARE(told[1][1].toString(), QStringLiteral("Pizza is here"));
        QVERIFY2(log().contains(QStringLiteral("Announcement: Pizza is here")), qPrintable(log()));
        picture(a, QStringLiteral("chat-announcement"));
        told.takeLast();

        // A click opens the window where it was written.
        b.connection().writeTo(anna, QStringLiteral("psst ") + QString(400, u'x'));
        QTRY_COMPARE(told.count(), 2);
        QCOMPARE(told[1][0].toString(), QStringLiteral("Ben to you"));
        QCOMPARE(told[1][1].toString().size(), 200);
        QCOMPARE(a.get<QTabWidget>("conversations")->currentIndex(), 0);
        Q_EMIT a.tray().messageClicked();
        QVERIFY(a.isVisible());
        QCOMPARE(a.get<QTabWidget>("conversations")->currentIndex(), 1);
        a.hide();

        // Not on a screen that others watch.
        a.connection().startSharing({});
        a.setShared({QStringLiteral("Screen"), QGuiApplication::primaryScreen(), {}});
        QVERIFY(a.connection().sharing());
        b.connection().writeTo(anna, QStringLiteral("while sharing"));
        QTRY_VERIFY(chatText(a.get<QTabWidget>("conversations")->widget(1)->findChild<QTextBrowser*>()).contains(
            QStringLiteral("while sharing")));
        QCOMPARE(told.count(), 2);
        a.connection().stopSharing();

        const auto choose = [&](Settings::Notify notify) {
            QTimer::singleShot(0, &a, [&, notify] {
                auto* dialog = qobject_cast<SettingsDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                auto* box = dialog->findChild<QComboBox*>(QStringLiteral("notify"));
                box->setCurrentIndex(box->findData(static_cast<int>(notify)));
                dialog->findChild<QTabWidget*>(QStringLiteral("pages"))->setCurrentIndex(1);
                picture(*dialog, QStringLiteral("settings-notify"));
                dialog->accept();
            });
            Q_EMIT a.findChild<ServerPage*>()->settingsRequested();
            QVERIFY(Settings::load().notify == notify);
        };
        choose(Settings::Notify::Who);
        b.connection().writeTo(anna, QStringLiteral("secret"));
        QTRY_COMPARE(told.count(), 3);
        QCOMPARE(told[2][1].toString(), QStringLiteral("Ben to you"));
        choose(Settings::Notify::Off);
        b.connection().writeToChannel(QStringLiteral("Anna, the last one"));
        QTRY_VERIFY(log().contains(QStringLiteral("the last one")));
        QCOMPARE(told.count(), 3);
        // Nobody is told what they wrote themselves.
        b.connection().writeToChannel(QStringLiteral("I am Ben"));
        QTRY_VERIFY(log().contains(QStringLiteral("I am Ben")));
        QCOMPARE(toldBen.count(), 0);
    }

    void fileNamesAreMadeSafe() {
        QCOMPARE(safeFileName(QStringLiteral("bericht.pdf")), QStringLiteral("bericht.pdf"));
        QCOMPARE(safeFileName(QStringLiteral("a<b>:c\"d|e?f*g")), QStringLiteral("a_b__c_d_e_f_g"));
        QCOMPARE(safeFileName(QStringLiteral("..\\..\\x.exe")), QStringLiteral("file.._.._x.exe"));
        QCOMPARE(safeFileName(QStringLiteral("notes. . ")), QStringLiteral("notes"));
        QCOMPARE(safeFileName(QStringLiteral("CON.txt")), QStringLiteral("_CON.txt"));
        QCOMPARE(safeFileName(QStringLiteral("console.txt")), QStringLiteral("console.txt"));
        QCOMPARE(safeFileName(QStringLiteral("tab\there")), QStringLiteral("tab_here"));
        QCOMPARE(safeFileName(QString{}), QStringLiteral("file"));
        QCOMPARE(safeFileName(QStringLiteral(".gitignore")), QStringLiteral("file.gitignore"));
        QCOMPARE(safeFileName(QStringLiteral(".gitignore"), true), QStringLiteral(".gitignore"));
        QCOMPARE(safeFileName(QStringLiteral(".."), true), QStringLiteral("file"));
        // Marks that turn the direction of text would make this look like a PDF.
        QCOMPARE(safeFileName(QStringLiteral("rechnung\u202Efdp.exe")), QStringLiteral("rechnungfdp.exe"));
        QCOMPARE(safeFileName(QStringLiteral("a\u200Bb\uFEFF.txt")), QStringLiteral("ab.txt"));
        QCOMPARE(safeFileName(QStringLiteral("COM\u00B9.txt")), QStringLiteral("_COM\u00B9.txt"));
        QCOMPARE(safeFileName(QStringLiteral("lpt\u00B3")), QStringLiteral("_lpt\u00B3"));
        QCOMPARE(safeFileName(QStringLiteral("CONIN$")), QStringLiteral("_CONIN$"));
        QCOMPARE(safeFileName(QStringLiteral("conout$.log")), QStringLiteral("_conout$.log"));
        QCOMPARE(safeFileName(QStringLiteral("coninx.txt")), QStringLiteral("coninx.txt"));
    }

    void peopleSendFiles() {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        // Big enough that the sender has to wait for the receiver.
        QByteArray content(3 * 1024 * 1024 + 17, Qt::Uninitialized);
        for (qsizetype i = 0; i < content.size(); ++i)
            content[i] = static_cast<char>((i * 7919) >> 3);
        const auto source = folder.filePath(QStringLiteral("daten.bin"));
        {
            QFile file{source};
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(content);
        }

        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady() && b.connection().voiceReady(), 10000);
        QTRY_VERIFY(a.item(QStringLiteral("Ben")));
        QVERIFY(a.connection().filesSupported());
        QVERIFY(a.get<QTabWidget>("conversations")->widget(0)->findChild<QToolButton*>()->isEnabled());

        std::uint32_t offered = 0;
        connect(&b.connection(), &Connection::fileOffered, this, [&](const FileOffer& offer) { offered = offer.offerId; });
        const auto transfer = [&](bool relayOnly, const QString& target) {
            offered = 0;
            a.connection().setRelayOnly(relayOnly);
            b.connection().setRelayOnly(relayOnly);
            a.findChild<Chat*>()->sendFiles({source});
            QTRY_VERIFY(offered);
            const auto log = b.get<QTextBrowser>("log");
            QTRY_VERIFY(chatText(log).contains(QStringLiteral("Anna: offers daten.bin")));
            QVERIFY(log->toHtml().contains(QStringLiteral("openspeak-file:%1").arg(offered)));
            QVERIFY(chatText(a.get<QTextBrowser>("log")).contains(QStringLiteral("You offer daten.bin")));
            const auto before = std::pair{a.connection().transfers().size(), b.connection().transfers().size()};
            b.connection().acceptFile(offered, target);
            const auto last = [](Window& w) { return w.connection().transfers().back(); };
            QTRY_VERIFY(a.connection().transfers().size() > before.first &&
                        b.connection().transfers().size() > before.second);
            QTRY_VERIFY_WITH_TIMEOUT(last(b).status != Transfer::Status::Connecting &&
                                         last(b).status != Transfer::Status::Running,
                                     30000);
            QVERIFY2(last(b).status == Transfer::Status::Done, qPrintable(last(b).error));
            QTRY_VERIFY_WITH_TIMEOUT(last(a).status == Transfer::Status::Done, 10000);
            QCOMPARE(last(a).relayed, relayOnly);
            // Relay only just keeps the other addresses from being announced; checks still go out
            // from them. Between two clients on one computer, the relay then lets the receiver's
            // answers go to the sender directly now and then, so its side tells "direct" rightly.
            if (!relayOnly)
                QVERIFY(!last(b).relayed);
            QCOMPARE(last(b).bytes, static_cast<std::uint64_t>(content.size()));
            QFile file{target};
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(file.readAll() == content);
            QVERIFY(!QFile::exists(target + QStringLiteral(".part")));
            // Names come from others, and are shown as they are, never as HTML.
            const auto labels = b.get<QWidget>("transfers")->findChildren<QLabel*>();
            QVERIFY(!labels.isEmpty());
            for (const auto* label : labels)
                QCOMPARE(label->textFormat(), Qt::PlainText);
        };
        transfer(false, folder.filePath(QStringLiteral("direkt.bin")));
        picture(b, QStringLiteral("26-files"));
        transfer(true, folder.filePath(QStringLiteral("relay.bin")));
        // A file somebody else calls like the unfinished one stays, and an old one is replaced.
        {
            QFile foreign{folder.filePath(QStringLiteral("alt.bin.part"))};
            QVERIFY(foreign.open(QIODevice::WriteOnly));
            foreign.write("mine");
            QFile old{folder.filePath(QStringLiteral("alt.bin"))};
            QVERIFY(old.open(QIODevice::WriteOnly));
            old.write("old");
        }
        offered = 0;
        a.connection().setRelayOnly(false);
        b.connection().setRelayOnly(false);
        a.findChild<Chat*>()->sendFiles({source});
        QTRY_VERIFY(offered);
        const auto first = offered;
        offered = 0;
        a.findChild<Chat*>()->sendFiles({source});
        QTRY_VERIFY(offered);
        // Two with the same target at the same time do not get in each other's way.
        const auto same = folder.filePath(QStringLiteral("alt.bin"));
        b.connection().acceptFile(first, same);
        b.connection().acceptFile(offered, same);
        const auto both = [&] {
            const auto& all = b.connection().transfers();
            return all.size() >= 2 && all[all.size() - 1].status == Transfer::Status::Done &&
                   all[all.size() - 2].status == Transfer::Status::Done;
        };
        QTRY_VERIFY_WITH_TIMEOUT(both(), 30000);
        for (const auto* name : {"alt.bin", "alt (2).bin"}) {
            QFile file{folder.filePath(QString::fromLatin1(name))};
            QVERIFY2(file.open(QIODevice::ReadOnly), name);
            QVERIFY(file.readAll() == content);
        }
        QFile foreign{same + QStringLiteral(".part")};
        QVERIFY(foreign.open(QIODevice::ReadOnly));
        QCOMPARE(foreign.readAll(), QByteArray{"mine"});
        foreign.close();
        QCOMPARE(QDir{folder.path()}.entryList({QStringLiteral("*.part")}).size(), 1);
        QVERIFY(b.findChild<QWidget*>(QStringLiteral("transfers"))->isVisible());
        b.findChild<QPushButton*>(QStringLiteral("clearTransfers"))->click();
        QVERIFY(b.connection().transfers().empty());
        QVERIFY(!b.findChild<QWidget*>(QStringLiteral("transfers"))->isVisible());

        // A folder arrives with what is in it, also files in folders below and empty ones.
        const auto tree = folder.filePath(QStringLiteral("Projekt"));
        QVERIFY(QDir{}.mkpath(tree + QStringLiteral("/Bilder/Alt")));
        QVERIFY(QFile::copy(source, tree + QStringLiteral("/Bilder/Alt/groß.bin")));
        {
            QFile notes{tree + QStringLiteral("/notizen.txt")};
            QVERIFY(notes.open(QIODevice::WriteOnly));
            notes.write("Hallo");
            QFile hidden{tree + QStringLiteral("/.gitignore")};
            QVERIFY(hidden.open(QIODevice::WriteOnly));
            QFile empty{tree + QStringLiteral("/Bilder/leer.txt")};
            QVERIFY(empty.open(QIODevice::WriteOnly));
        }
        offered = 0;
        a.findChild<Chat*>()->sendFiles({tree});
        QTRY_VERIFY(offered);
        QVERIFY(b.connection().offer(offered)->folder);
        QTRY_VERIFY(chatText(b.get<QTextBrowser>("log")).contains(QStringLiteral("Anna: offers the folder Projekt")));
        const auto copy = folder.filePath(QStringLiteral("Kopie"));
        b.connection().acceptFile(offered, copy);
        QTRY_VERIFY_WITH_TIMEOUT(!b.connection().transfers().empty() &&
                                     b.connection().transfers().back().status == Transfer::Status::Done,
                                 30000);
        QVERIFY(b.connection().transfers().back().folder);
        QCOMPARE(b.connection().transfers().back().size, static_cast<std::uint64_t>(content.size() + 5));
        {
            QFile big{copy + QStringLiteral("/Bilder/Alt/groß.bin")};
            QVERIFY(big.open(QIODevice::ReadOnly));
            QVERIFY(big.readAll() == content);
            QFile notes{copy + QStringLiteral("/notizen.txt")};
            QVERIFY(notes.open(QIODevice::ReadOnly));
            QCOMPARE(notes.readAll(), QByteArray{"Hallo"});
        }
        QVERIFY(QFileInfo{copy + QStringLiteral("/Bilder/leer.txt")}.isFile());
        QVERIFY(QFileInfo{copy + QStringLiteral("/.gitignore")}.isFile());
        // A folder is read in the background, and what is in it does not get lost on the way.
        const auto nothing = folder.filePath(QStringLiteral("Leer"));
        QVERIFY(QDir{}.mkpath(nothing));
        a.findChild<Chat*>()->sendFiles({nothing});
        QTRY_VERIFY(chatText(a.get<QTextBrowser>("log")).contains(
            QStringLiteral("Leer cannot be sent: it is empty or cannot be read")));
        QVERIFY(!QFileInfo::exists(copy + QStringLiteral(".part")));

        // Over the limit, a download waits until one before it is done.
        b.connection().setTransferLimits(3, 1);
        std::vector<std::uint32_t> offers;
        connect(&b.connection(), &Connection::fileOffered, this,
                [&](const FileOffer& offer) { offers.push_back(offer.offerId); });
        a.findChild<Chat*>()->sendFiles({source});
        a.findChild<Chat*>()->sendFiles({source});
        QTRY_COMPARE(offers.size(), 2u);
        b.findChild<QPushButton*>(QStringLiteral("clearTransfers"))->click();
        b.connection().acceptFile(offers[0], folder.filePath(QStringLiteral("eins.bin")));
        b.connection().acceptFile(offers[1], folder.filePath(QStringLiteral("zwei.bin")));
        QCOMPARE(b.connection().transfers().size(), 2u);
        QVERIFY(b.connection().transfers()[1].status == Transfer::Status::Waiting);
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().transfers()[0].status == Transfer::Status::Done, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().transfers()[1].status == Transfer::Status::Done, 30000);
        QVERIFY(QFileInfo{folder.filePath(QStringLiteral("zwei.bin"))}.size() == content.size());

        // A sender over its limit lets the receiver know that it comes back later.
        b.connection().setTransferLimits(3, 3);
        a.connection().setTransferLimits(1, 3);
        bool toldToWait = false;
        connect(&b.connection(), &Connection::transfersChanged, this, [&] {
            for (const auto& t : b.connection().transfers())
                toldToWait = toldToWait || (t.status == Transfer::Status::Waiting && t.offerId == offers.back());
        });
        offers.clear();
        a.findChild<Chat*>()->sendFiles({source});
        a.findChild<Chat*>()->sendFiles({source});
        QTRY_COMPARE(offers.size(), 2u);
        b.findChild<QPushButton*>(QStringLiteral("clearTransfers"))->click();
        b.connection().acceptFile(offers[0], folder.filePath(QStringLiteral("drei.bin")));
        b.connection().acceptFile(offers[1], folder.filePath(QStringLiteral("vier.bin")));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().transfers().size() == 2 &&
                                     b.connection().transfers()[0].status == Transfer::Status::Done &&
                                     b.connection().transfers()[1].status == Transfer::Status::Done,
                                 60000);
        QVERIFY(toldToWait);
        QVERIFY(QFileInfo{folder.filePath(QStringLiteral("vier.bin"))}.size() == content.size());
        a.connection().setTransferLimits(3, 3);

        // The server allows ten offers at once and then one each second. More than that follow, and on
        // a quick computer they would come too early.
        QTest::qWait(3000);

        // Whoever never connects does not keep the place of others, on either side.
        const auto lastOf = [](Window& w) { return w.connection().transfers().back(); };
        offers.clear();
        a.findChild<Chat*>()->sendFiles({source});
        QTRY_COMPARE(offers.size(), 1u);
        a.connection().setConnectTimeout(std::chrono::milliseconds{0});
        const auto sent = a.connection().transfers().size();
        b.connection().acceptFile(offers[0], folder.filePath(QStringLiteral("nie.bin")));
        QTRY_COMPARE(a.connection().transfers().size(), sent + 1);
        QTRY_VERIFY(lastOf(a).status == Transfer::Status::Failed);
        QTRY_VERIFY(lastOf(b).status == Transfer::Status::Failed);
        a.connection().setConnectTimeout(std::chrono::seconds{60});
        a.connection().clearTransfers();

        // The same thing saved twice comes twice, one after the other.
        offers.clear();
        a.findChild<Chat*>()->sendFiles({source});
        QTRY_COMPARE(offers.size(), 1u);
        b.findChild<QPushButton*>(QStringLiteral("clearTransfers"))->click();
        b.connection().acceptFile(offers[0], folder.filePath(QStringLiteral("doppelt.bin")));
        b.connection().acceptFile(offers[0], folder.filePath(QStringLiteral("doppelt.bin")));
        QCOMPARE(b.connection().transfers().size(), 2u);
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().transfers()[0].status == Transfer::Status::Done &&
                                     b.connection().transfers()[1].status == Transfer::Status::Done,
                                 60000);

        // Cancelled before both sides are connected, it ends on both, and takes up no room.
        b.findChild<QPushButton*>(QStringLiteral("clearTransfers"))->click();
        QTRY_VERIFY(std::ranges::all_of(a.connection().transfers(),
                                        [](const Transfer& t) { return t.status == Transfer::Status::Done; }));
        a.findChild<QPushButton*>(QStringLiteral("clearTransfers"))->click();
        b.connection().acceptFile(offers[0], folder.filePath(QStringLiteral("doch nicht.bin")));
        QVERIFY(b.connection().transfers().back().status == Transfer::Status::Connecting);
        b.connection().cancelTransfer(b.connection().transfers().back().id);
        QVERIFY(b.connection().transfers().back().status == Transfer::Status::Cancelled);
        QTRY_VERIFY(!a.connection().transfers().empty() &&
                    a.connection().transfers().back().status == Transfer::Status::Failed);
        QTest::qWait(200);
        QVERIFY(b.connection().transfers().back().status == Transfer::Status::Cancelled);
        QVERIFY(!QFileInfo::exists(folder.filePath(QStringLiteral("doch nicht.bin.part"))));

        // Accepted by somebody who leaves at once, it ends as well.
        a.connection().clearTransfers();
        offered = 0;
        {
            Window c;
            c.login(port_, QStringLiteral("Clara"));
            QTRY_VERIFY(c.connection().filesSupported());
            std::uint32_t theirs = 0;
            connect(&c.connection(), &Connection::fileOffered, this, [&](const FileOffer& offer) { theirs = offer.offerId; });
            a.findChild<Chat*>()->sendFiles({source});
            QTRY_VERIFY(theirs);
            c.connection().acceptFile(theirs, folder.filePath(QStringLiteral("weg.bin")));
            c.connection().close();
            QTRY_COMPARE(a.connection().transfers().size(), 1u);
            QTRY_VERIFY(a.connection().transfers()[0].status == Transfer::Status::Failed);
        }

        // An offer that is taken back cannot be accepted any more.
        QTRY_VERIFY(offered);
        QVERIFY(b.connection().offer(offered));
        a.connection().close();
        QTRY_VERIFY(!b.connection().offer(offered));
    }

    void versionsAreCompared() {
        QVERIFY(isNewer(QStringLiteral("0.1.1"), QStringLiteral("0.1.0")));
        QVERIFY(isNewer(QStringLiteral("v0.10.0"), QStringLiteral("0.9.0")));
        QVERIFY(isNewer(QStringLiteral("1.0"), QStringLiteral("0.99.99")));
        QVERIFY(!isNewer(QStringLiteral("0.1.0"), QStringLiteral("0.1.0")));
        QVERIFY(!isNewer(QStringLiteral("0.1.0"), QStringLiteral("0.2.0")));
        QVERIFY(!isNewer(QStringLiteral("0.2.0-beta"), QStringLiteral("0.1.0")));
        QVERIFY(!isNewer(QStringLiteral("x"), QStringLiteral("0.1.0")));

        const auto name = installerName(QStringLiteral("0.2.0"));
        const auto release = [&](QByteArray text) { return parseRelease(text.replace("FILE", name.toLatin1())); };
        const auto full = release(json(
            "{'tag_name': 'v0.2.0', 'html_url': 'https://github.com/x/y/releases/tag/v0.2.0', "
            "'body': '\\n- Neu\\n', 'assets': [{'name': 'notes.txt'}, {'name': 'FILE', 'size': 100, "
            "'browser_download_url': 'https://github.com/x/y/releases/download/v0.2.0/FILE', "
            "'digest': 'sha256:a549929319f9120716677c685535ca4671e4b937b5fdc87e2585f32d8eb30e8c'}]}"));
        QVERIFY(full);
        QCOMPARE(full->version, QStringLiteral("0.2.0"));
        QCOMPARE(full->size, 100);
        QCOMPARE(full->notes, QStringLiteral("- Neu"));
        QCOMPARE(full->sha256.toHex(), QByteArray{"a549929319f9120716677c685535ca4671e4b937b5fdc87e2585f32d8eb30e8c"});
        QVERIFY(full->installer.toString().endsWith(name));
        // Without a checksum, or from an unencrypted address elsewhere, only the page is offered.
        const auto unchecked = release(json(
            "{'tag_name': 'v0.2.0', 'html_url': 'https://example.org', 'assets': [{'name': "
            "'FILE', 'size': 100, 'browser_download_url': 'https://example.org/a'}]}"));
        QVERIFY(unchecked && unchecked->installer.isEmpty() && !unchecked->page.isEmpty());
        const auto plain = release(json(
            "{'tag_name': 'v0.2.0', 'assets': [{'name': 'FILE', 'size': 100, "
            "'browser_download_url': 'http://example.org/a', "
            "'digest': 'sha256:a549929319f9120716677c685535ca4671e4b937b5fdc87e2585f32d8eb30e8c'}]}"));
        QVERIFY(plain && plain->installer.isEmpty());
        QVERIFY(!release(json("{'tag_name': 'v0.2.0', 'prerelease': true}")));
        QVERIFY(!release(json("{'tag_name': 'nightly'}")));
        QVERIFY(!release("<html>"));
#ifdef Q_OS_WIN
        // What the build makes is not signed, but Inno Setup is.
        QVERIFY(signerOf(QCoreApplication::applicationFilePath()).isEmpty());
        QVERIFY(!signerOf(QStringLiteral(OPENSPEAK_SOURCE_DIR "/../.tools/innosetup/ISCC.exe")).isEmpty() ||
                !QFile::exists(QStringLiteral(OPENSPEAK_SOURCE_DIR "/../.tools/innosetup/ISCC.exe")));
#endif
    }

    void authoritiesDoNotReplaceTrustedKeys() {
        Window w;
        w.login(port_, QStringLiteral("Anna"));
        auto& connection = w.connection();
        QSignalSpy closed{&connection, &Connection::closed};
        QString shown;
        QTimer::singleShot(0, this, [&] {
            if (auto* box = w.findChild<QMessageBox*>(QStringLiteral("publicCertificateBox"))) {
                shown = box->text();
                box->button(QMessageBox::Cancel)->click();
            }
        });
        connection.closeForTest({CloseReason::Untrusted, "certificate_now_public", {}, {}, std::string(43, 'A')});
        QVERIFY(shown.contains(QStringLiteral("authority")));
        QCOMPARE(closed.size(), 1);
        QVERIFY(connection.state() == Connection::State::Offline);

        // A link leads elsewhere while the question is open: the answer is not for that server.
        const ServerAddress elsewhere{QStringLiteral("127.0.0.1:1"), false, {}};
        bool clicked = false;
        QTimer::singleShot(0, this, [&] {
            if (auto* box = w.findChild<QMessageBox*>(QStringLiteral("publicCertificateBox"))) {
                connection.open(elsewhere, QStringLiteral("Anna"), {}, Profile::create("test"));
                connection.close();
                for (auto* button : box->buttons())
                    if (box->buttonRole(button) == QMessageBox::AcceptRole) {
                        clicked = true;
                        button->click();
                    }
            }
        });
        connection.closeForTest({CloseReason::Untrusted, "certificate_now_public", {}, {}, std::string(43, 'A')});
        QVERIFY(clicked);
        QVERIFY(connection.state() == Connection::State::Offline);
        QVERIFY(trustedCertificate(elsewhere).isEmpty());
        QVERIFY(trustedCertificate({QStringLiteral("127.0.0.1:%1").arg(port_), false, {}}).isEmpty());
    }

    void keysOfLinksCountOnceTheyWork() {
        Window w;
        auto& connection = w.connection();
        // Nobody is there, so nothing vouches for the key in the link.
        const ServerAddress wrong{QStringLiteral("127.0.0.1:1"), true, QString(43, u'C')};
        w.login(wrong, QStringLiteral("Anna"), {});
        QTRY_VERIFY_WITH_TIMEOUT(connection.state() == Connection::State::Offline, 15000);
        QVERIFY(trustedCertificate(wrong).isEmpty());
    }

    void theNewerConnectionStays() {
        // The same person on two computers.
        const auto profile = Profile::create("test");
        Window first, second;
        first.setProfile(profile);
        second.setProfile(profile);
        first.login(port_, QStringLiteral("Anna"));
        QTRY_COMPARE_WITH_TIMEOUT(first.connection().state(), Connection::State::Online, 10000);
        second.login(port_, QStringLiteral("Anna"));
        QTRY_COMPARE_WITH_TIMEOUT(second.connection().state(), Connection::State::Online, 10000);
        QTRY_COMPARE(first.connection().state(), Connection::State::Offline);
        QVERIFY2(first.error().contains(QStringLiteral("connected again")), qPrintable(first.error()));
        QTest::qWait(1500);  // It does not come back by itself.
        QCOMPARE(first.connection().state(), Connection::State::Offline);
        QCOMPARE(second.connection().state(), Connection::State::Online);
    }

    void brokenEncryptionIsTriedAgain() {
        Window w;
        w.login(port_, QStringLiteral("Anna"));
        auto& connection = w.connection();
        QTRY_COMPARE_WITH_TIMEOUT(connection.state(), Connection::State::Online, 10000);
        // The line broke in the middle of setting up the encryption.
        connection.closeForTest({CloseReason::Untrusted, {}, "TLS connection failed", {}, {}});
        QCOMPARE(connection.state(), Connection::State::Reconnecting);
        QTRY_COMPARE_WITH_TIMEOUT(connection.state(), Connection::State::Online, 15000);
        // Another key is another matter.
        connection.closeForTest({CloseReason::Untrusted, "certificate_changed", {}, {}, {}});
        QCOMPARE(connection.state(), Connection::State::Offline);
    }

    void volumesBelongToThePersonNotTheName() {
        Window w;
        auto& connection = w.connection();
        User anna;
        anna.nickname = "Anna";
        anna.fingerprint = "AAAA-1111";
        anna.accountId = 1;
        auto impostor = anna;
        impostor.fingerprint = "BBBB-2222";
        impostor.accountId = 2;
        connection.setVolumeOf(anna, 30);
        connection.setScreenVolumeOf(anna, 40, true);
        QCOMPARE(connection.volumeOf(impostor), 100);
        QCOMPARE(connection.screenVolumeOf(impostor), 100);
        QVERIFY(!connection.screenMutedOf(impostor));
        anna.nickname = "Anna 2";
        QCOMPARE(connection.volumeOf(anna), 30);
        QCOMPARE(connection.screenVolumeOf(anna), 40);
        QVERIFY(connection.screenMutedOf(anna));

        // Without a database the keys are others after each restart, so there the name counts.
        User ben;
        ben.nickname = "Ben";
        ben.fingerprint = "CCCC-3333";
        connection.setVolumeOf(ben, 60);
        connection.setScreenVolumeOf(ben, 70, false);
        ben.fingerprint = "DDDD-4444";
        QCOMPARE(connection.volumeOf(ben), 60);
        QCOMPARE(connection.screenVolumeOf(ben), 70);
    }

    void silentCamerasAreReported() {
        qputenv("OPENSPEAK_TEST_CAMERA", "silent");
        struct Reset {
            ~Reset() { qunsetenv("OPENSPEAK_TEST_CAMERA"); }
        } reset;
        Window a;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        a.cameraCapture().setPatience(300);
        QSignalSpy failed{&a.cameraCapture(), &CameraCapture::failed};
        a.get<QPushButton>("camera")->click();
        QVERIFY(a.connection().cameraOn());
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(!a.connection().cameraOn());
        QVERIFY(!a.cameraCapture().running());
    }

    void closedWindowsGiveNoSound() {
        // Recording the own program would send the voices of the others back to them.
        ScreenSound sound;
        SoundCapture capture{sound};
        QSignalSpy failed{&capture, &SoundCapture::failed};
        ScreenCapture::Source source;
#ifdef Q_OS_WIN
        source.window = reinterpret_cast<HWND>(std::intptr_t{0x7ffffff0});
#else
        source.window = std::uint32_t{0x7ffffff0};
#endif
        capture.start(source);
        QVERIFY(!capture.running());
        QTRY_COMPARE(failed.size(), 1);
    }

    void releaseNotesArePlain() {
        QCOMPARE(plainNotes(QStringLiteral("Better.\r\nSay so.\r\n\r\n- **Files:** They\r\n  arrive.\r\n- **Chat:** Fast.")),
                 QStringLiteral("Better. Say so.\n\n- Files: They arrive.\n- Chat: Fast."));
        QCOMPARE(plainNotes(QStringLiteral("Do this:\n1. One\n2. Two\n   and a half\n\n## Next\n\nText")),
                 QStringLiteral("Do this:\n1. One\n2. Two and a half\n\n## Next\n\nText"));
        // Shown as they are written, instead of fetched or hidden behind other words.
        for (const auto* text : {"![x](file://host/share/x.png)", "<img src=\"http://host/x.png\">", "[here](https://host)"})
            QCOMPARE(plainNotes(QString::fromLatin1(text)), QString::fromLatin1(text));
        QCOMPARE(plainNotes({}), QString{});
    }

    void updatesAreOffered() {
#ifndef Q_OS_WIN
        QVERIFY2(!updatesSupported(), "the system does that for packages");
#endif
        const AsAppImage image;
        QVERIFY(updatesSupported());
        FakeWeb web;
        QByteArray installer(300 * 1024, 'x');
        qputenv("OPENSPEAK_UPDATE_URL", web.url(QStringLiteral("/latest")).toUtf8());
        Window w;
        qunsetenv("OPENSPEAK_UPDATE_URL");
        auto* bar = w.get<QWidget>("updateBar");
        QVERIFY(!bar->isVisible());

        // Only a check that got an answer counts as one.
        w.checkForUpdates(false);
        QTRY_COMPARE(web.requests, 1);
        QTest::qWait(200);
        QVERIFY(!w.settings().lastUpdateCheck.isValid());
        web.publish(QStringLiteral("9.0.0"), installer);

        // Fetched in the background, and offered once it is here and checked.
        w.checkForUpdates(false);
        QTRY_VERIFY(bar->isVisible());
        QCOMPARE(web.userAgent, QByteArray{"OpenSpeak/" OPENSPEAK_VERSION});
        QVERIFY(w.get<QLabel>("updateText")->text().contains(QStringLiteral("OpenSpeak 9.0.0 is ready")));
        QVERIFY(w.get<QPushButton>("updateOnQuit")->isVisible());
        QVERIFY(w.get<QPushButton>("updateNotes")->isVisible());
        QVERIFY(w.settings().lastUpdateCheck.isValid());
        QCOMPARE(Settings::load().lastUpdateCheck.toSecsSinceEpoch(), w.settings().lastUpdateCheck.toSecsSinceEpoch());
        // All fit into the narrow window, on as many lines as that takes.
        for (const auto* button : bar->findChildren<QPushButton*>()) {
            QTRY_VERIFY2(button->width() >= button->sizeHint().width(), qPrintable(button->text()));
            // The bar takes a moment longer to have room for all lines.
            QTRY_VERIFY2(bar->rect().contains({button->mapTo(bar, QPoint{}), button->size()}),
                         qPrintable(button->text()));
        }
        picture(w, QStringLiteral("27-update"));

        QString notes;
        Qt::TextFormat format = Qt::AutoText;
        QTimer::singleShot(0, &w, [&] {
            if (auto* box = w.findChild<QMessageBox*>(QStringLiteral("updateNotesBox"))) {
                notes = box->text();
                format = box->textFormat();
                box->button(QMessageBox::Close)->click();
            }
        });
        w.get<QPushButton>("updateNotes")->click();
        QCOMPARE(notes, QStringLiteral("- Schneller als vorher"));
        QCOMPARE(format, Qt::PlainText);

        // A skipped version comes back only when asked for.
        w.get<QPushButton>("updateSkip")->click();
        QVERIFY(!bar->isVisible());
        QCOMPARE(QSettings{}.value(QStringLiteral("updates/skipped")).toString(), QStringLiteral("9.0.0"));
        auto requests = web.requests;
        w.checkForUpdates(false);
        QTRY_VERIFY(web.requests > requests);
        QTest::qWait(200);
        QVERIFY(!bar->isVisible());
        w.checkForUpdates(true);
        QTRY_VERIFY(bar->isVisible());

        // Started at once, and OpenSpeak comes back afterwards.
        QString started;
        bool restart = false;
        w.setInstaller([&](const QString& path, bool again) {
            started = path;
            restart = again;
            return true;
        });
        w.get<QPushButton>("updateNow")->click();
        QTRY_VERIFY(!started.isEmpty());
        QVERIFY(restart);
        QCOMPARE(QFileInfo{started}.fileName(), installerName(QStringLiteral("9.0.0")));
        QFile file{started};
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll() == installer);
        file.close();

        // Or when OpenSpeak is closed, quietly. Nothing happens on quitting unless asked for.
        started.clear();
        w.installOnQuit();
        QVERIFY(started.isEmpty());
        w.get<QPushButton>("updateOnQuit")->click();
        QVERIFY(w.get<QLabel>("updateText")->text().contains(QStringLiteral("when you quit")));
        QVERIFY(!w.get<QPushButton>("updateOnQuit")->isVisible());
        w.installOnQuit();
        QCOMPARE(QFileInfo{started}.fileName(), installerName(QStringLiteral("9.0.0")));
        QVERIFY(!restart);

        // Installed at once after all, only one installer runs, not another one on quitting.
        w.get<QPushButton>("updateOnQuit")->click();
        int installers = 0;
        w.setInstaller([&](const QString&, bool) {
            ++installers;
            return true;
        });
        w.get<QPushButton>("updateNow")->click();
        w.installOnQuit();
        QCOMPARE(installers, 1);


        // Changed while it waited, it is not started, and fetched again when asked for.
        {
            QFile changed{started};
            QVERIFY(changed.open(QIODevice::WriteOnly));
            changed.write(QByteArray(installer.size(), 'y'));
        }
        w.get<QPushButton>("updateNow")->click();
        QCOMPARE(installers, 1);
        QVERIFY(w.get<QLabel>("updateText")->text().contains(QStringLiteral("was changed")));
        w.get<QPushButton>("updateNow")->click();
        QTRY_COMPARE(installers, 2);

        // An installer that cannot be started stays offered.
        w.setInstaller([&]([[maybe_unused]] const QString& path, bool) {
#ifdef Q_OS_WIN
            // Nobody can replace it at this moment.
            QFile locked{path};
            [&] { QVERIFY(!locked.open(QIODevice::ReadWrite)); }();
#endif
            return false;
        });
        w.get<QPushButton>("updateNow")->click();
        QVERIFY(w.get<QLabel>("updateText")->text().contains(QStringLiteral("could not be installed")));
        QVERIFY(bar->isVisible());

        // Nor is one started when Windows shuts down, which would end it halfway.
        w.setInstaller([&](const QString&, bool) {
            ++installers;
            return true;
        });
        w.get<QPushButton>("updateOnQuit")->click();
        QSessionManager* none = nullptr;
        void* arguments[] = {nullptr, static_cast<void*>(none)};
        const auto shutdown = QMetaMethod::fromSignal(&QGuiApplication::commitDataRequest);
        qApp->qt_metacall(QMetaObject::InvokeMetaMethod, shutdown.methodIndex(), arguments);
        w.installOnQuit();
        QCOMPARE(installers, 2);
    }

    void appImagesAreReplaced() {
#ifdef Q_OS_WIN
        QSKIP("only on Linux");
#else
        const AsAppImage image;
        const QByteArray content(3 * 1024 * 1024 + 5, 'n');
        FakeWeb web;
        web.publish(QStringLiteral("9.0.0"), content);
        qputenv("OPENSPEAK_UPDATE_URL", web.url(QStringLiteral("/latest")).toUtf8());
        {
            // At once, and whoever started the program starts it again.
            Window w;
            QSignalSpy quit{&w, &MainWindow::quitRequested};
            w.checkForUpdates(false);
            QTRY_VERIFY(w.get<QWidget>("updateBar")->isVisible());
            QCOMPARE(image.content(), QByteArray{"old"});
            QVERIFY(!w.restartWanted());
            w.get<QPushButton>("updateNow")->click();
            QCOMPARE(quit.size(), 1);
            QVERIFY(w.restartWanted());
            QVERIFY(image.content() == content);
            QVERIFY(QFileInfo{image.path}.isExecutable());
            // Nothing is left next to it.
            QCOMPARE(QDir{image.folder.path()}.entryList(QDir::Files | QDir::Hidden).size(), 1);
        }
        web.publish(QStringLiteral("9.0.1"), "even newer");
        {
            // Or when the program ends, for the next time.
            Window w;
            w.checkForUpdates(false);
            QTRY_VERIFY(w.get<QPushButton>("updateOnQuit")->isVisible());
            w.get<QPushButton>("updateOnQuit")->click();
            QVERIFY(image.content() == content);
            w.installOnQuit();
            QCOMPARE(image.content(), QByteArray{"even newer"});
            QVERIFY(!w.restartWanted());
        }
        {
            // Moved while the program runs, there is nothing to replace.
            Window w;
            w.checkForUpdates(false);
            QTRY_VERIFY(w.get<QWidget>("updateBar")->isVisible());
            const auto target = ownAppImage();
            QVERIFY(QFile::rename(image.path, image.path + QStringLiteral(".old")));
            QVERIFY(!replaceProgram(image.path + QStringLiteral(".old"), {}, target));
            QVERIFY(!QFile::exists(image.path));
            QVERIFY(QFile::rename(image.path + QStringLiteral(".old"), image.path));
        }
        // Not with anything but what was announced.
        QVERIFY(!replaceProgram(image.path, QByteArray(32, 'x'), image.path));
        QCOMPARE(image.content(), QByteArray{"even newer"});
        {
            // Where only others may write, the browser has to do.
            QVERIFY(QFile::setPermissions(image.folder.path(), QFile::ReadOwner | QFile::ExeOwner));
            const auto writable = updatesInstallable();
            Window w;
            w.checkForUpdates(false);
            QTRY_VERIFY(w.get<QWidget>("updateBar")->isVisible());
            QCOMPARE(w.get<QPushButton>("updateNow")->text(),
                     writable ? QStringLiteral("Install now") : QStringLiteral("Download"));
            QVERIFY(QFile::setPermissions(image.folder.path(),
                                          QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
            // An administrator may write anywhere.
            QCOMPARE(writable, geteuid() == 0);
        }
        qunsetenv("OPENSPEAK_UPDATE_URL");
        // Programs that another AppImage has started are not in it.
        const QTemporaryDir elsewhere;
        qputenv("APPDIR", QFile::encodeName(elsewhere.path()));
        QVERIFY(!updatesSupported());
#endif
    }

    void serversAskForUpdates() {
        const AsAppImage image;
        FakeWeb web;
        web.publish(QStringLiteral("9.0.0"), QByteArray(1024, 'x'));
        qputenv("OPENSPEAK_UPDATE_URL", web.url(QStringLiteral("/latest")).toUtf8());
        Window w;
        qunsetenv("OPENSPEAK_UPDATE_URL");
        QSettings{}.setValue(QStringLiteral("updates/skipped"), QStringLiteral("9.0.0"));

        // A server that needs a newer client says which; the update comes even if it was skipped.
        auto& connection = w.connection();
        QSignalSpy closed{&connection, &Connection::closed};
        QSignalSpy needed{&connection, &Connection::updateNeeded};
        connection.closeForTest({CloseReason::ProtocolMismatch, {}, {}, "9.0.0"});
        QCOMPARE(closed.size(), 1);
        QVERIFY(closed.first().first().toString().contains(QStringLiteral("needs OpenSpeak 9.0.0 or newer")));
        QCOMPARE(needed.size(), 1);
        QTRY_VERIFY(w.get<QWidget>("updateBar")->isVisible());
        QVERIFY(w.get<QLabel>("updateText")->text().contains(QStringLiteral("9.0.0")));

        // A server older than the client cannot be helped by an update here.
        connection.closeForTest({CloseReason::Refused, "unsupported_version", {}, "0.0.1"});
        QVERIFY(closed.last().first().toString().contains(QStringLiteral("older than your OpenSpeak")));
        QCOMPARE(needed.size(), 1);
    }

    void changedInstallersAreRefused() {
        removeOldInstallers();  // Of other tests.
        FakeWeb web;
        Updates updates{web.url(QStringLiteral("/latest")), QStringLiteral("0.1.0")};
        QSignalSpy available{&updates, &Updates::available};
        QSignalSpy upToDate{&updates, &Updates::upToDate};
        QSignalSpy checkFailed{&updates, &Updates::checkFailed};
        QSignalSpy downloaded{&updates, &Updates::downloaded};
        QSignalSpy downloadFailed{&updates, &Updates::downloadFailed};

        // Nothing published yet: told either way, so that it gets into the log.
        updates.check(false);
        QTRY_COMPARE(checkFailed.size(), 1);
        updates.check(true);
        QTRY_COMPARE(checkFailed.size(), 2);
        web.files[QStringLiteral("/latest")] = {200, "nonsense"};
        updates.check(true);
        QTRY_COMPARE(checkFailed.size(), 3);

        web.publish(QStringLiteral("0.1.0"), "same");
        updates.check(true);
        QTRY_COMPARE(upToDate.size(), 1);

        const QByteArray real(64 * 1024, 'a');
        auto changed = real;
        changed[1000] = 'b';
        web.publish(QStringLiteral("0.2.0"), changed, QCryptographicHash::hash(real, QCryptographicHash::Sha256));
        updates.check(true);
        QTRY_COMPARE(available.size(), 1);
        const auto release = available.first().first().value<Release>();
        updates.download(release);
        QTRY_COMPARE(downloadFailed.size(), 1);
        QCOMPARE(downloaded.size(), 0);
#ifdef Q_OS_WIN
        const QDir folder{QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/OpenSpeak")};
#else
        const QDir folder{QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/updates")};
#endif
        QVERIFY(folder.exists());
        QVERIFY(!folder.exists(installerName(QStringLiteral("0.2.0"))));
        QVERIFY(!folder.exists(installerName(QStringLiteral("0.2.0")) + QStringLiteral(".part")));

        // Bigger than announced stops early.
        web.files[FakeWeb::pathOf(QStringLiteral("0.2.0"))] = {200, real + real};
        updates.download(release);
        QTRY_COMPARE(downloadFailed.size(), 2);

        // A newer one takes the place of one still on its way.
        web.publish(QStringLiteral("0.3.0"), real);
        updates.check(true);
        QTRY_COMPARE(available.size(), 2);
        web.files[FakeWeb::pathOf(QStringLiteral("0.2.0"))] = {200, real};
        updates.download(release);
        QVERIFY(updates.downloading());
        updates.download(available.last().first().value<Release>());
        QTRY_COMPARE(downloaded.size(), 1);
        QTest::qWait(200);
        QCOMPARE(downloaded.size(), 1);
        QCOMPARE(QFileInfo{downloaded.first().first().toString()}.fileName(), installerName(QStringLiteral("0.3.0")));
        QCOMPARE(downloadFailed.size(), 2);

        // What is left from earlier updates goes.
        QFile old{folder.filePath(installerName(QStringLiteral("0.0.9")))};
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.close();
        removeOldInstallers();
        QVERIFY(!old.exists());

        // Only encrypted addresses elsewhere.
        Updates elsewhere{QUrl{QStringLiteral("http://example.org/latest")}, QStringLiteral("0.1.0")};
        QSignalSpy refused{&elsewhere, &Updates::checkFailed};
        elsewhere.check(true);
        QCOMPARE(refused.size(), 1);
    }

    void peopleWhisper() {
        Window a, b, c;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        c.login(port_, QStringLiteral("Carl"));
        for (auto* w : {&a, &b, &c})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        b.connection().join(2);
        QTRY_VERIFY(a.tree().contains(QStringLiteral("Talk: Ben")));
        a.audio().engine().setGate({.mode = TransmitMode::Continuous});
        a.audio().engine().setProcessing({false, false, false});
        // Sound for the microphone. Returns the loudest thing each of the others has heard.
        const auto speak = [&a](std::initializer_list<Window*> listeners, int blocks) {
            QList<bool> heard(static_cast<qsizetype>(listeners.size()), false);
            std::vector<float> block(kSampleRate / 100);
            for (int i = 0; i < blocks; ++i) {
                for (std::size_t s = 0; s < block.size(); ++s)
                    block[s] = s / 50 % 2 == 0 ? 0.3f : -0.3f;
                a.audio().engine().capture(block);
                qsizetype n = 0;
                for (auto* w : listeners) {
                    w->audio().engine().render(block);
                    heard[n] = heard[n] || levelDb(block) > -40;
                    ++n;
                }
                QTest::qWait(10);
            }
            return heard;
        };
        // Sounds about people coming would be heard as well: none from now on, and those waiting
        // are played away.
        for (auto* w : {&b, &c}) {
            auto quiet = w->settings();
            quiet.soundPercent = 0;
            w->sounds().apply(quiet);
            std::vector<float> away(kSampleRate / 100);
            for (int i = 0; i < 100; ++i)
                w->audio().engine().render(away);
        }
        QCOMPARE(speak({&b, &c}, 40), QList<bool>({false, true}));

        auto* bar = a.get<QLabel>("whisperText")->parentWidget();
        auto* button = a.get<QPushButton>("whisper");
        QVERIFY(bar->isHidden());
        const auto toggle = [&a](const QString& item, const char* entry) {
            QMenu menu;
            a.findChild<ServerPage*>()->fillMenu(menu, a.item(item));
            for (auto* action : menu.actions())
                if (action->text() == QCoreApplication::translate("openspeak::app::ServerPage", entry))
                    return action->trigger();
            qFatal("no menu entry %s", entry);
        };
        toggle(QStringLiteral("Ben"), "Whisper to this person");
        QVERIFY(!bar->isHidden());
        QVERIFY(a.get<QLabel>("whisperText")->text().contains(QStringLiteral("Ben")));
        picture(a, QStringLiteral("17-whisper-chosen"));
        QTest::mousePress(button, Qt::LeftButton);
        QVERIFY(a.audio().whisperHeld());
        speak({&b, &c}, 20);  // The channel still hears the end of what was said before.
        QCOMPARE(speak({&b, &c}, 40), QList<bool>({true, false}));
        QVERIFY(b.get<QLabel>("hint")->text().contains(QStringLiteral("Anna")));
        QVERIFY(!c.get<QLabel>("hint")->text().contains(QStringLiteral("Anna")));
        picture(a, QStringLiteral("18-whispering"));
        picture(b, QStringLiteral("19-whispered-to"));

        // Whoever leaves does not make us fall back to the channel.
        b.connection().close();
        QTRY_VERIFY(a.connection().whisperUsers().empty());
        QVERIFY(!bar->isHidden());
        QCOMPARE(speak({&c}, 40), QList<bool>({false}));
        picture(a, QStringLiteral("20-whisper-nobody"));
        QTest::mouseRelease(button, Qt::LeftButton);
        QVERIFY(bar->isHidden() && !a.audio().whisperHeld());
        QCOMPARE(speak({&c}, 60), QList<bool>({true}));

        toggle(QStringLiteral("Talk"), "Whisper to this channel");
        QVERIFY(a.connection().whisperChannels().contains(2));
        a.get<QPushButton>("whisperClear")->click();
        QVERIFY(a.connection().whisperChannels().empty() && bar->isHidden());
    }

    void screensAreHeard() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        for (auto* w : {&a, &b})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        QTRY_VERIFY(b.item(QStringLiteral("Anna")));
        QVERIFY(b.connection().server().screenSound);
        // Heard apart from voices.
        QCOMPARE(b.connection().server().screenSoundSlots, 4);
        // No sounds about people coming in between.
        auto quiet = b.settings();
        quiet.soundPercent = 0;
        b.sounds().apply(quiet);
        std::vector<float> out(kSampleRate / 100);
        const auto drain = [&] {
            for (int i = 0; i < 100; ++i)
                b.audio().engine().render(out);
        };
        drain();

        a.connection().startSharing({}, true);
        QTRY_VERIFY(b.connection().mayWatch(*a.connection().self()));
        const auto anna = a.connection().self()->sessionId;
        b.connection().watch(anna);
        QTRY_VERIFY(a.connection().screenSound().wanted());
        QTRY_VERIFY(b.screenWindow().isVisible());

        // Anna's computer plays a tone, in real time, and Ben listens.
        std::size_t played = 0;
        const auto loudest = [&](int blocks) {
            float result = -120;
            std::vector<float> stereo(2 * kSampleRate / 100);
            for (int i = 0; i < blocks; ++i) {
                for (std::size_t j = 0; j < stereo.size() / 2; ++j, ++played) {
                    const float sample = 0.3f * std::sin(2 * 3.14159265f * 440.0f * static_cast<float>(played) / kSampleRate);
                    stereo[2 * j] = stereo[2 * j + 1] = sample;
                }
                a.connection().screenSound().submit(stereo);
                b.audio().engine().render(out);
                result = std::max(result, levelDb(out));
                QTest::qWait(10);
            }
            return result;
        };
        QVERIFY2(loudest(80) > -30, "Ben does not hear Anna's screen");
        QVERIFY(b.audio().engine().speakers().empty());

        // Off in the window, and so it stays.
        auto* mute = b.screenWindow().findChild<QToolButton*>(QStringLiteral("screenMute"));
        auto* slider = b.screenWindow().findChild<QSlider*>(QStringLiteral("screenVolume"));
        QVERIFY(mute && slider);
        mute->click();
        loudest(20);
        QVERIFY2(loudest(60) < -60, "the screen is still heard");
        const auto& user = b.connection().server().users.at(anna);
        QVERIFY(b.connection().screenMutedOf(user));
        mute->click();
        slider->setValue(50);
        QCOMPARE(b.screenWindow().findChild<QSlider*>(QStringLiteral("screenVolume")), slider);  // Can be moved on.
        QCOMPARE(b.connection().screenVolumeOf(user), 50);
        QVERIFY(!b.connection().screenMutedOf(user));
        slider->setValue(100);
        picture(b.screenWindow(), QStringLiteral("28-screen-sound"));

        // Nothing once sharing has ended.
        a.connection().stopSharing();
        QTRY_VERIFY(!a.connection().screenSound().wanted());
    }

    void peopleShareScreens() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        for (auto* w : {&a, &b})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        QTRY_VERIFY(b.item(QStringLiteral("Anna")) && a.item(QStringLiteral("Ben")));
        auto* bar = a.get<QLabel>("shareText")->parentWidget();
        auto* share = a.get<QPushButton>("share");
        QVERIFY(bar->isHidden() && share->isEnabled() && !share->isHidden());

        QImage desk{1280, 720, QImage::Format_RGB32};
        const auto paint = [&desk](const QColor& background) {
            desk.fill(background);
            QPainter painter{&desk};
            painter.setPen(Qt::black);
            auto font = painter.font();
            font.setPixelSize(40);
            painter.setFont(font);
            for (int y = 260; y < 700; y += 60)
                painter.drawText(60, y, QStringLiteral("The quick brown fox jumps over the lazy dog"));
        };
        const auto present = [&] {
            a.connection().screen().submit(desk.constBits(), static_cast<std::size_t>(desk.bytesPerLine()),
                                           desk.width(), desk.height());
        };
        // Colors suffer a little on the way.
        const auto sees = [&](const QColor& background) {
            present();
            const auto& picture = b.screenWindow().picture();
            if (picture.size() != desk.size())
                return false;
            const auto color = picture.pixelColor(20, 20);
            return qAbs(color.red() - background.red()) < 12 && qAbs(color.green() - background.green()) < 12 &&
                   qAbs(color.blue() - background.blue()) < 12;
        };
        // What both knew and when, and how far the pictures came, if they did not arrive.
        QElapsedTimer since;
        since.start();
        QStringList history;
        const auto follow = [&](const char* who, Window& w) {
            const auto note = [&, who, id = a.connection().self()->sessionId] {
                const auto& users = w.connection().server().users;
                const auto anna = users.find(id);
                const auto now = QStringLiteral("%1: %2, watching %3").arg(QString::fromLatin1(who),
                    anna != users.end() && anna->second.sharing ? QStringLiteral("shared") : QStringLiteral("not shared"))
                    .arg(w.connection().watching().size());
                if (history.isEmpty() || !history.last().endsWith(now))
                    history.append(QStringLiteral("%1 ms %2").arg(since.elapsed()).arg(now));
            };
            connect(&w.connection(), &Connection::serverChanged, &w, note);
            connect(&w.connection(), &Connection::watchingChanged, &w, note);
        };
        follow("Anna", a);
        follow("Ben", b);
        const auto progress = [&] {
            const auto sent = a.connection().screen().stats(), seen = b.connection().screen().stats();
            const auto picture = b.screenWindow().picture();
            return QStringLiteral("shared %1, wanted %2, %3 sent (%4 bytes, %5 kbit/s); watched %6, window %7, "
                                  "%8 bytes received, %9 pictures, %10 requests; shows %11 × %12 %13; now %14 ms; ")
                .arg(a.connection().sharing()).arg(a.connection().screen().wanted())
                .arg(sent.framesSent).arg(sent.bytesSent).arg(sent.targetKbps)
                .arg(b.connection().watching().size()).arg(b.screenWindow().isVisible())
                .arg(seen.bytesReceived).arg(seen.framesSeen).arg(seen.requests)
                .arg(picture.width()).arg(picture.height())
                .arg(picture.isNull() ? QString{} : picture.pixelColor(20, 20).name())
                .arg(since.elapsed()) + history.join(QStringLiteral("; "));
        };
        const auto watch = [&b] {
            QMenu menu;
            b.findChild<ServerPage*>()->fillMenu(menu, b.item(QStringLiteral("Anna")));
            menu.actions().first()->trigger();
        };
        a.connection().startSharing({});
        QVERIFY(!bar->isHidden());
        QTRY_VERIFY(offersScreen(b.item(QStringLiteral("Anna"))));
        QVERIFY(!offersScreen(a.item(QStringLiteral("Ben"))));
        QVERIFY(chatText(b.get<QTextBrowser>("log")).contains(QStringLiteral("Anna")));
        picture(b, QStringLiteral("21-screen-offered"));
        auto* tree = b.get<QTreeWidget>("tree");
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, {},
                          {tree->header()->sectionViewportPosition(1) + tree->header()->sectionSize(1) / 2,
                           tree->visualItemRect(b.item(QStringLiteral("Anna"))).center().y()});
        QVERIFY(!b.connection().watching().empty() && b.screenWindow().isVisible());
        picture(b.screenWindow(), QStringLiteral("22-screen-waiting"));
        // Whoever watches is there, even without touching anything.
        QVERIFY(b.looksOn() && !a.looksOn());
        paint({200, 220, 250});
        QTRY_VERIFY2(sees({200, 220, 250}), qPrintable(progress()));
        QTRY_VERIFY(a.get<QLabel>("shareText")->text().contains(QStringLiteral("Ben")));
        // Whoever shares sees what: a screen, or a window by its title.
        auto* page = a.findChild<ServerPage*>();
        page->setSharedSource(QStringLiteral("Screen 2 (1920 × 1080)"), false);
        QVERIFY(a.get<QLabel>("shareText")->text().contains(QStringLiteral("Screen 2 (1920 × 1080)")));
        page->setSharedSource(QStringLiteral("Game ") + QString(80, u'x'), true);
        const auto told = a.get<QLabel>("shareText")->text();
        QVERIFY(told.contains(QStringLiteral("window “Game ")) && told.contains(QStringLiteral("…")) && told.contains(QStringLiteral("Ben")));
        QTest::qWait(1200);
        // Both see how the pictures are encoded: here on the processor, as the computers
        // running tests have no graphics card to encode with.
        const auto vp9 = QCoreApplication::translate("openspeak::app::ServerPage", "VP9 (processor)");
        QTRY_COMPARE(a.get<QLabel>("shareCodec")->text(), vp9);
        auto* codec = b.screenWindow().findChild<QLabel*>(QStringLiteral("screenCodec"));
        QVERIFY(codec);
        // Next to it, how large the pictures are and how many come each second.
        auto* info = b.screenWindow().findChild<QLabel*>(QStringLiteral("screenInfo"));
        QVERIFY(info);
        QTRY_VERIFY_WITH_TIMEOUT((present(), info->text().startsWith(QStringLiteral("1280 × 720 · ")) &&
                                             !info->text().endsWith(QStringLiteral(" 0 FPS"))),
                                 5000);
        QCOMPARE(codec->text(), QCoreApplication::translate("openspeak::app::MainWindow", "VP9 (processor)"));
        picture(a, QStringLiteral("23-sharing"));
        picture(b.screenWindow(), QStringLiteral("24-screen"));
        // Something else in another size, and Ben sees it without doing anything.
        QSignalSpy wanted{page, &ServerPage::shareRequested};
        disconnect(page, &ServerPage::shareRequested, &a, nullptr);  // It would open a window.
        a.get<QPushButton>("shareChange")->click();
        QCOMPARE(wanted.count(), 1);
        QSignalSpy ended{&b.connection(), &Connection::watchingChanged};
        a.connection().changeSharing({.fps = 30}, true);
        QVERIFY(a.connection().sharing());
        const auto before = desk;
        desk = desk.copy(0, 0, 640, 400);
        paint({240, 200, 90});
        QTRY_VERIFY2(sees({240, 200, 90}), qPrintable(progress()));
        QTRY_VERIFY(a.connection().screenSound().wanted());
        a.connection().changeSharing({}, false);
        QVERIFY(!a.connection().screenSound().wanted());
        desk = before;
        paint({200, 220, 250});
        QTRY_VERIFY2(sees({200, 220, 250}), qPrintable(progress()));
        QCOMPARE(ended.count(), 0);
        QVERIFY(!b.connection().watching().empty());
        QVERIFY(a.get<QLabel>("shareText")->text().contains(QStringLiteral("Ben")));
        QTest::keyClick(&b.screenWindow(), Qt::Key_F11);
        QVERIFY(b.screenWindow().isFullScreen());
        QTest::keyClick(&b.screenWindow(), Qt::Key_Escape);
        QVERIFY(!b.screenWindow().isFullScreen());

        // Closing the window ends it for the watcher.
        b.screenWindow().close();
        QVERIFY(b.connection().watching().empty());
        QVERIFY(!b.looksOn());
        QTRY_VERIFY(a.connection().watchers().empty() && !a.connection().screen().wanted());

        // Sharing something else right away, which must not be taken for the end.
        history.append(QStringLiteral("%1 ms stopped and started").arg(since.elapsed()));
        a.connection().stopSharing();
        QVERIFY(bar->isHidden());
        a.connection().startSharing({});
        QTest::qWait(300);
        QVERIFY(a.connection().sharing() && a.connection().self()->sharing);
        QTRY_COMPARE(b.menu(QStringLiteral("Anna")).first(),
                     QCoreApplication::translate("openspeak::app::ServerPage", "Watch screen"));
        history.append(QStringLiteral("%1 ms chosen").arg(since.elapsed()));
        watch();
        QVERIFY(b.screenWindow().picture().isNull());
        paint({250, 210, 190});
        QTRY_VERIFY2(sees({250, 210, 190}), qPrintable(progress()));

        // It ends for both when the sharer leaves the channel.
        a.connection().join(2);
        QTRY_VERIFY(!a.connection().sharing() && bar->isHidden());
        QTRY_VERIFY(b.connection().watching().empty() && !b.screenWindow().isVisible());
        QTRY_VERIFY(!offersScreen(b.item(QStringLiteral("Anna"))));

        // And when the connection does.
        b.connection().join(2);
        a.connection().startSharing({});
        QTRY_VERIFY(b.connection().mayWatch(*a.connection().self()));
        watch();
        QTRY_VERIFY2(sees({250, 210, 190}), qPrintable(progress()));
        a.connection().close();
        QTRY_VERIFY(!b.screenWindow().isVisible());
        QVERIFY(!a.connection().sharing());
    }

    void severalScreensAreWatched() {
        Window a, b, c;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        c.login(port_, QStringLiteral("Carla"));
        for (auto* w : {&a, &b, &c})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        QTRY_VERIFY(c.item(QStringLiteral("Anna")) && c.item(QStringLiteral("Ben")));
        QVERIFY(c.connection().maxWatched() >= 2);
        if (!c.settings().screensTogether)
            c.screenWindow().togetherRequested(true);

        // Each paints its own color, which tells them apart at the other end.
        const auto submit = [](Window& w, const QColor& color) {
            QImage desk{640, 360, QImage::Format_RGB32};
            desk.fill(color);
            w.connection().screen().submit(desk.constBits(), static_cast<std::size_t>(desk.bytesPerLine()),
                                           desk.width(), desk.height());
        };
        const auto looksLike = [](const QImage& picture, const QColor& color) {
            if (picture.isNull())
                return false;
            const auto seen = picture.pixelColor(10, 10);
            return qAbs(seen.red() - color.red()) < 12 && qAbs(seen.green() - color.green()) < 12 &&
                   qAbs(seen.blue() - color.blue()) < 12;
        };
        const QColor red{220, 60, 60}, blue{60, 90, 220};
        a.connection().startSharing({});
        b.connection().startSharing({});
        QTRY_VERIFY(c.connection().mayWatch(*a.connection().self()) && c.connection().mayWatch(*b.connection().self()));
        const auto anna = a.connection().self()->sessionId, ben = b.connection().self()->sessionId;
        c.connection().watch(anna);
        c.connection().watch(ben);
        QCOMPARE(c.connection().watching().size(), 2u);
        const auto both = [&] {
            submit(a, red);
            submit(b, blue);
            return true;
        };

        // Side by side in one window.
        QVERIFY(c.screenWindow().isVisible());
        QCOMPARE(c.screenWindow().screens().size(), 2u);
        QTRY_VERIFY_WITH_TIMEOUT(both() && looksLike(c.screenWindow().picture(anna), red) &&
                                     looksLike(c.screenWindow().picture(ben), blue),
                                 15000);
        const auto tiles = c.screenWindow().tiles();
        QVERIFY(!tiles[0].intersects(tiles[1]));
        // The sound of both can be set, below the pictures, also when the window was open already.
        const auto mutes = c.screenWindow().findChildren<QToolButton*>(QStringLiteral("screenMute"));
        QCOMPARE(mutes.size(), 2);
        auto* bar = c.screenWindow().findChild<QWidget*>(QStringLiteral("volumeBar"));
        for (auto* mute : mutes) {
            QVERIFY(mute->isVisible());
            QVERIFY(bar->height() >= mute->height());
        }
        QVERIFY(tiles[0].bottom() < bar->y());
        QTRY_VERIFY(a.connection().watchers().contains(c.connection().self()->sessionId) &&
                    b.connection().watchers().contains(c.connection().self()->sessionId));
        picture(c.screenWindow(), QStringLiteral("27-two-screens"));

        // A click shows one large, the other small below it; a click on the small one swaps.
        auto& window = c.screenWindow();
        const auto index = [&](std::uint32_t sharer) {
            return std::ranges::find(window.screens(), sharer, &ScreenWindow::Screen::sharer) - window.screens().begin();
        };
        QTest::mouseClick(&window, Qt::LeftButton, {}, tiles[static_cast<std::size_t>(index(ben))].center());
        QCOMPARE(window.large(), std::optional{ben});
        auto spotlight = window.tiles();
        const auto& big = spotlight[static_cast<std::size_t>(index(ben))];
        const auto& small = spotlight[static_cast<std::size_t>(index(anna))];
        QVERIFY(big.width() * big.height() > 8 * small.width() * small.height());
        QVERIFY(small.top() > big.bottom());
        QVERIFY(qAbs(small.center().x() - window.width() / 2) <= 2);
        QTest::mouseClick(&window, Qt::LeftButton, {}, small.center());
        QCOMPARE(window.large(), std::optional{anna});
        // Clicking the large one changes nothing; Escape shows all the same size again.
        QTest::mouseClick(&window, Qt::LeftButton, {}, window.tiles()[static_cast<std::size_t>(index(anna))].center());
        QCOMPARE(window.large(), std::optional{anna});
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!window.large());
        // So does the button on the large one, which shows while the mouse moves and goes away after.
        auto* back = window.findChild<QToolButton*>("showAll");
        QVERIFY(back && back->isHidden());
        QTest::mouseClick(&window, Qt::LeftButton, {}, tiles[static_cast<std::size_t>(index(ben))].center());
        QVERIFY(back->isVisible());
        picture(window, QStringLiteral("28-one-large"));
        QTRY_VERIFY_WITH_TIMEOUT(back->isHidden(), 5000);
        const QPointF middle = window.rect().center();
        QMouseEvent moved{QEvent::MouseMove, middle, window.mapToGlobal(middle), Qt::NoButton, {}, {}};
        QApplication::sendEvent(&window, &moved);
        QVERIFY(back->isVisible());
        back->click();
        QVERIFY(!window.large());
        QVERIFY(back->isHidden());

        // Each in a window of its own, and closing one ends only that.
        c.screenWindow().togetherRequested(false);
        QTRY_COMPARE(c.screenWindows().size(), 2u);
        for (auto* window : c.screenWindows())
            QCOMPARE(window->screens().size(), 1u);
        QTRY_VERIFY_WITH_TIMEOUT(both() && looksLike(c.screenWindows()[1]->picture(), c.screenWindows()[1]->shows(anna) ? red : blue),
                                 15000);
        auto* annas = c.screenWindows()[0]->shows(anna) ? c.screenWindows()[0] : c.screenWindows()[1];
        annas->close();
        QVERIFY(c.connection().watching() == std::vector<std::uint32_t>{ben});
        QTRY_VERIFY(a.connection().watchers().empty());
        QVERIFY(!b.connection().watchers().empty());
        QCOMPARE(c.screenWindows().size(), 1u);
        c.screenWindow().togetherRequested(true);
        QTRY_VERIFY(c.screenWindow().shows(ben));
        QCOMPARE(c.screenWindows().size(), 1u);

        // The symbol in the list turns a screen off again.
        auto* tree = c.get<QTreeWidget>("tree");
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, {},
                          {tree->header()->sectionViewportPosition(1) + tree->header()->sectionSize(1) / 2,
                           tree->visualItemRect(c.item(QStringLiteral("Ben"))).center().y()});
        QVERIFY(c.connection().watching().empty());
        QTRY_VERIFY(!c.screenWindow().isVisible());
    }

    void webcamPictureTurns() {
        qputenv("OPENSPEAK_TEST_CAMERA", "1");
        struct Reset {
            ~Reset() { qunsetenv("OPENSPEAK_TEST_CAMERA"); }
        } reset;
        Window a;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        a.turnCamera(-a.settings().cameraDegrees / 90);
        a.mirrorCamera(false);
        a.get<QPushButton>("camera")->click();
        QVERIFY(a.cameraCapture().running());

        // The test picture has a red corner at the top left; where it ends up tells the way round.
        QImage last;
        connect(&a.cameraCapture(), &CameraCapture::preview, &a, [&](const QImage& picture) { last = picture; });
        const auto red = [&](bool right, bool bottom) {
            if (last.isNull())
                return false;
            const auto colour = last.pixelColor(right ? last.width() - 5 : 4, bottom ? last.height() - 5 : 4);
            return colour.red() > 200 && colour.green() < 60 && colour.blue() < 60;
        };
        const auto shows = [&](bool right, bool bottom, bool upright) {
            return red(right, bottom) && (last.width() > last.height()) == upright;
        };
        QTRY_VERIFY(shows(false, false, true));

        // The own picture in the window of the cameras looks as the others see it, not like a mirror.
        a.showCameras();
        auto* meeting = a.meetingWindow();
        QVERIFY(meeting);
        const auto drawnRed = [&](bool right) {
            const auto tiles = meeting->tiles();
            if (tiles.size() != 1 || last.isNull())
                return false;
            const auto size = last.size().scaled(tiles[0].size(), Qt::KeepAspectRatio);
            const QRect target{tiles[0].topLeft() + QPoint{(tiles[0].width() - size.width()) / 2,
                                                           (tiles[0].height() - size.height()) / 2},
                               size};
            const auto shot = meeting->grab().toImage();
            const auto ratio = shot.devicePixelRatio();
            const QPoint at = right ? target.topRight() + QPoint{-8, 8} : target.topLeft() + QPoint{8, 8};
            const auto colour = shot.pixelColor(QPoint{qRound(at.x() * ratio), qRound(at.y() * ratio)});
            return colour.red() > 200 && colour.green() < 60 && colour.blue() < 60;
        };
        QTRY_VERIFY(drawnRed(false) && !drawnRed(true));
        a.mirrorCamera(true);
        QTRY_VERIFY(drawnRed(true) && !drawnRed(false));
        a.mirrorCamera(false);
        QTRY_VERIFY(drawnRed(false));
        meeting->close();

        a.turnCamera(1);
        last = {};
        QTRY_VERIFY(shows(true, false, false));
        a.mirrorCamera(true);
        last = {};
        QTRY_VERIFY(shows(false, false, false));
        a.turnCamera(1);
        last = {};
        QTRY_VERIFY(shows(false, true, true));
        a.mirrorCamera(false);
        last = {};
        QTRY_VERIFY(shows(true, true, true));
        // Three to the left from upside down is one to the left.
        a.turnCamera(-3);
        last = {};
        QTRY_VERIFY(shows(false, true, false));
        QCOMPARE(a.settings().cameraDegrees, 270);
        a.turnCamera(1);
        QCOMPARE(a.settings().cameraDegrees, 0);
        last = {};
        QTRY_VERIFY(shows(false, false, true));
        a.get<QPushButton>("camera")->click();
    }

    void webcamsAreSeen() {
        qputenv("OPENSPEAK_TEST_CAMERA", "1");
        struct Reset {
            ~Reset() { qunsetenv("OPENSPEAK_TEST_CAMERA"); }
        } reset;
        Window a, b, c;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        c.login(port_, QStringLiteral("Carla"));
        for (auto* w : {&a, &b, &c})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        QTRY_VERIFY(c.item(QStringLiteral("Anna")) && c.item(QStringLiteral("Ben")));
        QVERIFY(c.connection().camerasSupported());
        if (!c.settings().screensTogether)
            c.screenWindow().togetherRequested(true);
        const auto anna = a.connection().self()->sessionId, ben = b.connection().self()->sessionId;
        const auto carla = c.connection().self()->sessionId;

        // The button turns the camera on; others see it in the list, but nothing opens by itself.
        auto* button = a.get<QPushButton>("camera");
        QVERIFY(button->isVisible() && button->isEnabled());
        button->click();
        QVERIFY(a.connection().cameraOn());
        QVERIFY(a.cameraCapture().running());
        QTRY_VERIFY(!c.item(QStringLiteral("Anna"))->icon(2).isNull());
        QVERIFY(c.item(QStringLiteral("Ben"))->icon(2).isNull());
        QVERIFY(!c.meetingWindow());

        // A click on the camera in the list shows the cameras of the channel.
        auto* tree = c.get<QTreeWidget>("tree");
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, {},
                          {tree->header()->sectionViewportPosition(2) + tree->header()->sectionSize(2) / 2,
                           tree->visualItemRect(c.item(QStringLiteral("Anna"))).center().y()});
        auto* meeting = c.meetingWindow();
        QVERIFY(meeting && meeting->isVisible());
        // It does not keep the program, and with it the microphone, on after the main window.
        QVERIFY(!meeting->testAttribute(Qt::WA_QuitOnClose));
        QTRY_VERIFY(meeting->shown() == std::vector<std::uint32_t>{anna});
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().cameraWatchers().contains(carla), 10000);
        // The test picture has a red corner, so it arrives the right way round.
        const auto red = [](const QImage& p) {
            if (p.isNull())
                return false;
            const auto seen = p.pixelColor(p.width() / 30, p.height() / 20);
            return seen.red() > 200 && seen.green() < 60 && seen.blue() < 60;
        };
        QTRY_VERIFY_WITH_TIMEOUT(red(meeting->picture(anna)), 15000);

        // Whoever spoke last is large, unless somebody was clicked.
        b.get<QPushButton>("camera")->click();
        QTRY_COMPARE(meeting->shown().size(), 2u);
        meeting->setSpeaking({ben});
        QCOMPARE(meeting->large(), std::optional{ben});
        // Not back and forth with every word: only after a break.
        meeting->setSpeaking({anna});
        QCOMPARE(meeting->large(), std::optional{ben});
        QTRY_VERIFY((meeting->setSpeaking({anna}), meeting->large() == std::optional{anna}));
        // A double click fills the screen, and keeps nobody large.
        const auto middle = meeting->tiles()[0].center();
        QTest::mouseClick(meeting, Qt::LeftButton, {}, middle);
        QCOMPARE(meeting->pinned(), std::optional{anna});
        QTest::mouseDClick(meeting, Qt::LeftButton, {}, middle);
        QVERIFY(meeting->isFullScreen());
        meeting->showNormal();
        QTest::mouseClick(meeting, Qt::LeftButton, {}, meeting->tiles()[0].center());
        QVERIFY(!meeting->pinned() || meeting->pinned() == std::optional{anna});
        QTest::keyClick(meeting, Qt::Key_Escape);
        QVERIFY(!meeting->pinned());
        auto tiles = meeting->tiles();
        QCOMPARE(tiles.size(), 2u);
        QVERIFY(tiles[1].top() > tiles[0].bottom());
        QVERIFY(qAbs(tiles[1].center().x() - meeting->width() / 2) <= 2);
        QTest::mouseClick(meeting, Qt::LeftButton, {}, tiles[1].center());
        QCOMPARE(meeting->large(), std::optional{ben});
        meeting->setSpeaking({anna});
        QCOMPARE(meeting->large(), std::optional{ben});
        QTRY_VERIFY_WITH_TIMEOUT(red(meeting->picture(ben)) && red(meeting->picture(anna)), 15000);
        picture(*meeting, QStringLiteral("30-meeting"));
        // Who does not fit is not received at all.
        const auto size = meeting->size();
        meeting->setMinimumSize(0, 0);
        meeting->resize(100, 300);
        QCOMPARE(meeting->smallRoom(), 0);
        QVERIFY(meeting->shown() == std::vector<std::uint32_t>{ben});
        QTRY_VERIFY(c.connection().cameras() == std::vector<std::uint32_t>{ben});
        QTRY_VERIFY(!a.connection().cameraWatchers().contains(carla));
        meeting->resize(size);
        QTRY_VERIFY(c.connection().cameras().size() == 2);
        QTest::keyClick(meeting, Qt::Key_Escape);
        QVERIFY(!meeting->pinned());

        // Over a shared screen in a corner, as chosen, also without the window of the cameras.
        meeting->close();
        QTRY_VERIFY(c.connection().cameras().empty());
        // Also not when somebody else turns theirs on meanwhile.
        b.get<QPushButton>("camera")->click();
        b.get<QPushButton>("camera")->click();
        QTRY_VERIFY(b.connection().cameraOn());
        QTest::qWait(300);
        QVERIFY(c.connection().cameras().empty());
        a.connection().startSharing({});
        QTRY_VERIFY(c.connection().mayWatch(*a.connection().self()));
        c.connection().watch(anna);
        QImage desk{640, 360, QImage::Format_RGB32};
        desk.fill(QColor{60, 90, 220});
        const auto submit = [&] {
            a.connection().screen().submit(desk.constBits(), static_cast<std::size_t>(desk.bytesPerLine()),
                                           desk.width(), desk.height());
            return true;
        };
        auto& window = c.screenWindow();
        QTRY_VERIFY_WITH_TIMEOUT(submit() && !window.picture(anna).isNull() && window.showsCamera(anna), 15000);
        QVERIFY(c.connection().cameras() == std::vector<std::uint32_t>{anna});
        auto corner = window.cameraRect(anna);
        QVERIFY(!corner.isEmpty());
        QVERIFY(corner.left() > window.width() / 2 && corner.top() > window.tiles()[0].center().y());
        Q_EMIT window.pipRequested(Settings::Corner::TopLeft, true, false);
        const auto moved = window.cameraRect(anna);
        QVERIFY(moved.right() < window.width() / 2 && moved.bottom() < window.tiles()[0].center().y());
        QVERIFY(moved.width() > corner.width());
        QCOMPARE(c.settings().pipCorner, Settings::Corner::TopLeft);
        picture(window, QStringLiteral("31-camera-over-screen"));
        Q_EMIT window.pipRequested(Settings::Corner::TopLeft, true, true);
        QVERIFY(window.cameraRect(anna).isEmpty());
        QTRY_VERIFY(c.connection().cameras().empty());
        Q_EMIT window.pipRequested(Settings::Corner::BottomRight, false, false);
        QTRY_VERIFY(c.connection().cameras() == std::vector<std::uint32_t>{anna});

        // Turned off, it is gone for everybody.
        a.get<QPushButton>("camera")->click();
        QVERIFY(!a.connection().cameraOn());
        QVERIFY(!a.cameraCapture().running());
        QTRY_VERIFY(c.item(QStringLiteral("Anna"))->icon(2).isNull());
        QTRY_VERIFY(c.connection().cameras().empty());
        QTRY_VERIFY(!window.showsCamera(anna));
        a.connection().stopSharing();
    }

    void picturesAreDrawnByTheGraphicsCard() {
        // Areas of one colour, and text-like stripes one pixel wide.
        constexpr int kWidth = 320, kHeight = 180;
        QImage original{kWidth, kHeight, QImage::Format_RGB32};
        original.fill(QColor{30, 120, 200});
        QPainter{&original}.fillRect(0, 0, kWidth / 2, kHeight / 2, QColor{230, 60, 40});
        for (int x = 0; x < kWidth / 2; x += 2)
            for (int y = kHeight / 2; y < kHeight; ++y)
                original.setPixel(x, y, qRgb(250, 250, 250));
        const auto picture = std::make_shared<Picture>(fromBgra(original.constBits(),
                                                                static_cast<std::size_t>(original.bytesPerLine()),
                                                                kWidth, kHeight, 4096, 4096));
        // Shown, as in the program: hidden, every picture would need a graphics interface of its own.
        VideoView view;
        view.setWindowFlag(Qt::FramelessWindowHint);
        const auto ratio = view.devicePixelRatioF();
        view.resize(QSize{kWidth, kHeight} / ratio);
        view.show();
        if (!QTest::qWaitForWindowExposed(&view))
            QSKIP("no desktop to draw on");
        const auto drawnAt = [&](QRect target) {
            view.setTiles({{target, picture}});
            return view.grabFramebuffer().convertToFormat(QImage::Format_RGB32);
        };
        const auto same = drawnAt(QRect{0, 0, kWidth, kHeight});
        if (same.isNull())
            QSKIP("no graphics interface for drawing here");
        QCOMPARE(same.size(), QSize(kWidth, kHeight));
        // Pixel for pixel as the processor converts it, apart from rounding.
        const auto& expected = picture->image();
        const auto difference = [](QRgb a, QRgb b) {
            return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
        };
        int largest = 0;
        for (int y = 0; y < kHeight; ++y)
            for (int x = 0; x < kWidth; ++x)
                // Colours are smoothed between neighbours here and repeated there; only brightness
                // is compared at the edges between colours.
                if ((x < kWidth / 2 - 2 || x > kWidth / 2 + 1) && (y < kHeight / 2 - 2 || y > kHeight / 2 + 1))
                    largest = std::max(largest, difference(same.pixel(x, y), expected.pixel(x, y)));
        QVERIFY2(largest <= 3, qPrintable(QString::number(largest)));
        // At half the size, the stripes become an even grey instead of disappearing or flickering.
        const auto half = drawnAt(QRect{0, 0, kWidth / 2, kHeight / 2});
        const auto grey = half.pixel(kWidth / 8, kHeight * 3 / 8);
        QVERIFY2(qGreen(grey) > 110 && qGreen(grey) < 200, qPrintable(QString::number(qGreen(grey))));
        QVERIFY(difference(half.pixel(kWidth / 8, kHeight / 8), qRgb(230, 60, 40)) <= 4);
        // Twice the size fills twice the room, and the rest stays black.
        view.resize(QSize{kWidth * 2, kHeight * 2} / ratio);
        const auto twice = drawnAt(QRect{0, 0, kWidth * 2, kHeight * 2});
        QVERIFY(difference(twice.pixel(kWidth / 2, kHeight / 2), qRgb(230, 60, 40)) <= 4);
        QVERIFY(difference(twice.pixel(kWidth * 3 / 2, kHeight / 2), qRgb(30, 120, 200)) <= 4);
        const auto boxed = drawnAt(QRect{kWidth / 2, kHeight / 2, kWidth, kHeight});
        QCOMPARE(boxed.pixel(4, 4), qRgb(0, 0, 0));
        QVERIFY(difference(boxed.pixel(kWidth / 2 + 20, kHeight / 2 + 20), qRgb(230, 60, 40)) <= 4);
    }

#ifdef Q_OS_WIN
    void picturesOnTheCardAreDrawnFromThere() {
        constexpr int kWidth = 320, kHeight = 180;
        QImage original{kWidth, kHeight, QImage::Format_RGB32};
        original.fill(QColor{30, 120, 200});
        QPainter{&original}.fillRect(0, 0, kWidth / 2, kHeight / 2, QColor{230, 60, 40});
        Microsoft::WRL::ComPtr<ID3D11Device> card;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &card, nullptr, nullptr)))
            QSKIP("no graphics card");
        Microsoft::WRL::ComPtr<ID3D11Multithread> protection;
        QVERIFY(SUCCEEDED(card.As(&protection)));
        protection->SetMultithreadProtected(TRUE);
        D3D11_TEXTURE2D_DESC wanted{};
        wanted.Width = kWidth;
        wanted.Height = kHeight;
        wanted.MipLevels = wanted.ArraySize = wanted.SampleDesc.Count = 1;
        wanted.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        wanted.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{original.constBits(), static_cast<UINT>(original.bytesPerLine()), 0};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        QVERIFY(SUCCEEDED(card->CreateTexture2D(&wanted, &data, &texture)));
        std::shared_ptr<const GpuFrame> converted;
        std::unique_ptr<SharedFramePool> pool;
        try {
            converted = GpuConverter{card.Get()}.convert(texture.Get(), 4096, 4096);
            pool = std::make_unique<SharedFramePool>(card.Get());
        } catch (const std::exception& e) {
            QSKIP(e.what());
        }
        QVERIFY(converted);
        const auto shared = pool->copy(dynamic_cast<const D3dFrame&>(*converted).texture(), 0, kWidth, kHeight);
        QVERIFY(shared);
        const auto onCard = std::make_shared<Picture>(shared);
        QCOMPARE(onCard->size(), QSize(kWidth, kHeight));

        VideoView view;
        view.setWindowFlag(Qt::FramelessWindowHint);
        view.resize(QSize{kWidth, kHeight} / view.devicePixelRatioF());
        view.show();
        if (!QTest::qWaitForWindowExposed(&view))
            QSKIP("no desktop to draw on");
        view.setTiles({{QRect{0, 0, kWidth, kHeight}, onCard}});
        const auto drawn = view.grabFramebuffer().convertToFormat(QImage::Format_RGB32);
        if (drawn.isNull())
            QSKIP("no graphics interface for drawing here");
        QCOMPARE(view.copiedOnCard(), 1);
        // As if it had been uploaded: read from the card, which is what the program does when
        // copying there does not work.
        const auto& expected = onCard->image();
        QVERIFY(!expected.isNull());
        int largest = 0;
        for (int y = 0; y < kHeight; ++y)
            for (int x = 0; x < kWidth; ++x)
                if ((x < kWidth / 2 - 2 || x > kWidth / 2 + 1) && (y < kHeight / 2 - 2 || y > kHeight / 2 + 1)) {
                    const auto a = drawn.pixel(x, y), b = expected.pixel(x, y);
                    largest = std::max({largest, std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
                                        std::abs(qBlue(a) - qBlue(b))});
                }
        QVERIFY2(largest <= 3, qPrintable(QString::number(largest)));
        // The next picture in the same texture of the pool is copied again.
        view.setTiles({{QRect{0, 0, kWidth, kHeight}, std::make_shared<Picture>(shared)}});
        view.grabFramebuffer();
        QCOMPARE(view.copiedOnCard(), 2);
    }
#endif

    void screenWindowDrawsWithTheGraphicsCard() {
        ScreenWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen, false);
        const auto colored = [](QColor color) {
            QImage image{640, 360, QImage::Format_RGB32};
            image.fill(color);
            return std::make_shared<Picture>(fromBgra(image.constBits(), static_cast<std::size_t>(image.bytesPerLine()),
                                                      image.width(), image.height(), 4096, 4096));
        };
        window.setScreens({{1, QStringLiteral("Anna")}, {2, QStringLiteral("Ben")}}, true);
        if (!QTest::qWaitForWindowExposed(&window))
            QSKIP("no desktop to draw on");
        window.setPicture(1, colored(QColor{230, 60, 40}));
        window.setPicture(2, colored(QColor{30, 120, 200}));
#ifndef Q_OS_WIN
        if (!window.drawsWithGpu())
            QSKIP("no graphics interface for drawing here");
#endif
        QVERIFY(window.drawsWithGpu());
        const auto alike = [](QRgb a, QColor b) {
            return std::abs(qRed(a) - b.red()) <= 6 && std::abs(qGreen(a) - b.green()) <= 6 &&
                   std::abs(qBlue(a) - b.blue()) <= 6;
        };
        const auto seen = [&] { return window.grab().toImage().convertToFormat(QImage::Format_RGB32); };
        const auto tiles = window.tiles();
        const auto middleOf = [&](std::size_t i, const QImage& image) {
            return image.pixel((QPointF{tiles[i].center()} * image.devicePixelRatio()).toPoint());
        };
        // The pictures from the graphics card, and the names on top of them.
        QTRY_VERIFY(alike(middleOf(0, seen()), QColor{230, 60, 40}) && alike(middleOf(1, seen()), QColor{30, 120, 200}));
        const auto label = (QPointF{tiles[0].topLeft() + QPoint{10, 10}} * seen().devicePixelRatio()).toPoint();
        QVERIFY(!alike(seen().pixel(label), QColor{230, 60, 40}));
        // With the processor, the same.
        window.setGpu(false);
        QVERIFY(!window.drawsWithGpu());
        QTRY_VERIFY(alike(middleOf(0, seen()), QColor{230, 60, 40}) && alike(middleOf(1, seen()), QColor{30, 120, 200}));
        window.setGpu(true);
        QVERIFY(window.drawsWithGpu());
        window.setPicture(1, colored(QColor{40, 200, 90}));
        QTRY_VERIFY(alike(middleOf(0, seen()), QColor{40, 200, 90}));
        window.setScreens({}, true);
    }

    void shareWindow() {
        QList<ScreenCapture::Source> sources;
        for (const char* name : {"Screen 1 (2560 × 1440)", "Screen 2 (1920 × 1080)", "Roadmap – Editor", "<b>Mail"})
            sources.append({QString::fromUtf8(name), sources.size() < 2 ? QGuiApplication::primaryScreen() : nullptr, {}});
        ShareDialog dialog{sources, 12000};
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        dialog.findChild<QListWidget*>()->setCurrentRow(2);
        QCOMPARE(dialog.quality().fps, 15);
        // Small text stays readable only in its own size.
        QCOMPARE(dialog.quality().maxWidth, 3840);
        QCOMPARE(dialog.quality().maxHeight, 2160);
        // As much as the server allows, and no more.
        auto* bitrate = dialog.findChild<QDoubleSpinBox*>("bitrate");
        QCOMPARE(bitrate->value(), 12.0);
        QCOMPARE(bitrate->maximum(), 12.0);
        QCOMPARE(dialog.quality().maxKbps, 0);
        QVERIFY(dialog.findChild<QLabel*>("bitrateLimit")->text().contains(QStringLiteral("12")));
        bitrate->setValue(20);
        QCOMPARE(dialog.quality().maxKbps, 0);
        bitrate->setValue(6.5);
        QCOMPARE(dialog.quality().maxKbps, 6500);
        // Nobody shares their sound by mistake.
        QVERIFY(!dialog.sound());
        dialog.findChild<QCheckBox*>("shareSound")->click();
        QVERIFY(dialog.sound());
        dialog.findChild<QComboBox*>("quality")->setCurrentIndex(2);
        dialog.findChild<QComboBox*>("resolution")->setCurrentIndex(1);
        QCOMPARE(dialog.source().name, sources[2].name);
        QCOMPARE(dialog.quality().fps, 60);
        QCOMPARE(dialog.quality().maxWidth, 2560);
        QCOMPARE(dialog.quality().maxHeight, 1440);
        picture(dialog, QStringLiteral("25-share"));
        // Offered again the next time.
        dialog.accept();
        ShareDialog again{sources, 12000};
        QCOMPARE(again.quality().fps, 60);
        QCOMPARE(again.quality().maxHeight, 1440);
        QCOMPARE(again.quality().maxKbps, 6500);
        QVERIFY(again.sound());
        // A server that allows less than was chosen wins.
        ShareDialog stricter{sources, 4000};
        QCOMPARE(stricter.findChild<QDoubleSpinBox*>("bitrate")->value(), 4.0);
        QCOMPARE(stricter.quality().maxKbps, 0);
        // While sharing, that is chosen already.
        sources[1].screen = nullptr;
        ShareDialog change{QList{sources[1], sources[0]}, 4000, nullptr, sources[0]};
        QCOMPARE(change.source().name, sources[0].name);
        QVERIFY(change.windowTitle() != again.windowTitle());
        // No entry covers the next one, whatever room the look gives them.
        for (const auto theme : kThemes) {
            applyTheme(theme, QApplication::font());
            ShareDialog look{sources, 12000};
            look.setAttribute(Qt::WA_DontShowOnScreen);
            look.show();
            QTest::qWait(30);
            const auto* list = look.findChild<QListWidget*>();
            for (int i = 1; i < list->count(); ++i)
                QCOMPARE(list->visualItemRect(list->item(i)).top(), list->visualItemRect(list->item(i - 1)).bottom() + 1);
            picture(look, QStringLiteral("25-share-%1").arg(static_cast<int>(theme)));
        }
        applyTheme(Theme::System, QApplication::font());
        QSettings{}.remove(QStringLiteral("share"));
    }

    /// In every look and size of text, nothing is cut off, and the buttons at the bottom look alike.
    void buttonsHaveRoom_data() {
        QTest::addColumn<bool>("texts");
        QTest::newRow("symbols and text") << true;
        QTest::newRow("only symbols") << false;
    }

    void buttonsHaveRoom() {
        QFETCH(bool, texts);
        // Room for all texts. Many fonts for Linux are wider than those of Windows.
#ifdef Q_OS_WIN
        constexpr int kWide = 1000;
#else
        constexpr int kWide = 1400;
#endif
        Window a;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        a.connection().startSharing({});
        // News from the server hide the button for priority again, which Anna may not use.
        QTRY_VERIFY(a.connection().self()->sharing);
        a.findChild<ServerPage*>()->setButtonTexts(texts);
        const auto font = QApplication::font();
        const auto unlike = [&]() -> QString {
            const auto* first = a.get<QPushButton>("microphone");
            for (const auto* name : {"sound", "share", "camera", "priority", "link", "serverSettings", "disconnect"}) {
                const auto* button = a.get<QPushButton>(name);
                if (!button->isVisible() || button->text().isEmpty() != first->text().isEmpty() ||
                    button->height() != first->height() || button->mapTo(&a, QPoint{}).y() != first->mapTo(&a, QPoint{}).y())
                    return QString::fromLatin1(name);
            }
            return {};
        };
        const auto cut = [&]() -> QString {
            for (const auto* name : {"microphone", "microphoneMenu", "sound", "soundMenu", "share", "camera", "cameraMenu",
                                     "priority", "link", "serverSettings", "disconnect", "shareChange", "shareStop"}) {
                const auto* button = a.get<QPushButton>(name);
                if (button->isVisible() && (button->width() < button->sizeHint().width() ||
                                            button->height() < button->sizeHint().height() ||
                                            !a.rect().contains({button->mapTo(&a, QPoint{}), button->size()})))
                    return QString::fromLatin1(name);
            }
            // The arrow is a part of its button.
            for (const auto* name : {"microphone", "sound", "camera"}) {
                const auto* button = a.get<QPushButton>(name);
                const auto* arrow = a.get<QPushButton>(QByteArray{name} + "Menu");
                if (arrow->isVisible() && (arrow->mapTo(&a, QPoint{}) != button->mapTo(&a, QPoint{button->width(), 0}) ||
                                           arrow->height() != button->height()))
                    return QStringLiteral("the arrow of ") + QLatin1StringView{name};
            }
            // Next to the buttons, also the warning has room, which comes and goes.
            const auto* hint = a.get<QLabel>("hint");
            const auto warning = ServerPage::tr("Nobody hears you, your microphone is off.");
            if (std::max(hint->sizeHint().width(), hint->fontMetrics().horizontalAdvance(warning)) > hint->width() &&
                a.width() >= 760)
                return QStringLiteral("the text next to the buttons");
            const auto* input = a.get<MessageInput>("message");
            if (input->fontMetrics().horizontalAdvance(input->placeholderText()) > input->viewport()->width() - 10)
                return QStringLiteral("hint");
            const auto* bar = a.get<QTabWidget>("conversations")->tabBar();
            auto shown = bar->font();
            if (shown.weight() != QFont::DemiBold)
                return QStringLiteral("the font of the tabs");
            const int needed = QFontMetrics{shown}.horizontalAdvance(bar->tabText(0));
            return bar->tabRect(0).width() < needed + 24 ? QStringLiteral("tab") : QString{};
        };
        for (const auto theme : kThemes)
            for (const int percent : {100, 150})
                for (const int width : {460, 380, 440, 500, 640, 760, 800, kWide}) {
                    applyTheme(theme, font, percent);
                    a.get<QPushButton>("priority")->show();  // Not everybody has it.
                    const auto where = QStringLiteral("%1-%2-%3").arg(static_cast<int>(theme)).arg(percent).arg(width);
                    const bool other = a.width() != width;
                    a.resize(width, 620);
                    // At once, or the buttons would flicker while somebody drags the edge of the window.
                    if (other)
                        QVERIFY2(cut().isEmpty(), qPrintable(where + QStringLiteral(" at once ") + cut()));
                    QTest::qWait(30);
                    picture(a, (texts ? QStringLiteral("room-") : QStringLiteral("room-symbols-")) + where);
                    QTRY_VERIFY2(cut().isEmpty(), qPrintable(where + u' ' + cut()));
                    QVERIFY2(unlike().isEmpty(), qPrintable(where + u' ' + unlike()));
                    const auto* microphone = a.get<QPushButton>("microphone");
                    if (!texts)
                        QVERIFY(microphone->text().isEmpty());
                    else if (width == kWide && percent == 100)
                        QVERIFY(!microphone->text().isEmpty());
                    // Only once, as the server ends the connection of whoever changes something too often.
                    const bool once = theme == Theme::System && percent == 100;
                    if (texts && once && width == 1000) {
                        // Turning them off moves nothing.
                        const auto places = [&] {
                            QTest::qWait(30);
                            QList<QRect> all;
                            for (const auto* name : {"microphone", "sound", "share", "camera", "link", "disconnect"}) {
                                const auto* button = a.get<QPushButton>(name);
                                all << QRect{button->mapTo(&a, QPoint{}), button->size()};
                            }
                            return all;
                        };
                        a.get<QPushButton>("priority")->hide();
                        const auto before = places();
                        const auto on = microphone->text();
                        a.connection().setDeafened(true);
                        QVERIFY(microphone->text() != on);
                        QTRY_VERIFY(a.connection().self()->deafened);
                        QCOMPARE(places(), before);
                        a.connection().setDeafened(false);
                        QTRY_VERIFY(!a.connection().self()->deafened);
                    }
                    // Not even for a moment does one grow over the arrow next to it, and its symbol out of sight.
                    if (once && width == 460) {
                        const auto inPlace = [&] {
                            for (const auto* name : {"microphone", "sound", "camera"}) {
                                const auto* button = a.get<QPushButton>(name);
                                if (!button->parentWidget()->rect().contains(button->geometry()))
                                    return false;
                            }
                            return true;
                        };
                        for (const bool off : {true, false}) {
                            a.connection().setDeafened(off);
                            QVERIFY2(inPlace(), qPrintable(where));
                            QTRY_COMPARE(a.connection().self()->deafened, off);
                            QVERIFY2(inPlace(), qPrintable(where));
                        }
                    }
                    // The arrows are what goes last, and only where the window can hardly be narrower.
                    QCOMPARE(a.get<QPushButton>("microphoneMenu")->isVisible(), width >= 440);
                    QCOMPARE(a.get<QPushButton>("cameraMenu")->isVisible(), width >= 440);
                    QVERIFY(!a.get<QPushButton>("microphone")->shortcut().isEmpty());
                }
        applyTheme(Theme::System, font);
    }

    /// From one window to another in the program itself, while somebody watches.
    void whatIsSharedChanges() {
        if (!qEnvironmentVariableIsSet("OPENSPEAK_CAPTURE"))
            QSKIP("needs a desktop, see OPENSPEAK_CAPTURE");
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        std::array<QProcess, 2> others;
        std::array<QString, 2> titles;
        for (std::size_t i = 0; i < 2; ++i) {
            titles[i] = QStringLiteral("OpenSpeak change %1 %2").arg(i).arg(QCoreApplication::applicationPid());
            others[i].start(QCoreApplication::applicationFilePath(), {QStringLiteral("--window"), titles[i]});
            QTRY_VERIFY(hasSource(titles[i]));
        }
        const auto choose = [&](const char* button, const QString& title, const QString& before) {
            bool found = false;
            QTimer::singleShot(0, &a, [&] {
                auto* dialog = qobject_cast<ShareDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                if (!before.isEmpty())
                    QCOMPARE(dialog->source().name, before);
                auto* list = dialog->findChild<QListWidget*>(QStringLiteral("sources"));
                for (int i = 0; i < list->count(); ++i)
                    if (list->item(i)->text() == title) {
                        list->setCurrentRow(i);
                        found = true;
                    }
                found ? dialog->accept() : dialog->reject();
            });
            a.get<QPushButton>(button)->click();
            return found;
        };
        QVERIFY(choose("share", titles[0], {}));
        QTRY_VERIFY(b.connection().mayWatch(*a.connection().self()));
        b.connection().watch(a.connection().self()->sessionId);
        QTRY_VERIFY_WITH_TIMEOUT(!b.screenWindow().picture().isNull(), 10000);
        QSignalSpy ended{&b.connection(), &Connection::watchingChanged};
        QVERIFY(choose("shareChange", titles[1], titles[0]));
        QVERIFY(a.get<QLabel>("shareText")->text().contains(titles[1]));
        // The first one is gone, which does not matter any more. Pictures go on.
        others[0].kill();
        QVERIFY(others[0].waitForFinished());
        QTest::qWait(1000);
        const auto seen = a.connection().screen().stats().framesSent;
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().screen().stats().framesSent > seen + 2, 10000);
        QVERIFY(a.connection().sharing());
        QCOMPARE(ended.count(), 0);
        QVERIFY(!b.connection().watching().empty());
        // The second one does.
        others[1].kill();
        QVERIFY(others[1].waitForFinished());
        QTRY_VERIFY(!a.connection().sharing());
        QSettings{}.remove(QStringLiteral("share"));
    }

    void remoteControlTalks() {
        QStringList asked;
        RemoteControl control{[&](const QString& what, const QString& to) {
            asked << what + u' ' + to;
            return what == QStringLiteral("share") ? QStringLiteral("no-window") : QString{};
        }};
        QSignalSpy wanted{&control, &RemoteControl::permissionWanted};
        const auto name = pipeName("talks");
        QVERIFY(control.listen(name));
        control.setState({.connected = true, .microphone = true, .sound = true, .mayShare = true});

        // Until the user has said yes, nothing is done, and nothing is told.
        Remote remote{name};
        QTRY_COMPARE(remote.states, 1);
        QCOMPARE(wanted.size(), 1);
        QVERIFY(!remote.state["allowed"].toBool() && !remote.state["connected"].toBool());
        QCOMPARE(remote.ask("microphone", "off"), QStringLiteral("not-allowed"));
        control.setAllowed(false);
        QCOMPARE(remote.ask("microphone", "off"), QStringLiteral("not-allowed"));
        control.setState({.connected = true, .microphone = true, .sound = true, .share = false, .mayShare = true});
        QVERIFY(asked.isEmpty());

        control.setAllowed(true);
        QTRY_VERIFY(remote.state["allowed"].toBool() && remote.state["connected"].toBool());
        QCOMPARE(remote.state["version"].toString(), QStringLiteral(OPENSPEAK_VERSION));
        QCOMPARE(remote.state["microphone"].toString(), QStringLiteral("on"));
        QCOMPARE(remote.state["camera"].toString(), QStringLiteral("off"));
        QVERIFY(remote.state["may"].toObject()["share"].toBool() && !remote.state["may"].toObject()["camera"].toBool());
        QCOMPARE(remote.ask("microphone", "off"), QStringLiteral("done"));
        QCOMPARE(remote.ask("share", "on"), QStringLiteral("no-window"));
        QCOMPARE(asked, (QStringList{QStringLiteral("microphone off"), QStringLiteral("share on")}));

        // Only what has changed is told, to everybody.
        Remote second{name};
        QTRY_COMPARE(second.states, 1);
        QCOMPARE(wanted.size(), 1);
        const int before = remote.states;
        control.setState({.connected = true, .microphone = true, .sound = true, .mayShare = true});
        control.setState({.connected = true, .sound = true, .mayShare = true});
        QVERIFY(remote.shows("microphone", "off") && second.shows("microphone", "off"));
        QCOMPARE(remote.states, before + 1);

        // Several in one go, half of one, and what is no message at all.
        asked.clear();
        remote.answers.clear();
        remote.socket.write("{\"do\":\"sound\",\"to\":\"off\"}\n\n{\"do\":\"sound\",\"to\":\"on\"}\n{\"do\":\"cam");
        QTRY_COMPARE(remote.answers.size(), 2);
        remote.socket.write("era\",\"to\":\"on\",\"later\":1}\n");
        QTRY_COMPARE(remote.answers.size(), 3);
        QCOMPARE(asked, (QStringList{QStringLiteral("sound off"), QStringLiteral("sound on"), QStringLiteral("camera on")}));
        remote.socket.write("nonsense\n[1]\n");
        QTRY_COMPARE(remote.answers.size(), 5);

        // Too long a line ends the connection, for this one only.
        remote.socket.write(QByteArray(3 * RemoteControl::kLine, 'x'));
        QTRY_COMPARE(remote.socket.state(), QLocalSocket::UnconnectedState);
        QCOMPARE(second.ask("sound", "on"), QStringLiteral("done"));

        // Not more than so many at once; others may come when one has gone.
        std::vector<std::unique_ptr<Remote>> many;
        for (int i = 1; i < RemoteControl::kConnections; ++i)
            many.push_back(std::make_unique<Remote>(name));
        for (const auto& each : many)
            QTRY_COMPARE(each->states, 1);
        Remote tooMany{name};
        QTRY_COMPARE(tooMany.socket.state(), QLocalSocket::UnconnectedState);
        QCOMPARE(tooMany.states, 0);
        many.pop_back();
        QTest::qWait(200);
        Remote next{name};
        QTRY_COMPARE(next.states, 1);
    }

    void remoteControlBelongsToTheFirst() {
#ifdef Q_OS_WIN
        using namespace std::chrono_literals;
        const auto name = pipeName("first");
        auto first = std::make_unique<RemoteControl>([](const QString&, const QString&) { return QStringLiteral("first"); });
        RemoteControl second{[](const QString&, const QString&) { return QStringLiteral("second"); }};
        for (auto* control : {first.get(), &second}) {
            control->setAllowed(true);
            control->listenWhenFree(name, 50ms);
        }
        for (int i = 0; i < 5; ++i) {
            Remote remote{name};
            QCOMPARE(remote.ask("sound", "on"), QStringLiteral("first"));
        }
        // Whoever is left takes over.
        first.reset();
        QTest::qWait(200);
        Remote remote{name};
        QCOMPARE(remote.ask("sound", "on"), QStringLiteral("second"));
#else
        QSKIP("only on Windows");
#endif
    }

    void remoteControlPressesTheButtons() {
        Window a;
        const auto name = pipeName("presses");
        QVERIFY(a.remoteControl().listen(name));
        std::optional<ScreenCapture::Source> front;
        a.setWindowInFront([&] { return front; });

        // Asked once, and what was answered is kept.
        Remote remote{name};
        QTRY_VERIFY(a.findChild<QMessageBox*>("remoteBox"));
        Remote impatient{name};
        QTRY_COMPARE(impatient.states, 1);
        QCOMPARE(a.findChildren<QMessageBox*>("remoteBox").size(), 1);
        QVERIFY(!Settings::load().remoteControl);
        picture(*a.findChild<QMessageBox*>("remoteBox"), QStringLiteral("60-remote"));
        a.findChild<QMessageBox*>("remoteBox")->button(QMessageBox::Yes)->click();
        QTRY_VERIFY(remote.state["allowed"].toBool());
        QCOMPARE(Settings::load().remoteControl, std::optional{true});
        QCOMPARE(remote.ask("microphone", "toggle"), QStringLiteral("not-connected"));
        QVERIFY(!a.connection().muted());

        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        QTRY_VERIFY(remote.state["connected"].toBool() && remote.state["may"].toObject()["share"].toBool());
        QVERIFY(remote.shows("microphone", "on") && remote.shows("sound", "on"));
        QCOMPARE(remote.ask("microphone", "toggle"), QStringLiteral("done"));
        QVERIFY(a.connection().muted() && remote.shows("microphone", "off"));
        QCOMPARE(remote.ask("microphone", "off"), QStringLiteral("done"));
        QVERIFY(a.connection().muted());
        // The buttons in the window reach the keys.
        a.get<QPushButton>("microphone")->click();
        QVERIFY(remote.shows("microphone", "on"));
        // Without sound, we are not heard; the microphone brings back both.
        QCOMPARE(remote.ask("sound", "off"), QStringLiteral("done"));
        QVERIFY(a.connection().deafened() && remote.shows("sound", "off") && remote.shows("microphone", "off"));
        QCOMPARE(remote.ask("microphone", "on"), QStringLiteral("done"));
        QVERIFY(!a.connection().deafened() && remote.shows("sound", "on") && remote.shows("microphone", "on"));

        QCOMPARE(remote.ask("share", "on"), QStringLiteral("no-window"));
        QCOMPARE(remote.ask("share", "front"), QStringLiteral("not-sharing"));
        QVERIFY(!a.connection().sharing());
        a.connection().startSharing({});
        QVERIFY(remote.shows("share", "on"));
        // Rather go on with what is shared than show nothing.
        QCOMPARE(remote.ask("share", "front"), QStringLiteral("no-window"));
        QVERIFY(a.connection().sharing());
        QCOMPARE(remote.ask("share", "toggle"), QStringLiteral("done"));
        QVERIFY(!a.connection().sharing() && remote.shows("share", "off"));
        QCOMPARE(remote.ask("share", "off"), QStringLiteral("done"));
        QCOMPARE(remote.ask("microphone", "front"), QStringLiteral("unknown"));
        QCOMPARE(remote.ask("reboot", "on"), QStringLiteral("unknown"));

        // Taken back in the settings, whose other changes leave it as it is.
        QTimer::singleShot(0, &a, [&] {
            auto* dialog = qobject_cast<SettingsDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto* box = dialog->findChild<QCheckBox*>(QStringLiteral("remoteControl"));
            QVERIFY(box->isChecked());
            box->click();
            dialog->accept();
        });
        a.get<QPushButton>("settings")->click();
        QCOMPARE(Settings::load().remoteControl, std::optional{false});
        QTRY_VERIFY(!remote.state["allowed"].toBool() && !remote.state["connected"].toBool());
        QCOMPARE(remote.ask("microphone", "off"), QStringLiteral("not-allowed"));
    }

    void settingsDoNotAnswerForTheUser() {
        Audio audio{false};
        SettingsDialog dialog{Settings::load(), audio};
        QSignalSpy changed{&dialog, &SettingsDialog::changed};
        dialog.findChild<QCheckBox*>(QStringLiteral("echoCancellation"))->click();
        QVERIFY(!changed.last().first().value<Settings>().remoteControl);
        auto* box = dialog.findChild<QCheckBox*>(QStringLiteral("remoteControl"));
        box->click();
        QCOMPARE(changed.last().first().value<Settings>().remoteControl, std::optional{true});
        box->click();
        QCOMPARE(changed.last().first().value<Settings>().remoteControl, std::optional{false});
    }

    /// Shares the window in front and then another one, while somebody watches.
    void windowsInFrontAreShared() {
#ifdef Q_OS_WIN
        if (!qEnvironmentVariableIsSet("OPENSPEAK_CAPTURE"))
            QSKIP("needs a desktop, see OPENSPEAK_CAPTURE");
        std::array<QProcess, 2> others;
        std::array<QString, 2> titles;
        std::array<HWND, 2> windows{};
        for (std::size_t i = 0; i < 2; ++i) {
            titles[i] = QStringLiteral("OpenSpeak front %1 %2").arg(i).arg(QCoreApplication::applicationPid());
            others[i].start(QCoreApplication::applicationFilePath(), {QStringLiteral("--window"), titles[i]});
            QTRY_VERIFY(hasSource(titles[i]));
            windows[i] = FindWindowW(nullptr, reinterpret_cast<const wchar_t*>(titles[i].utf16()));
            QVERIFY(windows[i]);
        }
        const auto nameOf = [](HWND window) {
            const auto source = ScreenCapture::inFront(std::any{window});
            return source ? source->name : QString{};
        };
        QCOMPARE(nameOf(windows[0]), titles[0]);
        QCOMPARE(nameOf(windows[1]), titles[1]);
        // Not the desktop, nor the task bar.
        QCOMPARE(nameOf(GetShellWindow()), QString{});
        QCOMPARE(nameOf(FindWindowW(L"Shell_TrayWnd", nullptr)), QString{});
        // Ours is like any other, and what is behind it is left alone.
        QWidget own;
        own.setWindowTitle(QStringLiteral("own"));
        own.setAttribute(Qt::WA_ShowWithoutActivating);
        own.show();
        const auto ours = reinterpret_cast<HWND>(own.winId());
        const UINT keep = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
        // Both at the top, ours above that one.
        QVERIFY(SetWindowPos(windows[0], HWND_TOPMOST, 0, 0, 0, 0, keep));
        QVERIFY(SetWindowPos(ours, HWND_TOPMOST, 0, 0, 0, 0, keep));
        QTRY_COMPARE(nameOf(ours), QStringLiteral("own"));  // Once it is painted.
        own.close();

        Window a, b;
        const auto name = pipeName("front");
        QVERIFY(a.remoteControl().listen(name));
        a.remoteControl().setAllowed(true);
        HWND front = windows[0];
        a.setWindowInFront([&] { return ScreenCapture::inFront(std::any{front}); });
        QSignalSpy told{&a.tray(), &Tray::told};
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady(), 10000);
        Remote remote{name};
        QCOMPARE(remote.ask("share", "toggle"), QStringLiteral("done"));
        QVERIFY(remote.shows("share", "on"));
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.first().at(1).toString(), titles[0]);
        QTRY_VERIFY(b.connection().mayWatch(*a.connection().self()));
        b.connection().watch(a.connection().self()->sessionId);
        QTRY_VERIFY_WITH_TIMEOUT(!b.screenWindow().picture().isNull(), 10000);

        // The same again changes nothing, and says so; another one is shared without those watching noticing an end.
        QCOMPARE(remote.ask("share", "front"), QStringLiteral("already-shared"));
        QVERIFY(a.connection().sharing());
        QCOMPARE(told.size(), 1);
        QSignalSpy ended{&b.connection(), &Connection::watchingChanged};
        front = windows[1];
        QCOMPARE(remote.ask("share", "front"), QStringLiteral("done"));
        QCOMPARE(told.size(), 2);
        QCOMPARE(told.last().at(1).toString(), titles[1]);
        QVERIFY(a.get<QLabel>("shareText")->text().contains(titles[1]));
        others[0].kill();
        QVERIFY(others[0].waitForFinished());
        QTest::qWait(1000);
        const auto seen = a.connection().screen().stats().framesSent;
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().screen().stats().framesSent > seen + 2, 10000);
        QCOMPARE(ended.count(), 0);
        // A window that is closed ends it, which the key shows.
        others[1].kill();
        QVERIFY(others[1].waitForFinished());
        QVERIFY(remote.shows("share", "off"));
        QCOMPARE(remote.ask("share", "on"), QStringLiteral("no-window"));
#else
        QSKIP("only on Windows");
#endif
    }

    void closedWindowsAreNoticed() {
        if (!qEnvironmentVariableIsSet("OPENSPEAK_CAPTURE"))
            QSKIP("needs a desktop, see OPENSPEAK_CAPTURE");
        const auto title = QStringLiteral("OpenSpeak closing %1").arg(QCoreApplication::applicationPid());
        QProcess other;
        other.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--window"), title});
        QTRY_VERIFY(hasSource(title));
        const auto sources = ScreenCapture::sources();
        const auto source = *std::ranges::find(sources, title, &ScreenCapture::Source::name);
        ScreenEngine engine;
        ScreenCapture capture{engine};
        QSignalSpy failed{&capture, &ScreenCapture::failed};
        capture.start(source, 15);
        capture.stop();
        capture.start(source, 15);
        QTest::qWait(500);
        QCOMPARE(failed.size(), 0);
        other.kill();
        QVERIFY(other.waitForFinished());
        QTRY_COMPARE(failed.size(), 1);
        // It is not there any more when chosen, either.
        capture.start(source, 15);
        QTRY_COMPARE(failed.size(), 2);
    }

    void windowsAreCaptured_data() {
        QTest::addColumn<bool>("h264");
        QTest::newRow("in memory") << false;
        QTest::newRow("on the graphics card") << true;
    }

    void windowsAreCaptured() {
        if (!qEnvironmentVariableIsSet("OPENSPEAK_CAPTURE"))
            QSKIP("needs a desktop, see OPENSPEAK_CAPTURE");
#ifdef Q_OS_WIN
        // Nothing is drawn while the session is locked or a remote one is disconnected.
        if (const auto desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS))
            CloseDesktop(desktop);
        else
            QSKIP("this session is locked or disconnected");
#endif
        const auto title = QStringLiteral("OpenSpeak test %1").arg(QCoreApplication::applicationPid());
        // In a program of its own, as it usually is.
        QProcess other;
        other.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--window"), title});
        QTRY_VERIFY(hasSource(title));
        const auto sources = ScreenCapture::sources();
        QVERIFY(sources.first().screen);
        const auto source = std::ranges::find(sources, title, &ScreenCapture::Source::name);
        QVERIFY(source != sources.end());

        ScreenEngine sharer, viewer;
        std::mutex mutex;
        VideoFrame seen;
        int count = 0;
        viewer.setViewer([&](std::uint32_t, VideoFrame frame) {
            const std::lock_guard lock{mutex};
            seen = std::move(frame);
            ++count;
        });
        sharer.setSinks([&](std::span<const std::byte> packet) { viewer.receiveVideo(0, packet); }, {});
        viewer.setSinks([](std::span<const std::byte>) {},
                        {[&](std::span<const std::byte> packet) { sharer.receiveFeedback(packet); }});
        ScreenCapture capture{sharer};
        QSignalSpy failed{&capture, &ScreenCapture::failed};
        QFETCH(const bool, h264);
        sharer.setH264Watchers(h264 && ScreenEngine::canShowH264());
        sharer.share({});
        sharer.setWatched(true);
        // Not in the middle, where the pointer may be.
        const auto background = [&] {
            const std::lock_guard lock{mutex};
            if (seen.empty())
                return QColor{};
            QImage image{seen.width, seen.height, QImage::Format_RGB32};
            toBgra(seen, image.bits(), static_cast<std::size_t>(image.bytesPerLine()));
            return image.pixelColor(image.width() / 4, image.height() / 4);
        };
        const auto alike = [](const QColor& a, const QColor& b) {
            return a.isValid() && qAbs(a.red() - b.red()) < 15 && qAbs(a.green() - b.green()) < 15 &&
                   qAbs(a.blue() - b.blue()) < 15;
        };
        capture.start(*source, 15);
        QTRY_VERIFY2_WITH_TIMEOUT(alike(background(), QColor{0x20, 0x60, 0xa0}), qPrintable(background().name()), 15000);
        other.write("next");
        QTRY_VERIFY2_WITH_TIMEOUT(alike(background(), QColor{0xc0, 0x80, 0x20}), qPrintable(background().name()), 15000);
        const auto size = [&] {
            const std::lock_guard lock{mutex};
            return QSize{seen.width, seen.height};
        };
        QTRY_VERIFY2(size().width() >= 600 && size().height() < 300,
                     qPrintable(QStringLiteral("%1 x %2").arg(size().width()).arg(size().height())));
        {
            const std::lock_guard lock{mutex};
            qInfo("%d x %d, %d pictures, %s, %s", seen.width, seen.height, count, sharer.stats().encoder.c_str(),
                  sharer.stats().onCard ? "on the graphics card" : "in memory");
        }
        other.kill();
        QVERIFY(other.waitForFinished());
        QTRY_COMPARE(failed.size(), 1);
        qInfo("%s", qPrintable(failed.first().first().toString()));
    }

    void awayAfterSomeMinutes() {
        using namespace std::chrono_literals;
        auto now = AwayDetector::Clock::now();
        auto input = now;
        bool speaking = false;
        AwayDetector detector{[&] { return input; }, [&] { return now; }};
        detector.setBusy([&] { return speaking; });
        QSignalSpy changed{&detector, &AwayDetector::changed};
        detector.setMinutes(10);
        now += 9min;
        detector.check();
        QVERIFY(!detector.away());
        now += 1min;
        detector.check();
        QVERIFY(detector.away());
        input = now;
        detector.check();
        QVERIFY(!detector.away());
        QCOMPARE(changed.size(), 2);

        // Speaking counts, and so does what happens in the program.
        speaking = true;
        now += 20min;
        detector.check();
        QVERIFY(!detector.away());
        speaking = false;
        now += 9min;
        detector.noteActivity();
        now += 9min;
        detector.check();
        QVERIFY(!detector.away());
        now += 1min;
        detector.check();
        QVERIFY(detector.away());
        detector.setMinutes(0);
        QVERIFY(!detector.away());

        // Saying so lasts until saying otherwise.
        detector.setManual(true);
        QVERIFY(detector.away());
        input = now += 1min;
        detector.check();
        QVERIFY(detector.away());
        detector.setManual(false);
        QVERIFY(!detector.away());
    }

    void connectionQualityIsJudgedByLoss() {
        QVERIFY(!lossShare(0, 0));
        QCOMPARE(*lossShare(90, 10), 0.1);
        QCOMPARE(judge(std::nullopt, std::nullopt), LinkQuality::Unknown);
        QCOMPARE(judge(0.0, std::nullopt), LinkQuality::Good);
        QCOMPARE(judge(0.01, 0.05), LinkQuality::Fair);
        QCOMPARE(judge(std::nullopt, 0.2), LinkQuality::Poor);
        QCOMPARE(ConnectionStatus::lossText(std::nullopt), QStringLiteral("–"));
        QCOMPARE(ConnectionStatus::durationText(std::chrono::seconds{3725}), QStringLiteral("01:02:05"));
        QCOMPARE(judge(0.0, std::nullopt, 200.0), LinkQuality::Fair);
        QCOMPARE(judge(std::nullopt, std::nullopt, 500.0), LinkQuality::Poor);
        QVERIFY(!pingTimes({}));
        const auto times = pingTimes({10, 12, 14});
        QVERIFY(times);
        QCOMPARE(times->average, 12.0);
        QVERIFY(std::abs(times->spread - std::sqrt(8.0 / 3)) < 1e-9);
    }

    void connectionStatusOpensFromItsButton() {
        Window a;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        auto* button = a.findChild<QPushButton*>(QStringLiteral("link"));
        QVERIFY(button && button->isVisible());
        QVERIFY(button->toolTip().contains(QStringLiteral("–")));
        button->click();
        auto* status = a.findChild<ConnectionStatus*>();
        QVERIFY(status && status->isVisible());
        // Rows of what is not happening stay hidden; the minute fills from the right.
        const auto* stats = &a.findChild<ServerPage*>()->connectionStats();
        QTRY_VERIFY_WITH_TIMEOUT(stats->history().size() >= 2, 5000);
        // The server answers pings, and the time is shown.
        QVERIFY(a.connection().pingSupported());
        QTRY_VERIFY_WITH_TIMEOUT(stats->ping(), 5000);
        QVERIFY(stats->ping()->average < 1000);
        QTRY_VERIFY(button->toolTip().contains(QStringLiteral(" ms ")));
        const auto texts = [status] {
            QStringList result;
            for (const auto* label : status->findChildren<QLabel*>())
                if (label->isVisibleTo(status))
                    result << label->text();
            return result;
        };
        QVERIFY(texts().contains(ConnectionStatus::tr("Idle time")));
        QVERIFY(!texts().contains(ConnectionStatus::tr("Screen (outgoing)")));
        QVERIFY(std::ranges::any_of(texts(), [](const QString& t) { return t.startsWith(QStringLiteral("00:")); }));
        picture(*status, QStringLiteral("connection-status"));
        status->hide();
        a.connection().close();
        QTRY_VERIFY(!button->isVisible());
        QVERIFY(stats->history().empty());
    }

    void awayPeopleGoToTheAfkChannel() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady() && b.connection().voiceReady(), 10000);
        const auto anna = a.connection().self()->sessionId;
        QVERIFY(b.connection().server().channels.at(2).afk);
        QTRY_VERIFY(a.item(QStringLiteral("Anna (you)")));  // The tree follows a moment later.

        // From the menu of one's own name.
        QMenu menu;
        a.findChild<ServerPage*>()->fillMenu(menu, a.item(QStringLiteral("Anna (you)")));
        auto* away = menu.actions().value(0);
        QVERIFY(away && away->isCheckable() && !away->isChecked());
        away->trigger();
        QVERIFY(a.awayDetector().manual());
        QTRY_VERIFY(b.connection().server().users.at(anna).away);
        QTRY_COMPARE(a.connection().self()->channelId, 2u);
        QTRY_COMPARE(b.item(QStringLiteral("Anna"))->data(0, Qt::AccessibleDescriptionRole).toString(),
                     QStringLiteral("away"));
        picture(b, QStringLiteral("5-away"));

        a.awayDetector().setManual(false);
        QTRY_COMPARE(a.connection().self()->channelId, 1u);
        QVERIFY(!b.connection().server().users.at(anna).away);
    }

    void invitationsLeadHere() {
        const QString key(43, u'k');
        const ServerAddress server{QStringLiteral("Voice.Example.org"), true, {}};
        const auto link = linkTo(server, key);
        QCOMPARE(link, QStringLiteral("openspeak://voice.example.org:9870#") + key);
        const auto back = serverOfLink(link, {});
        QVERIFY(back && back->sameServer(server) && back->encrypted);
        QCOMPARE(back->fingerprint, key);
        // Certificates of authorities need no key.
        QCOMPARE(linkTo({QStringLiteral("[2001:db8::1]:1234"), true, {}}, QStringLiteral("public")),
                 QStringLiteral("openspeak://[2001:db8::1]:1234"));
        QVERIFY(linkTo({QStringLiteral("a/b"), true, {}}, key).isEmpty());

        Window w;
        w.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);
        QVERIFY(w.menu(QStringLiteral("Lobby")).contains(QStringLiteral("Copy invitation link")));
        QVERIFY(!w.menu(QStringLiteral("Anna (you)")).contains(QStringLiteral("Copy invitation link")));
        QCOMPARE(w.connection().invitation(), QStringLiteral("openspeak://127.0.0.1:%1?tls=0").arg(port_));
        const auto local = serverOfLink(w.connection().invitation(), {});
        QVERIFY(local && !local->encrypted);
        QVERIFY(w.connection().isLocal());
    }

    void chatTellsOnlyWhoComesAndGoesHere() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        const auto log = [&] { return chatText(a.get<QTextBrowser>("log")); };
        a.connection().join(2);
        QTRY_VERIFY(log().contains(QStringLiteral("You are now in Talk")));
        // Ben comes to the lobby, where Anna is not.
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().voiceReady() && a.item(QStringLiteral("Ben")), 10000);
        QVERIFY(!log().contains(QStringLiteral("Ben")));
        b.connection().join(2);
        QTRY_VERIFY(log().contains(QStringLiteral("Ben went to Talk")));
        b.connection().join(1);
        QTRY_VERIFY(log().contains(QStringLiteral("Ben went to Lobby")));
        b.connection().close();
        QTRY_VERIFY(!a.item(QStringLiteral("Ben")));
        QVERIFY(!log().contains(QStringLiteral("Ben disconnected")));
        a.connection().join(1);
        QTRY_VERIFY(log().contains(QStringLiteral("You are now in Lobby")));
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(log().contains(QStringLiteral("Ben connected")), 10000);
        b.connection().close();
        QTRY_VERIFY(log().contains(QStringLiteral("Ben disconnected")));
    }

    void talkingWithTheMicrophoneOffIsNoticed() {
        Window a;
        a.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady(), 10000);
        auto* hint = a.get<QLabel>("hint");
        const auto off = QStringLiteral("Nobody hears you, your microphone is off.");
        const auto talk = [&] {
            std::vector<float> loud(kSampleRate / 100);
            for (std::size_t i = 0; i < loud.size(); ++i)
                loud[i] = 0.5f * static_cast<float>(std::sin(2 * std::numbers::pi * 300 * static_cast<double>(i) / kSampleRate));
            for (int i = 0; i < 100; ++i) {
                a.audio().engine().capture(loud);
                QTest::qWait(10);
            }
        };
        talk();
        QVERIFY(hint->text() != off);
        a.connection().setMuted(true);
        talk();
        QTRY_COMPARE(hint->text(), off);
        a.connection().setMuted(false);
        QTRY_VERIFY(hint->text() != off);
    }

    void fingerprintIsShownInTheSettings() {
        Audio audio{false};
        SettingsDialog dialog{Settings{}, audio};
        auto* label = dialog.findChild<QLabel*>(QStringLiteral("fingerprint"));
        QVERIFY(label);
        dialog.showFingerprint({}, {});
        QVERIFY(label->text().contains(QStringLiteral("While you are connected")));
        dialog.showFingerprint(QStringLiteral("7F3A-91C2-4B5D-0E11"), QStringLiteral("<b>Ours</b>"));
        QCOMPARE(label->text(), QStringLiteral("Your fingerprint on <b>Ours</b>, by which admins find you: "
                                               "7F3A-91C2-4B5D-0E11"));
    }

    /// Two people who talk, write, move, send files and share their screen for as many minutes as
    /// OPENSPEAK_SOAK_MINUTES says. Memory and handles of the process must not keep growing.
    /// QtTest stops every test after 5 minutes: set QTEST_FUNCTION_TIMEOUT in milliseconds, too.
    void runsForHours() {
        const int minutes = qEnvironmentVariableIntValue("OPENSPEAK_SOAK_MINUTES");
        if (minutes < 3)
            QSKIP("runs for as many minutes as OPENSPEAK_SOAK_MINUTES says, at least 3");
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        QTRY_VERIFY_WITH_TIMEOUT(a.connection().voiceReady() && b.connection().voiceReady(), 10000);
        QTRY_VERIFY(a.item(QStringLiteral("Ben")));

        // Stand-ins for sound cards: a tone in, the mix out, 10 ms at a time.
        const auto card = [](AudioEngine& engine, float hz) {
            return std::jthread{[&engine, hz](const std::stop_token& stop) {
                std::vector<float> in(kSampleRate / 100), out(kSampleRate / 50);
                std::size_t n = 0;
                auto next = std::chrono::steady_clock::now();
                while (!stop.stop_requested()) {
                    for (auto& sample : in)
                        sample = 0.3f * std::sin(2 * std::numbers::pi_v<float> * hz * static_cast<float>(n++ % kSampleRate) /
                                                 kSampleRate);
                    engine.capture(in);
                    engine.renderStereo(out);
                    next += std::chrono::milliseconds{10};
                    std::this_thread::sleep_until(next);
                }
            }};
        };
        auto cardA = card(a.audio().engine(), 440);
        auto cardB = card(b.audio().engine(), 660);

        QTemporaryDir folder;
        const auto source = folder.filePath(QStringLiteral("file.bin"));
        {
            QFile file{source};
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray(1024 * 1024, 'x'));
        }
        int received = 0, offers = 0;
        connect(&b.connection(), &Connection::fileOffered, this, [&](const FileOffer& offer) {
            if (offer.from != b.connection().server().ownSessionId)
                b.connection().acceptFile(offer.offerId, folder.filePath(QStringLiteral("in-%1.bin").arg(++offers)));
        });
        connect(&b.connection(), &Connection::transfersChanged, this, [&] {
            for (const auto& t : b.connection().transfers())
                if (t.status == Transfer::Status::Done && QFile::remove(t.path))
                    ++received;
        });

        QImage desk{1280, 720, QImage::Format_ARGB32};
        int second = 0;
        QTimer clock;
        connect(&clock, &QTimer::timeout, this, [&] {
            ++second;
            // Chat and offered files share an allowance of one a second. Writing every second
            // would use it up, as timers may fire a little early, and refuse the files.
            if (second % 5 == 0)
                a.connection().writeToChannel(QStringLiteral("tick %1").arg(second));
            // Files and the screen in the first 40 seconds of every minute, moving afterwards.
            if (second % 60 == 45)
                b.connection().join(2);
            if (second % 60 == 55)
                b.connection().join(1);
            if (second % 60 == 10)
                a.findChild<Chat*>()->sendFiles({source});
            if (second % 60 == 20) {
                a.connection().startSharing({});
                for (const auto& [id, user] : b.connection().server().users)
                    if (user.nickname == "Anna")
                        b.connection().watch(id);
            }
            if (second % 60 > 20 && second % 60 < 40) {
                desk.fill(QColor::fromHsv(second * 7 % 360, 200, 200));
                a.connection().screen().submit(desk.constBits(), static_cast<std::size_t>(desk.bytesPerLine()),
                                               desk.width(), desk.height());
            }
            if (second % 60 == 40) {
                b.connection().stopWatching();
                a.connection().stopSharing();
            }
            if (second % 60 == 50) {
                a.connection().clearTransfers();
                b.connection().clearTransfers();
            }
        });
        clock.start(1000);

        struct Usage {
            qint64 memory = 0, handles = 0, gui = 0;
        };
        const auto usage = [] {
            Usage u;
#ifdef Q_OS_WIN
            PROCESS_MEMORY_COUNTERS_EX counters{};
            counters.cb = sizeof counters;
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                 sizeof counters);
            u.memory = static_cast<qint64>(counters.PrivateUsage) / (1024 * 1024);
            DWORD handles = 0;
            GetProcessHandleCount(GetCurrentProcess(), &handles);
            u.handles = handles;
            u.gui = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) +
                    GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
#endif
            return u;
        };
        Usage settled;
        for (int minute = 1; minute <= minutes; ++minute) {
            QTest::qWait(60000);
            const auto now = usage();
            // The first minutes fill caches and pools.
            if (minute == 2)
                settled = now;
            const auto heard = [](Window& w) { return w.audio().engine().speakers().size(); };
            qInfo("minute %d: %lld MB, %lld handles, %lld GUI objects; %d files arrived; hearing %zu and %zu",
                  minute, now.memory, now.handles, now.gui, received, heard(a), heard(b));
            QCOMPARE(a.connection().state(), Connection::State::Online);
            QCOMPARE(b.connection().state(), Connection::State::Online);
        }
        clock.stop();
        const auto end = usage();
        QVERIFY2(end.memory - settled.memory < 100, "memory keeps growing");
        QVERIFY2(end.handles - settled.handles < 300, "handles keep growing");
        QVERIFY2(end.gui - settled.gui < 200, "GUI objects keep growing");
        QVERIFY(received >= minutes - 2);
    }

    /// A crowd that arrives, moves and leaves at once keeps the window responsive and right.
    void manyPeopleComeAndGo() {
        Window w;
        w.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);

        // How long the window could not react, at most.
        qint64 longest = 0;
        QElapsedTimer tick;
        tick.start();
        QTimer probe;
        connect(&probe, &QTimer::timeout, this, [&] { longest = std::max(longest, tick.restart()); });
        probe.start(10);

        constexpr int kCrowd = 50;
        AudioEngine engine{AudioEngine::Config{}};
        SessionListener quiet;
        const auto url = QStringLiteral("ws://127.0.0.1:%1/ws").arg(port_).toStdString();
        std::vector<std::unique_ptr<Session>> crowd;
        QElapsedTimer took;
        took.start();
        for (int i = 0; i < kCrowd; ++i)
            crowd.push_back(std::make_unique<Session>(
                Session::Config{url, "guest" + std::to_string(kCrowd - 1 - i), "pw", false, {},
                                Profile::create("guest")},
                engine, quiet));
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().server().users.size(), std::size_t{kCrowd + 1}, 30000);
        QTRY_COMPARE(w.tree().count(QStringLiteral("guest")), kCrowd);
        const auto arrived = took.restart();

        for (const auto& session : crowd)
            session->join(2);
        QTRY_VERIFY_WITH_TIMEOUT(w.tree().startsWith(QStringLiteral("Lobby: Anna (you) | Talk: ")) &&
                                     w.tree().count(QStringLiteral("guest")) == kCrowd,
                                 20000);
        const auto moved = took.restart();
        // Listed by name, with numbers in their natural order, not by arrival.
        QStringList byName;
        for (int i = 0; i < kCrowd; ++i)
            byName << QStringLiteral("guest%1").arg(i);
        QTRY_COMPARE(w.tree(), QStringLiteral("Lobby: Anna (you) | Talk: ") + byName.join(QStringLiteral(", ")));

        crowd.clear();
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().server().users.size(), std::size_t{1}, 20000);
        QTRY_COMPARE(w.tree(), QStringLiteral("Lobby: Anna (you) | Talk: "));
        qInfo("%d people arrived in %lld ms, moved in %lld ms, left in %lld ms; the window stood still for %lld ms "
              "at most",
              kCrowd, arrived, moved, took.elapsed(), longest);
        QVERIFY2(longest < 500, "the window did not react for too long");
    }

    /// Like a network that stops answering, or a computer that sleeps: nothing is closed.
    void comesBackAfterSilence() {
#ifndef Q_OS_WIN
        QSKIP("freezes the server with a function of Windows");
#else
        if (!qEnvironmentVariableIsSet("OPENSPEAK_SLOW_TESTS"))
            QSKIP("takes a minute or two, see OPENSPEAK_SLOW_TESTS");
        Window w;
        w.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);
        w.connection().join(2);
        QTRY_VERIFY(w.tree().contains(QStringLiteral("Talk: Anna")));

        // A debugger that never lets the server go on freezes all of it.
        const auto pid = static_cast<DWORD>(server_.processId());
        QVERIFY(DebugActiveProcess(pid));
        DebugSetProcessKillOnExit(FALSE);
        QElapsedTimer silence;
        silence.start();
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Reconnecting, 90000);
        qInfo("noticed the silence after %lld s", silence.elapsed() / 1000);
        QTest::qWait(5000);
        QVERIFY(DebugActiveProcessStop(pid));
        QElapsedTimer back;
        back.start();
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().state() == Connection::State::Online && w.connection().voiceReady(),
                                 90000);
        qInfo("back after %lld s", back.elapsed() / 1000);
        QTRY_VERIFY(w.tree().contains(QStringLiteral("Talk: Anna")));
        QCOMPARE(w.tree().count(QStringLiteral("Anna")), 1);
#endif
    }

    void volumesStayAfterReconnecting() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        for (auto* w : {&a, &b})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        QTRY_VERIFY(b.item(QStringLiteral("Anna")));
        a.audio().engine().setGate({.mode = TransmitMode::Continuous});
        a.audio().engine().setProcessing({false, false, false});
        auto quiet = b.settings();
        quiet.soundPercent = 0;
        b.sounds().apply(quiet);
        // Whether Ben hears Anna speak.
        const auto heard = [&a, &b](int blocks) {
            bool result = false;
            std::vector<float> block(kSampleRate / 100);
            for (int i = 0; i < blocks; ++i) {
                for (std::size_t s = 0; s < block.size(); ++s)
                    block[s] = s / 50 % 2 == 0 ? 0.3f : -0.3f;
                a.audio().engine().capture(block);
                b.audio().engine().render(block);
                result = result || levelDb(block) > -40;
                QTest::qWait(10);
            }
            return result;
        };
        // Whether "Mute for me" is ticked in Ben's menu for Anna; with `click`, it is clicked after.
        const auto muteEntry = [&b](bool click) {
            QMenu menu;
            b.findChild<ServerPage*>()->fillMenu(menu, b.item(QStringLiteral("Anna")));
            for (auto* action : menu.actions())
                if (action->text() == QCoreApplication::translate("openspeak::app::ServerPage", "Mute for me")) {
                    const bool checked = action->isCheckable() && action->isChecked();
                    if (click)
                        action->trigger();
                    return checked;
                }
            qFatal("no menu entry to mute");
            return false;
        };
        const auto anna = [&b]() -> const User& {
            for (const auto& [id, user] : b.connection().server().users)
                if (user.nickname == "Anna")
                    return user;
            qFatal("no Anna");
            std::abort();
        };
        std::vector<float> away(kSampleRate / 100);
        for (int i = 0; i < 100; ++i)
            b.audio().engine().render(away);
        QVERIFY(heard(40));

        // Muted for Ben alone, and quieter.
        QVERIFY(!muteEntry(true));
        b.connection().setVolumeOf(anna(), 50);
        QVERIFY(b.connection().mutedForMe(anna()));
        heard(20);
        QVERIFY2(!heard(40), "Ben still hears Anna");
        QCOMPARE(b.item(QStringLiteral("Anna"))->data(0, Qt::AccessibleDescriptionRole).toString(),
                 QCoreApplication::translate("openspeak::app::ServerPage", "muted for you"));

        // After the connection was lost, with new session ids, it is still so. This server has no
        // database, so Anna's key is another one now: the name is remembered as well.
        stopServer();
        QTRY_COMPARE_WITH_TIMEOUT(b.connection().state(), Connection::State::Reconnecting, 15000);
        startServer();
        for (auto* w : {&a, &b})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 30000);
        QTRY_VERIFY(b.item(QStringLiteral("Anna")));
        QVERIFY(b.connection().mutedForMe(anna()));
        QCOMPARE(b.connection().volumeOf(anna()), 50);
        QVERIFY(muteEntry(false));
        QVERIFY2(!heard(40), "Ben hears Anna again after reconnecting");
        QVERIFY(QSettings{}.childGroups().contains(QStringLiteral("userVolumes")));

        QVERIFY(muteEntry(true));
        QVERIFY(!b.connection().mutedForMe(anna()));
        // What waited while muted is played first.
        QVERIFY2(heard(150), "Ben does not hear Anna after unmuting");
    }

    void comesBackAfterAnInterruption() {
        Window w;
        w.login(port_, QStringLiteral("Anna"));
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 10000);
        w.connection().join(2);
        w.connection().setMuted(true);
        QTRY_VERIFY(w.tree().contains(QStringLiteral("Talk: Anna")));

        stopServer();
        QTRY_COMPARE_WITH_TIMEOUT(w.connection().state(), Connection::State::Reconnecting, 15000);
        QVERIFY(!w.get<QLabel>("status")->text().isEmpty());
        QTRY_VERIFY(w.get<QLabel>("status")->width() >= w.get<QLabel>("status")->sizeHint().width());
        for (const auto* name : {"microphone", "sound"}) {
            const auto* button = w.get<QPushButton>(name);
            QTRY_VERIFY2(button->width() >= button->sizeHint().width(), name);
        }
        picture(w, QStringLiteral("5-reconnecting"));
        // The key works meanwhile, or the microphone would be on afterwards.
        Q_EMIT w.audio().muteKeyPressed();
        QVERIFY(!w.connection().muted());
        Q_EMIT w.audio().muteKeyPressed();
        QVERIFY(w.connection().muted());
        startServer();
        QTRY_VERIFY_WITH_TIMEOUT(w.connection().voiceReady(), 30000);
        QTRY_VERIFY(w.tree().contains(QStringLiteral("Talk: Anna")));
        QTRY_VERIFY(w.connection().self()->muted);
    }

    void accountsHaveRights() {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto database = QStringLiteral("sqlite://") + folder.filePath(QStringLiteral("test.db"));
        QVERIFY(addAdmin(database));
        QProcess createBot;
        createBot.start(serverProgram(), {"--database-url", database, "--channel", "Lobby", "--channel", "Talk",
                                          "account", "bot", "Helper"});
        QVERIFY(createBot.waitForFinished() && createBot.exitCode() == 0);
        const auto botKey = createBot.readAllStandardOutput().trimmed().split('\n').last().trimmed();
        QVERIFY(botKey.startsWith("osbot_"));
        stopServer();
        startServer(database);

        Window chef, anna, guest;
        // The name of an account belongs to it.
        guest.login(port_, QStringLiteral("admin"));
        QTRY_COMPARE_WITH_TIMEOUT(guest.connection().state(), Connection::State::Offline, 10000);
        QVERIFY(guest.error().contains(u"somebody else") || guest.error().contains(u"jemand anderem"));
        picture(guest, QStringLiteral("7-account-required"));
        guest.login(port_, QStringLiteral("Gast"));
        chef.login(port_, QStringLiteral("Chef"));
        anna.login(port_, QStringLiteral("Anna"));
        for (auto* w : {&chef, &anna, &guest})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        const auto who = [](Window& w, const char* nickname) {
            for (const auto& [id, user] : w.connection().server().users)
                if (user.nickname == nickname)
                    return user;
            return User{};
        };
        // Every profile is known by its fingerprint.
        QVERIFY(who(chef, "Anna").accountId && who(chef, "Anna").fingerprint.size() == 19);
        QVERIFY(who(anna, "Chef").fingerprint != who(anna, "Anna").fingerprint);

        // The admin gives the profile of Chef the rights of an admin, in the web interface.
        Api api{.port = port_};
        QVERIFY(api.login());

        // A channel gets a picture, then another one, and loses it. Everybody sees it at once.
        const auto setIcon = [&](const QColor& color) {
            QImage picture{64, 64, QImage::Format_ARGB32};
            picture.fill(color);
            QBuffer file;
            file.open(QIODevice::WriteOnly);
            picture.save(&file, "PNG");
            api("PUT", QStringLiteral("/channels/2/icon"), "{\"png\": \"" + file.data().toBase64() + "\"}");
        };
        const auto shown = [](Window& w) {
            const auto image = w.item(QStringLiteral("Talk"))->icon(0).pixmap(16, 16).toImage();
            return image.pixelColor(image.width() / 2, 1);
        };
        const auto usual = shown(guest);
        setIcon(Qt::red);
        QTRY_COMPARE(shown(guest), QColor{Qt::red});
        picture(guest, QStringLiteral("7-channel-icon"));
        setIcon(Qt::blue);
        QTRY_COMPARE(shown(guest), QColor{Qt::blue});
        // Known from before, as the server sends it only once.
        setIcon(Qt::red);
        QTRY_COMPARE(shown(guest), QColor{Qt::red});
        {
            Window later;
            later.login(port_, QStringLiteral("Spät"));
            QTRY_VERIFY_WITH_TIMEOUT(later.item(QStringLiteral("Talk")), 10000);
            QTRY_COMPARE(shown(later), QColor{Qt::red});
        }
        api("DELETE", QStringLiteral("/channels/2/icon"));
        QTRY_COMPARE(shown(guest), usual);
        int chefAccount = 0, adminGroup = 0;
        for (const auto& entry : api("GET", QStringLiteral("/accounts")).array())
            if (entry[u"fingerprint"].toString().toStdString() == who(anna, "Chef").fingerprint)
                chefAccount = entry[u"id"].toInt();
        for (const auto& entry : api("GET", QStringLiteral("/groups")).array())
            if (entry[u"name"].toString() == u"Admin")
                adminGroup = entry[u"id"].toInt();
        QVERIFY(chefAccount && adminGroup);
        api("PUT", QStringLiteral("/accounts/%1/groups/%2").arg(chefAccount).arg(adminGroup));
        QTRY_VERIFY(chef.connection().can(permission::kKick, 1));
        // Speaking with priority is offered to those who may, admins among them.
        QTRY_VERIFY(!chef.get<QPushButton>("priority")->isHidden());
        QVERIFY(anna.get<QPushButton>("priority")->isHidden());
        // It comes and goes with the permission, whatever the buttons look like.
        for (const bool texts : {false, true}) {
            anna.findChild<ServerPage*>()->setButtonTexts(texts);
            QVERIFY(anna.get<QPushButton>("priority")->isHidden());
            api("PUT", QStringLiteral("/rules"),
                json("{'subject': {'kind': 'everyone'}, 'channel_id': null, 'permission': 'priority_speaker', 'allow': true}"));
            QTRY_VERIFY(!anna.get<QPushButton>("priority")->isHidden());
            api("PUT", QStringLiteral("/rules"),
                json("{'subject': {'kind': 'everyone'}, 'channel_id': null, 'permission': 'priority_speaker', 'allow': null}"));
            QTRY_VERIFY(anna.get<QPushButton>("priority")->isHidden());
        }

        // A new limit for shared screens reaches everybody at once.
        QCOMPARE(anna.connection().server().maxScreenKbps, 12000);
        api("PATCH", QStringLiteral("/server"), json("{'max_screen_kbps': 20000}"));
        QTRY_COMPARE(anna.connection().server().maxScreenKbps, 20000);

        // So does a new name, in the window and its title.
        api("PATCH", QStringLiteral("/server"), json("{'name': 'Kellerbande'}"));
        QTRY_COMPARE(anna.windowTitle(), QStringLiteral("Kellerbande – OpenSpeak"));
        QCOMPARE(QString::fromStdString(anna.connection().server().serverName), QStringLiteral("Kellerbande"));
        // The list of servers shows the new name next to the address, and keeps it.
        const auto listed = QStringLiteral("Kellerbande (127.0.0.1:%1)").arg(port_);
        QTRY_COMPARE(anna.get<QListWidget>("servers")->item(0)->text(), listed);
        QCOMPARE(Settings::load().servers[0].title(), listed);

        // A bot that is not connected writes through the HTTP API, like a script would.
        QNetworkRequest request{QUrl{QStringLiteral("http://127.0.0.1:%1/api/v1/messages").arg(port_)}};
        request.setRawHeader("Authorization", "Bot " + botKey);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        auto* reply = api.network.post(request, json("{'channel_id': %1, 'text': 'deployed'}")
                                                    .replace("%1", QByteArray::number(chef.connection().self()->channelId)));
        QTRY_VERIFY(reply->isFinished());
        QVERIFY2(reply->error() == QNetworkReply::NoError, qPrintable(reply->errorString()));
        QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 204);
        QTRY_VERIFY(chatText(anna.get<QTextBrowser>("log")).contains(QStringLiteral("Helper (bot): deployed")) ||
                    chatText(anna.get<QTextBrowser>("log")).contains(QStringLiteral("Helper (Bot): deployed")));
        reply->deleteLater();

        // Everybody is offered what they may do, and nothing else.
        QTRY_VERIFY(chef.item(QStringLiteral("Anna")) && guest.item(QStringLiteral("Anna")));
        QCOMPARE(guest.menu(QStringLiteral("Anna")).size(), 3);
        QCOMPARE(guest.menu(QStringLiteral("Talk")).size(), 5);
        QCOMPARE(chef.menu(QStringLiteral("Anna")).size(), 7);
        QCOMPARE(chef.menu(QStringLiteral("Talk")).size(), 6);
        QCOMPARE(chef.menu(QStringLiteral("Lobby")).size(), 5);

        const auto create = QCoreApplication::translate("openspeak::app::ServerPage", "Create channel…");
        guest.choose(QStringLiteral("Lobby"), create, "8-create-channel", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("Ecke & Co"));
        });
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Ecke & Co: Gast")));
        chef.connection().createChannel(QStringLiteral("Spiele"), false);
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Spiele: ")));
        // Dragging somebody onto a channel moves them, for whoever may.
        QVERIFY(!guest.drop(who(guest, "Gast").sessionId, QStringLiteral("Talk")));
        QVERIFY(anna.item(QStringLiteral("Gast")) && chef.item(QStringLiteral("Gast")));
        QVERIFY(!(anna.item(QStringLiteral("Gast"))->flags() & Qt::ItemIsDragEnabled));
        QVERIFY(chef.item(QStringLiteral("Gast"))->flags() & Qt::ItemIsDragEnabled);
        QVERIFY(chef.drop(who(chef, "Gast").sessionId, QStringLiteral("Talk")));
        QTRY_VERIFY(guest.connection().self()->channelId == 2);
        QTRY_VERIFY(!anna.tree().contains(QStringLiteral("Ecke & Co")));
        QVERIFY(!chef.drop(who(chef, "Gast").sessionId, QStringLiteral("Talk")));

        // Subchannels, of both kinds and of the same name as others.
        const auto inside = QCoreApplication::translate("openspeak::app::ServerPage", "Create subchannel…");
        chef.choose(QStringLiteral("Spiele"), inside, "13-create-subchannel", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("Schach"));
            dialog.findChild<QCheckBox*>()->setChecked(true);
        });
        QTRY_VERIFY(guest.tree().contains(QStringLiteral("Spiele/Schach: ")));
        guest.choose(QStringLiteral("Schach"), inside, "14-create-temporary", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("Talk"));
        });
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Spiele/Schach/Talk: Gast")));
        QCOMPARE(guest.menu(QStringLiteral("Schach")).size(), 5);
        // Whatever somebody has closed stays closed.
        anna.item(QStringLiteral("Schach"))->setExpanded(false);
        chef.connection().join(2);
        QTRY_VERIFY(anna.tree().contains(QStringLiteral("Talk: Chef")));
        QVERIFY(!anna.item(QStringLiteral("Schach"))->isExpanded());
        QVERIFY(anna.item(QStringLiteral("Spiele"))->isExpanded());
        picture(anna, QStringLiteral("15-subchannels"));
        picture(guest, QStringLiteral("16-subchannels"));
        chef.connection().move(who(chef, "Gast"), 2);
        QTRY_VERIFY(!anna.tree().contains(QStringLiteral("Schach/Talk")));

        // After the server has started again, the number of a session belongs to somebody else, who
        // must not be the one moderated. The right one is found under another number.
        auto stranger = who(chef, "Gast");
        stranger.fingerprint = "0000-0000-0000-0000";
        QCOMPARE(who(chef, "Gast").channelId, 2u);
        chef.connection().move(stranger, 1);
        QTest::qWait(300);
        QCOMPARE(who(chef, "Gast").channelId, 2u);
        auto renumbered = who(chef, "Gast");
        renumbered.sessionId += 1000;
        chef.connection().move(renumbered, 1);
        QTRY_COMPARE(who(chef, "Gast").channelId, 1u);
        chef.connection().move(who(chef, "Gast"), 2);
        QTRY_COMPARE(who(chef, "Gast").channelId, 2u);

        // The icon in the notification area says that others hear Anna only while they do.
        anna.audio().engine().setGate({.mode = TransmitMode::Continuous});
        anna.audio().engine().setProcessing({false, false, false});
        anna.speak(0.3f, 30);
        QCOMPARE(frameOf(anna.tray()), kGreen);
        chef.connection().muteUser(who(chef, "Anna"), true);
        QTRY_VERIFY(anna.connection().self()->silenced);
        anna.speak(0.3f, 60);
        QVERIFY(anna.audio().engine().transmitting());
        QCOMPARE(frameOf(anna.tray()), QColor{});
        chef.connection().muteUser(who(chef, "Anna"), false);
        QTRY_VERIFY(!anna.connection().self()->silenced);
        anna.speak(0.3f, 30);
        QCOMPARE(frameOf(anna.tray()), kGreen);

        // A channel only some may enter, and one where only some may speak.
        std::uint32_t games = 0;
        for (const auto& [id, channel] : chef.connection().server().channels)
            if (channel.name == "Spiele")
                games = id;
        QVERIFY(games != 0);
        api("PATCH", QStringLiteral("/channels/%1").arg(games), json("{'inherit': false}"));
        api("PUT", QStringLiteral("/rules"),
            json("{'subject': {'kind': 'everyone'}, 'channel_id': 1, 'permission': 'speak', 'allow': false}"));
        QTRY_VERIFY(!anna.connection().can(permission::kSpeak, 1));
        QVERIFY(!anna.get<QLabel>("status")->text().isEmpty());
        QCOMPARE(anna.menu(QStringLiteral("Spiele")).size(), 2);
        QTest::qWait(100);
        picture(anna, QStringLiteral("9-permissions"));
        anna.speak(0.3f, 60);
        QVERIFY(anna.audio().engine().transmitting());
        QCOMPARE(frameOf(anna.tray()), QColor{});

        // Everybody sees who is an administrator.
        const auto badges = [](Window& w, const char* name) {
            return w.item(QString::fromUtf8(name))->data(3, Qt::AccessibleTextRole).toString();
        };
        const auto administrator = QCoreApplication::translate("openspeak::app::ServerPage", "Administrator");
        QCOMPARE(badges(anna, "Chef"), administrator);
        QCOMPARE(badges(guest, "Anna"), QString{});
        auto* tree = anna.get<QTreeWidget>("tree");
        QVERIFY(!tree->isColumnHidden(3));

        // Groups have pictures, which stand next to their members. That of the group of
        // administrators replaces the usual symbol.
        const auto png = [](const QColor& color) {
            QImage square{64, 64, QImage::Format_ARGB32};
            square.fill(color);
            QBuffer file;
            file.open(QIODevice::WriteOnly);
            square.save(&file, "PNG");
            return QByteArray{"{\"png\": \"" + file.data().toBase64() + "\"}"};
        };
        const auto group = api("POST", QStringLiteral("/groups"), json("{'name': 'Raid <b>'}")).object()[u"id"].toInt();
        QVERIFY(group);
        const auto groupIcon = QStringLiteral("/groups/%1/icon");
        api("PUT", groupIcon.arg(group), png(Qt::magenta));
        api("PUT", QStringLiteral("/accounts/%1/groups/%2").arg(chefAccount).arg(group));
        QTRY_COMPARE(badges(anna, "Chef"), administrator + QStringLiteral(", Raid <b>"));
        {
            const auto shot = tree->viewport()->grab().toImage();
            const auto row = tree->visualItemRect(anna.item(QStringLiteral("Chef"))).center().y();
            const auto right = tree->header()->sectionViewportPosition(3) + tree->header()->sectionSize(3);
            const auto scale = shot.devicePixelRatio();
            QCOMPARE(shot.pixelColor(static_cast<int>((right - 15) * scale), static_cast<int>(row * scale)),
                     QColor{Qt::magenta});
        }
        picture(anna, QStringLiteral("9-groups"));
        api("PUT", groupIcon.arg(adminGroup), png(Qt::cyan));
        QTRY_COMPARE(badges(anna, "Chef"), QStringLiteral("Admin, Raid <b>"));
        {
            // Somebody who comes later sees them as well.
            Window later;
            later.login(port_, QStringLiteral("Spät"));
            QTRY_VERIFY_WITH_TIMEOUT(later.item(QStringLiteral("Chef")), 10000);
            QTRY_COMPARE(badges(later, "Chef"), QStringLiteral("Admin, Raid <b>"));
        }
        api("DELETE", groupIcon.arg(adminGroup));
        api("DELETE", QStringLiteral("/groups/%1").arg(group));
        QTRY_COMPARE(badges(anna, "Chef"), administrator);

        // Muted by a moderator: everybody sees it, and Anna is told why nobody hears her.
        chef.connection().muteUser(who(chef, "Anna"), true);
        QTRY_VERIFY(anna.connection().self()->silenced);
        QTRY_VERIFY(guest.connection().server().users.at(who(guest, "Anna").sessionId).silenced);
        QVERIFY(anna.get<QLabel>("status")->text().contains(u"moderator", Qt::CaseInsensitive) ||
                anna.get<QLabel>("status")->text().contains(u"Moderation"));
        picture(anna, QStringLiteral("17-muted-by-moderator"));
        anna.connection().muteUser(who(anna, "Chef"), true);  // Not allowed: nothing happens.
        chef.connection().muteUser(who(chef, "Anna"), false);
        QTRY_VERIFY(!anna.connection().self()->silenced);
        QVERIFY(!chef.connection().self()->silenced);

        const auto ban = QCoreApplication::translate("openspeak::app::ServerPage", "Ban…");
        chef.choose(QStringLiteral("Gast"), ban, "10-ban", [](QDialog& dialog) {
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("too loud"));
            dialog.findChild<QComboBox*>()->setCurrentIndex(1);
        });
        // Being thrown out is final, unlike a lost connection.
        QTRY_COMPARE(guest.connection().state(), Connection::State::Offline);
        QVERIFY(guest.error().contains(QStringLiteral("too loud")));
        anna.connection().kick(who(anna, "Chef"), {});
        QTest::qWait(200);
        QCOMPARE(chef.connection().state(), Connection::State::Online);

        stopServer();
        startServer();
    }

    void severalPeopleAreMovedAtOnce() {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto database = QStringLiteral("sqlite://") + folder.filePath(QStringLiteral("test.db"));
        QVERIFY(addAdmin(database));
        stopServer();
        startServer(database);
        Api api{.port = port_};
        QVERIFY(api.login());
        {
            Window anna, ben, cleo, dora;
            anna.login(port_, QStringLiteral("Anna"));
            ben.login(port_, QStringLiteral("Ben"));
            cleo.login(port_, QStringLiteral("Cleo"));
            dora.login(port_, QStringLiteral("Dora"));
            for (auto* w : {&anna, &ben, &cleo, &dora})
                QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
            for (const auto* name : {"Ben", "Cleo", "Dora"})
                QTRY_VERIFY(anna.item(QLatin1StringView{name}));
            auto* tree = anna.get<QTreeWidget>("tree");
            const auto click = [&](const char* name, Qt::KeyboardModifiers keys) {
                const auto at = tree->visualItemRect(anna.item(QLatin1StringView{name})).center();
                QTest::mouseClick(tree->viewport(), Qt::LeftButton, keys, at);
            };
            const auto selected = [&] {
                QStringList names;
                for (const auto* item : tree->selectedItems())
                    names << item->text(0);
                names.sort();
                return names;
            };
            const auto dragged = [&] {
                return std::unique_ptr<QMimeData>{tree->model()->mimeData(tree->selectionModel()->selectedIndexes())};
            };
            const auto two = QStringList{QStringLiteral("Ben"), QStringLiteral("Cleo")};
            const auto lobby = QStringLiteral("Lobby"), talk = QStringLiteral("Talk");

            // Only for those who may move people.
            click("Ben", {});
            click("Cleo", Qt::ControlModifier);
            QCOMPARE(selected().size(), 1);
            api("PUT", QStringLiteral("/rules"),
                json("{'subject': {'kind': 'everyone'}, 'channel_id': null, 'permission': 'move_users', 'allow': true}"));
            QTRY_COMPARE(tree->selectionMode(), QAbstractItemView::ExtendedSelection);
            click("Ben", {});
            click("Cleo", Qt::ControlModifier);
            QCOMPARE(selected(), two);
            // Every change makes a new list, with the same people selected. The old entry is known by a mark, as
            // a new one may get the same address.
            constexpr int kMark = Qt::UserRole + 99;
            anna.item(QStringLiteral("Ben"))->setData(0, kMark, true);
            dora.connection().setMuted(true);
            QTRY_VERIFY(anna.connection().server().users.at(dora.connection().self()->sessionId).muted);
            QTRY_VERIFY(!anna.item(QStringLiteral("Ben"))->data(0, kMark).isValid());
            QCOMPARE(selected(), two);
            for (const auto theme : kThemes) {
                applyTheme(theme, QApplication::font());
                QTest::qWait(30);
                picture(anna, QStringLiteral("22-several-%1").arg(static_cast<int>(theme)));
            }
            applyTheme(Theme::System, QApplication::font());
            QTest::qWait(30);

            // Their menu is about all of them, that of somebody else is not.
            const auto entry = QCoreApplication::translate("openspeak::app::ServerPage", "Move %n people to", nullptr, 2);
            QCOMPARE(anna.menu(QStringLiteral("Ben")), QStringList{entry});
            QVERIFY(!anna.menu(QStringLiteral("Dora")).contains(entry));
            QMenu menu;
            anna.findChild<ServerPage*>()->fillMenu(menu, anna.item(QStringLiteral("Cleo")));
            for (auto* action : menu.actions().constFirst()->menu()->actions()) {
                QVERIFY(action->text() != lobby);  // They are there already.
                if (action->text() == talk)
                    action->trigger();
            }
            QTRY_VERIFY(ben.channel() == 2 && cleo.channel() == 2);
            QCOMPARE(dora.channel(), 1u);

            // Dragged together, only those go who are not there yet.
            QTRY_COMPARE(anna.tree().section(QStringLiteral(" | "), 1, 1), QStringLiteral("Talk: Ben, Cleo"));
            QCOMPARE(selected(), two);
            QVERIFY(!anna.drop(*dragged(), talk));
            click("Dora", Qt::ControlModifier);
            QCOMPARE(selected().size(), 3);
            QVERIFY(anna.drop(*dragged(), talk));
            QTRY_COMPARE(dora.channel(), 2u);
            QTRY_COMPARE(anna.tree().section(QStringLiteral(" | "), 1, 1), QStringLiteral("Talk: Ben, Cleo, Dora"));
            // A click selects a single one again, and with Shift all up to there.
            click("Ben", {});
            QCOMPARE(selected(), QStringList{QStringLiteral("Ben")});
            click("Dora", Qt::ShiftModifier);
            QCOMPARE(selected().size(), 3);
            QVERIFY(anna.drop(*dragged(), lobby));
            QTRY_VERIFY(ben.channel() == 1 && cleo.channel() == 1 && dora.channel() == 1);

            // More than the server takes at once arrive one after the other, instead of ending the connection.
            std::vector<User> many(210, *ben.connection().self());
            many.push_back(*cleo.connection().self());
            anna.connection().move(many, 2);
            QTRY_COMPARE(ben.channel(), 2u);
            QCOMPARE(cleo.channel(), 1u);
            QTRY_COMPARE_WITH_TIMEOUT(cleo.channel(), 2u, 20000);
            QCOMPARE(anna.connection().state(), Connection::State::Online);
        }
        stopServer();
        startServer();
    }

    void channelsOpenWithTheirPassword() {
        const auto text = [](const char* source) {
            return QCoreApplication::translate("openspeak::app::ServerPage", source);
        };
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto database = QStringLiteral("sqlite://") + folder.filePath(QStringLiteral("test.db"));
        QVERIFY(addAdmin(database));
        stopServer();
        startServer(database);
        Api api{.port = port_};
        QVERIFY(api.login());
        const auto clan = api("POST", QStringLiteral("/channels"), json("{'name': 'Clan'}")).object()[u"id"].toInt();
        api("POST", QStringLiteral("/channels"),
            json("{'name': 'Taktik', 'parent_id': %1}").replace("%1", QByteArray::number(clan)));
        const auto lock = [&](const char* password) {
            api("PUT", QStringLiteral("/channels/%1/access").arg(clan),
                json("{'access': 'restricted', 'password': '%1'}").replace("%1", password));
        };
        lock("sesame");
        api("PUT", QStringLiteral("/rules"),
            json("{'subject': {'kind': 'everyone'}, 'channel_id': null, 'permission': 'move_users', 'allow': true}"));

        const auto clanId = static_cast<std::uint32_t>(clan);
        const auto channelOf = [](Window& w) { return w.channel(); };
        const auto note = [](Window& w, const char* channel) { return w.note(channel); };
        const auto asked = [] { return qobject_cast<QDialog*>(QApplication::activeModalWidget()); };
        const auto first = text("Password"), wrong = text("The password is wrong."),
                   changed = text("The password has changed.");

        {
            Window anna, ben;
            anna.login(port_, QStringLiteral("Anna"));
            ben.login(port_, QStringLiteral("Ben"));
            for (auto* w : {&anna, &ben})
                QTRY_COMPARE_WITH_TIMEOUT(note(*w, "Clan"), text("password"), 10000);
            QCOMPARE(note(anna, "Taktik"), text("password"));
            QCOMPARE(anna.item(QStringLiteral("Clan"))->toolTip(0), text("Double-click to enter with the password"));
            QVERIFY(anna.menu(QStringLiteral("Clan")).contains(text("Join channel…")));
            // Nobody can be put where one could not go oneself.
            QTRY_VERIFY(anna.connection().can(permission::kMoveUsers));
            const auto benId = ben.connection().self()->sessionId;
            QTRY_VERIFY(anna.item(QStringLiteral("Ben")));
            QVERIFY(!anna.drop(benId, QStringLiteral("Clan")));
            for (const auto theme : kThemes) {
                applyTheme(theme, QApplication::font());
                QTest::qWait(30);
                picture(anna, QStringLiteral("18-locked-%1").arg(static_cast<int>(theme)));
            }
            applyTheme(Theme::System, QApplication::font());

            // Closing the question changes nothing.
            QCOMPARE(anna.enter("Clan", {}, false), QStringList{first});
            QCOMPARE(channelOf(anna), 1u);
            // The channel inside opens with the same password, and that one with it. Spaces come
            // along with what is pasted.
            QCOMPARE(anna.enter("Taktik", {QStringLiteral("Sesame"), QStringLiteral(" sesame ")}, true),
                     (QStringList{first, wrong}));
            QCOMPARE(note(anna, "Taktik"), text("you are here") + QStringLiteral(" · 1"));
            QCOMPARE(note(anna, "Clan"), QString{});
            QCOMPARE(anna.item(QStringLiteral("Clan"))->toolTip(0), text("This channel has a password"));
            QVERIFY(anna.menu(QStringLiteral("Clan")).contains(text("Join channel")));
            QCOMPARE(anna.enter("Clan", {}, false), QStringList{});
            QCOMPARE(channelOf(anna), clanId);
            picture(anna, QStringLiteral("18-entered"));

            // Now others can be pulled in, who need no password but do not know it either.
            QVERIFY(anna.drop(benId, QStringLiteral("Clan")));
            QTRY_COMPARE(channelOf(ben), clanId);
            QTRY_COMPARE(note(ben, "Clan"), text("you are here") + QStringLiteral(" · 2"));
            ben.connection().join(1);
            QTRY_COMPARE(note(ben, "Clan"), text("password") + QStringLiteral(" · 1"));
            // If that happens while he is asked for it, the question goes away.
            bool wasAsked = false, stillAsked = false;
            QTest::qWait(0);
            QTimer::singleShot(200, &anna, [&] {
                wasAsked = asked();
                anna.connection().move(*ben.connection().self(), clanId);
            });
            QTimer::singleShot(3000, &ben, [&] {
                if (auto* dialog = asked()) {
                    stillAsked = true;
                    dialog->reject();
                }
            });
            Q_EMIT ben.get<QTreeWidget>("tree")->itemActivated(ben.item(QStringLiteral("Clan")), 0);
            QTRY_COMPARE(channelOf(ben), clanId);
            QTRY_VERIFY(!asked());
            QVERIFY(wasAsked && !stillAsked);

            // It is kept encrypted, and after the connection was lost nobody is asked again.
            const auto& kept = anna.settings().servers.first();
            QCOMPARE(kept.channelPasswords.size(), canProtect() ? 2u : 0u);
            if (canProtect()) {
                const auto sealed = kept.channelPasswords.at(clanId);
                QVERIFY(!sealed.contains("sesame"));
                QCOMPARE(unprotect(sealed), QByteArray{"sesame"});
            }
            QVERIFY(kept.channel == clanId);
            QVERIFY(ben.settings().servers.first().channelPasswords.empty());
            stopServer();
            QTRY_COMPARE_WITH_TIMEOUT(anna.connection().state(), Connection::State::Reconnecting, 10000);
            startServer(database);
            QTRY_VERIFY_WITH_TIMEOUT(anna.connection().state() == Connection::State::Online && channelOf(anna) == clanId, 30000);
            // Ben was in it, but never knew the password.
            QTRY_COMPARE_WITH_TIMEOUT(ben.connection().state(), Connection::State::Online, 30000);
            QTRY_VERIFY(chatText(ben.get<QTextBrowser>("log")).contains(
                Connection::tr("The channel “%1” needs a password. Double-click it to enter.").arg(QStringLiteral("Clan"))));
            QCOMPARE(channelOf(ben), 1u);
            QVERIFY(!asked());
            // Both windows of this test have the same place for their settings.
            ben.connection().close();
            anna.settings().save();
        }
        if (canProtect()) {
            // The next time OpenSpeak runs, the password is still known, but only for this server.
            Window anna;
            anna.login(port_, QStringLiteral("Anna2"));
            QTRY_COMPARE_WITH_TIMEOUT(channelOf(anna), clanId, 10000);
            anna.login({QStringLiteral("localhost:%1").arg(port_), false, {}}, QStringLiteral("Anna2"), QStringLiteral("pw"));
            // The tree follows a moment later, and still shows the server before.
            QTRY_VERIFY_WITH_TIMEOUT(anna.connection().needsPassword(clanId), 10000);
            QTRY_COMPARE(note(anna, "Clan"), text("password"));
            anna.login(port_, QStringLiteral("Anna2"));
            QTRY_COMPARE_WITH_TIMEOUT(channelOf(anna), clanId, 10000);

            // A new password throws nobody out. Whoever comes back is told, and asked when they want to go in.
            QVERIFY(api.login());
            lock("tahini");
            QTRY_VERIFY(!anna.connection().can(permission::kJoin, clanId));
            QTRY_COMPARE(note(anna, "Clan"), text("you are here") + QStringLiteral(" · 1"));
            anna.connection().close();
            anna.login(port_, QStringLiteral("Anna2"));
            QTRY_VERIFY_WITH_TIMEOUT(chatText(anna.get<QTextBrowser>("log")).contains(
                Connection::tr("The channel “%1” has another password now. Double-click it to enter the new one.")
                    .arg(QStringLiteral("Clan"))), 10000);
            QCOMPARE(channelOf(anna), 1u);
            QVERIFY(!Settings::load().servers.first().channelPasswords.contains(clanId));
            // That of the channel inside is outdated as well, which shows once it is used.
            QCOMPARE(anna.enter("Taktik", {QStringLiteral("tahini")}, false), QStringList{changed});
            QVERIFY(channelOf(anna) != 1u);
            QVERIFY(Settings::load().servers.first().channelPasswords.empty());
            // Without the wish to keep it, it is known as long as OpenSpeak runs.
            anna.connection().join(1);
            // Otherwise she goes back to where she was, and the password opens this one as well.
            QTRY_COMPARE(channelOf(anna), 1u);
            anna.connection().close();
            anna.login(port_, QStringLiteral("Anna2"));
            QTRY_VERIFY_WITH_TIMEOUT(anna.connection().locked(clanId), 10000);
            QTRY_COMPARE(note(anna, "Clan"), text("password"));
            QCOMPARE(anna.enter("Clan", {}, false), QStringList{});
            QCOMPARE(channelOf(anna), clanId);
        }
        stopServer();
        startServer();
    }

    void temporaryChannelsHaveAPassword() {
        const auto text = [](const char* source) {
            return QCoreApplication::translate("openspeak::app::ServerPage", source);
        };
        Window anna, ben;
        anna.login(port_, QStringLiteral("Anna"));
        ben.login(port_, QStringLiteral("Ben"));
        for (auto* w : {&anna, &ben})
            QTRY_VERIFY_WITH_TIMEOUT(w->item(QStringLiteral("Lobby")) && w->connection().can(permission::kJoin), 10000);
        anna.choose(QStringLiteral("Lobby"), text("Create channel…"), "19-create-with-password", [](QDialog& dialog) {
            auto* password = dialog.findChild<QLineEdit*>("channelPassword");
            const auto* confirm = dialog.findChild<QDialogButtonBox*>()->buttons().first();
            QVERIFY(password->isVisibleTo(&dialog) && !confirm->isEnabled());
            dialog.findChild<QLineEdit*>()->setText(QStringLiteral("Zelt"));
            QVERIFY(confirm->isEnabled());
            password->setText(QStringLiteral("abc"));
            QVERIFY(!confirm->isEnabled());
            password->setText(QStringLiteral(" canvas "));
            QVERIFY(confirm->isEnabled());
        });
        QTRY_COMPARE(anna.note("Zelt"), text("you are here") + QStringLiteral(" · 1"));
        QTRY_COMPARE(ben.note("Zelt"), text("password") + QStringLiteral(" · 1"));
        const auto tent = anna.channel();
        QCOMPARE(ben.enter("Zelt", {QStringLiteral("Canvas"), QStringLiteral("canvas")}, false),
                 (QStringList{text("Password"), text("The password is wrong.")}));
        QCOMPARE(ben.titles.first(), text("Password of %1").arg(QStringLiteral("Zelt")));
        QCOMPARE(ben.channel(), tent);
        // Both know it from now on: whoever has chosen it, and whoever has entered it.
        for (auto* w : {&anna, &ben}) {
            w->connection().closeForTest({CloseReason::ServerClosed, {}, {}});
            QCOMPARE(w->connection().state(), Connection::State::Reconnecting);
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().state() == Connection::State::Online && w->channel() == tent, 15000);
        }
        QVERIFY(!QApplication::activeModalWidget());
        // The number of the channel may belong to another one the next time.
        QVERIFY(ben.settings().servers.first().channelPasswords.empty());
    }

    void channelsInsideHaveAnotherPassword() {
        const auto text = [](const char* source) {
            return QCoreApplication::translate("openspeak::app::ServerPage", source);
        };
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto database = QStringLiteral("sqlite://") + folder.filePath(QStringLiteral("test.db"));
        QVERIFY(addAdmin(database));
        stopServer();
        startServer(database);
        {
            Api api{.port = port_};
            QVERIFY(api.login());
            const auto clan = api("POST", QStringLiteral("/channels"), json("{'name': 'Clan'}")).object()[u"id"].toInt();
            const auto group = api("POST", QStringLiteral("/groups"), json("{'name': 'Clan'}")).object()[u"id"].toInt();
            const auto access = QStringLiteral("/channels/%1/access").arg(clan);
            const auto members = [&](const char* more) {
                return json("{'access': 'restricted', 'groups': [%1]%2}")
                    .replace("%1", QByteArray::number(group)).replace("%2", json(more));
            };
            api("PUT", access, members(""));
            Window anna, ben;
            anna.login(port_, QStringLiteral("Anna"));
            ben.login(port_, QStringLiteral("Ben"));
            for (auto* w : {&anna, &ben})
                QTRY_COMPARE_WITH_TIMEOUT(w->note("Clan"), text("no access"), 10000);
            api("PUT", QStringLiteral("/accounts/%1/groups/%2").arg(*anna.connection().self()->accountId).arg(group));
            QTRY_COMPARE(anna.note("Clan"), QString{});
            anna.connection().createChannel(QStringLiteral("Zelt"), true, clan, QStringLiteral("canvas"));
            QTRY_COMPARE(anna.note("Zelt"), text("you are here") + QStringLiteral(" · 1"));
            const auto tent = anna.channel();
            // Its password does not help those who may not even go where it is.
            QTRY_COMPARE(ben.note("Zelt"), text("no access") + QStringLiteral(" · 1"));
            QVERIFY(!ben.menu(QStringLiteral("Zelt")).join(u' ').contains(text("Join channel")));
            api("PUT", access, members(", 'password': 'sesame'"));
            QTRY_COMPARE(ben.note("Zelt"), text("password") + QStringLiteral(" · 1"));
            // One after the other is asked for, by its name.
            QCOMPARE(ben.enter("Zelt", {QStringLiteral("canvas"), QStringLiteral("sesame"), QStringLiteral("canvas")}, false),
                     (QStringList{text("Password"), text("The password is wrong."), text("Password")}));
            const auto title = text("Password of %1");
            QCOMPARE(ben.titles, (QStringList{title.arg(QStringLiteral("Clan")), title.arg(QStringLiteral("Clan")),
                                              title.arg(QStringLiteral("Zelt"))}));
            QCOMPARE(ben.channel(), tent);
            QCOMPARE(ben.note("Clan"), QString{});
            // Both are known when they come back: Ben needs two, Anna one.
            for (auto* w : {&ben, &anna}) {
                w->connection().closeForTest({CloseReason::ServerClosed, {}, {}});
                QTRY_VERIFY_WITH_TIMEOUT(w->connection().state() == Connection::State::Online && w->channel() == tent, 15000);
            }
            QVERIFY(!QApplication::activeModalWidget());
        }
        stopServer();
        startServer();
    }

    void settingsWindow() {
        Audio audio{false};
        Settings settings = Settings::load();
        SettingsDialog dialog{settings, audio};
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        QSignalSpy changed{&dialog, &SettingsDialog::changed};
        picture(dialog, QStringLiteral("6-settings"));
        QCOMPARE(dialog.findChild<QLabel*>(QStringLiteral("version"))->text(),
                 QStringLiteral("OpenSpeak " OPENSPEAK_VERSION));
        dialog.findChild<QCheckBox*>(QStringLiteral("echoCancellation"))->click();
        QCOMPARE(changed.size(), 1);
        QVERIFY(!changed.first().first().value<Settings>().processing.echoCancellation);

        QSignalSpy checkRequested{&dialog, &SettingsDialog::updateCheckRequested};
        dialog.findChild<QPushButton*>(QStringLiteral("checkNow"))->click();
        QCOMPARE(checkRequested.size(), 1);
        dialog.findChild<QCheckBox*>(QStringLiteral("checkUpdates"))->click();
        QVERIFY(!changed.last().first().value<Settings>().checkUpdates);
        QVERIFY(dialog.findChild<QPushButton*>(QStringLiteral("openLogs")));
        auto* lastCheck = dialog.findChild<QLabel*>(QStringLiteral("lastCheck"));
        const auto never = lastCheck->text();
        dialog.showLastCheck(QDateTime::currentDateTimeUtc());
        QVERIFY(lastCheck->text() != never);

        auto* theme = dialog.findChild<QComboBox*>(QStringLiteral("theme"));
        theme->setCurrentIndex(theme->findData(static_cast<int>(Theme::Black)));
        Q_EMIT theme->activated(theme->currentIndex());
        QCOMPARE(changed.last().first().value<Settings>().theme, Theme::Black);

        auto* buttons = dialog.findChild<QComboBox*>(QStringLiteral("buttons"));
        QVERIFY(buttons->currentData().toBool());
        buttons->setCurrentIndex(buttons->findData(false));
        const auto symbols = changed.last().first().value<Settings>();
        QVERIFY(!symbols.buttonTexts);
        symbols.save();
        QVERIFY(!Settings::load().buttonTexts);
        settings.save();
        QVERIFY(Settings::load().buttonTexts);
        auto* pages = dialog.findChild<QTabWidget*>();
        for (int i = 0; i < pages->count(); ++i)
            if (pages->widget(i)->isAncestorOf(buttons))
                pages->setCurrentIndex(i);
        QVERIFY(buttons->isVisible());
        picture(dialog, QStringLiteral("6-settings-window"));

        auto* slots = dialog.findChild<QComboBox*>(QStringLiteral("slots"));
        QCOMPARE(slots->currentData().toInt(), 12);
        slots->setCurrentIndex(slots->findData(8));
        Q_EMIT slots->activated(slots->currentIndex());
        const auto chosen = changed.last().first().value<Settings>();
        QCOMPARE(chosen.slots, 8);
        audio.apply(chosen);
        QCOMPARE(audio.engine().slots(), std::size_t{8});
    }

    void themes() {
        const auto font = QApplication::font();
        applyTheme(Theme::System, font);
        QVERIFY(!applyTheme(Theme::System, font));
        QVERIFY(applyTheme(Theme::Black, font));
        QVERIFY(QApplication::palette().color(QPalette::Window).lightness() < 40);
        QVERIFY(applyTheme(Theme::TealLight, font));
        QVERIFY(QApplication::palette().color(QPalette::Window).lightness() > 200);
        QVERIFY(applyTheme(Theme::System, font));
        QCOMPARE(QApplication::font(), font);

        // The colors of the system may change at any time, and an open window follows.
        Window w;
        const auto window = [] { return QApplication::palette().color(QPalette::Window).lightness(); };
        auto* hints = QGuiApplication::styleHints();
        const auto before = hints->colorScheme();
        hints->setColorScheme(Qt::ColorScheme::Dark);
#ifndef Q_OS_WIN
        if (hints->colorScheme() != Qt::ColorScheme::Dark)
            QSKIP("no desktop that has other colors");
#endif
        QTRY_VERIFY(window() < 80);
        QVERIFY(speakingColor().lightness() > 128);
        hints->setColorScheme(Qt::ColorScheme::Light);
        QTRY_VERIFY(window() > 200);
        QVERIFY(speakingColor().lightness() < 128);
        // One's own theme does not.
        applyTheme(Theme::NightBlue, font);
        const auto own = QApplication::palette().color(QPalette::Window);
        hints->setColorScheme(Qt::ColorScheme::Light);
        QTest::qWait(50);
        QCOMPARE(QApplication::palette().color(QPalette::Window), own);
        applyTheme(Theme::System, font);
        QTRY_COMPARE(hints->colorScheme(), before);
    }

    void channelsStandOutAndTellHowManyAreInThem() {
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        const auto note = [&](const char* channel) {
            return a.item(QLatin1StringView{channel})->data(0, Qt::UserRole + 2).toString();
        };
        QTRY_VERIFY(a.item(QStringLiteral("Lobby")));
        QTRY_COMPARE(note("Lobby"), QStringLiteral("you are here · 1"));
        QCOMPARE(note("Talk"), QString{});
        b.login(port_, QStringLiteral("Ben"));
        QTRY_COMPARE(note("Lobby"), QStringLiteral("you are here · 2"));
        QCOMPARE(a.item(QStringLiteral("Lobby"))->data(0, Qt::AccessibleDescriptionRole).toString(),
                 QStringLiteral("you are here, 2 in this channel"));
        b.connection().join(2);
        QTRY_COMPARE(note("Talk"), QStringLiteral("1"));
        QCOMPARE(note("Lobby"), QStringLiteral("you are here · 1"));
        // One sees it all the more when nobody in it is shown.
        a.item(QStringLiteral("Talk"))->setExpanded(false);
        QCOMPARE(note("Talk"), QStringLiteral("1"));
        a.item(QStringLiteral("Talk"))->setExpanded(true);

        const auto* tree = a.get<QTreeWidget>("tree");
        for (const auto theme : kThemes) {
            applyTheme(theme, QApplication::font());
            QTest::qWait(30);
            const auto shot = tree->viewport()->grab().toImage();
            const auto behind = [&](const QString& entry) {
                const int y = tree->visualItemRect(a.item(entry)).center().y();
                return shot.pixelColor(QPoint{tree->viewport()->width() / 2, y} * shot.devicePixelRatio());
            };
            const auto plain = shot.pixelColor(shot.width() / 2, shot.height() - 2);
            QVERIFY(behind(QStringLiteral("Talk")) != plain);
            QVERIFY(behind(QStringLiteral("Lobby")) != plain && behind(QStringLiteral("Lobby")) != behind(QStringLiteral("Talk")));
            QCOMPARE(behind(QStringLiteral("Ben")), plain);
        }
        applyTheme(Theme::System, QApplication::font());
        b.connection().close();
        QTRY_COMPARE(note("Talk"), QString{});
    }

    void closingAWindowEndsAllItsScreens() {
        Window a, b, c, d;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        c.login(port_, QStringLiteral("Carla"));
        d.login(port_, QStringLiteral("Dora"));
        for (auto* w : {&a, &b, &c, &d})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        if (d.connection().maxWatched() < 3)
            QSKIP("the server allows fewer screens");
        if (!d.settings().screensTogether)
            d.screenWindow().togetherRequested(true);
        for (auto* w : {&a, &b, &c}) {
            w->connection().startSharing({});
            QTRY_VERIFY(d.connection().mayWatch(*w->connection().self()));
            d.connection().watch(w->connection().self()->sessionId);
        }
        QCOMPARE(d.screenWindow().screens().size(), 3u);
        d.screenWindow().close();
        QVERIFY(d.connection().watching().empty());
        for (auto* w : {&a, &b, &c})
            QTRY_VERIFY(w->connection().watchers().empty());
        QVERIFY(!d.screenWindow().isVisible());
    }

    void encoderFollowsTheSettings() {
        // Windows' own H.264 encoder stands in for a graphics card.
        qputenv("OPENSPEAK_H264_SOFTWARE", "1");
        struct Reset {
            ~Reset() { qunsetenv("OPENSPEAK_H264_SOFTWARE"); }
        } reset;
        if (!ScreenEngine::canShowH264() || !H264Encoder::create(true))
            QSKIP("nothing encodes H.264 here");
        Window a, b;
        a.login(port_, QStringLiteral("Anna"));
        b.login(port_, QStringLiteral("Ben"));
        for (auto* w : {&a, &b})
            QTRY_VERIFY_WITH_TIMEOUT(w->connection().voiceReady(), 10000);
        a.connection().startSharing({});
        const auto anna = a.connection().self()->sessionId;
        QTRY_VERIFY(b.connection().mayWatch(*a.connection().self()));
        b.connection().watch(anna);
        QImage desk{640, 360, QImage::Format_RGB32};
        desk.fill(Qt::gray);
        const auto shown = [&](const char* text) {
            a.connection().screen().submit(desk.constBits(), static_cast<std::size_t>(desk.bytesPerLine()), desk.width(),
                                           desk.height());
            return a.get<QLabel>("shareCodec")->text() ==
                   QCoreApplication::translate("openspeak::app::ServerPage", text);
        };
        QTRY_VERIFY_WITH_TIMEOUT(shown("H.264 (graphics card)"), 15000);

        // Changed in the settings while sharing, it counts from the next picture on, both ways.
        const auto choose = [&](int index) {
            QTimer::singleShot(0, &a, [index] {
                auto* dialog = qobject_cast<SettingsDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->findChild<QComboBox*>(QStringLiteral("encoding"))->setCurrentIndex(index);
                dialog->accept();
            });
            Q_EMIT a.findChild<ServerPage*>()->settingsRequested();
        };
        // The webcam as well.
        a.connection().startCamera();
        QTRY_VERIFY(b.connection().mayWatchCamera(*a.connection().self()));
        b.connection().watchCameras(QStringLiteral("test"), {anna});
        const auto camera = [&](VideoCodec codec) {
            auto& engine = a.connection().camera();
            engine.submit(desk.constBits(), static_cast<std::size_t>(desk.bytesPerLine()), desk.width(), desk.height());
            return engine.stats().framesSent > 0 && engine.stats().codec == codec;
        };
        QTRY_VERIFY_WITH_TIMEOUT(camera(VideoCodec::H264), 15000);
        choose(1);
        QTRY_VERIFY_WITH_TIMEOUT(shown("VP9 (processor)"), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(camera(VideoCodec::Vp9), 15000);
        choose(0);
        QTRY_VERIFY_WITH_TIMEOUT(shown("H.264 (graphics card)"), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(b.connection().screen().codecOf(anna) == VideoCodec::H264, 15000);
    }

    void settingsBeforeConnecting() {
        const OpenedWindows windows;
        MainWindow window{false};
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        bool opened = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<SettingsDialog*>(QApplication::activeModalWidget());
            opened = dialog != nullptr;
            if (dialog)
                dialog->reject();
        });
        window.findChild<QPushButton*>(QStringLiteral("settings"))->click();
        QVERIFY(opened);
        // Nothing else flashed up.
        QCOMPARE(windows.names.join(u'\n'), QStringLiteral("openspeak::app::MainWindow “OpenSpeak”\n"
                                                           "openspeak::app::SettingsDialog “Settings”"));
    }

    void windowsWaitForTheirPicture() {
#ifdef Q_OS_WIN
        const auto covered = [](const QWidget& window) {
            DWORD reason = 0;
            return SUCCEEDED(DwmGetWindowAttribute(reinterpret_cast<HWND>(window.internalWinId()), DWMWA_CLOAKED,
                                                   &reason, sizeof reason)) &&
                   reason;
        };
        struct Painted : QWidget {
            int times = 0;
            void paintEvent(QPaintEvent*) override { ++times; }
        } window;
        window.show();
        QVERIFY(covered(window));
        QTRY_VERIFY(!covered(window));
        QVERIFY(window.times > 0);
        window.hide();
        window.show();
        QVERIFY(covered(window));
        QTRY_VERIFY(!covered(window));
        // Without anything to paint, it does not stay away for good.
        QWidget minimized;
        minimized.showMinimized();
        QTRY_VERIFY(!covered(minimized));
        // Closed before its turn comes.
        auto closed = std::make_unique<QWidget>();
        closed->show();
        closed.reset();
        QTest::qWait(50);
#endif
    }

    /// Windows shows a window before anything is painted in it. In a dark look that flashes up white.
    void windowsOpenPainted_data() {
        QTest::addColumn<int>("kind");
        QTest::newRow("settings") << 0;
        QTest::newRow("question") << 1;
        QTest::newRow("main window") << 2;
        QTest::newRow("menu") << 3;
    }

    void windowsOpenPainted() {
        if (!qEnvironmentVariableIsSet("OPENSPEAK_CAPTURE"))
            QSKIP("needs a desktop, see OPENSPEAK_CAPTURE");
#ifdef Q_OS_WIN
        if (const auto desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS))
            CloseDesktop(desktop);
        else
            QSKIP("this session is locked or disconnected");
        QFETCH(const int, kind);
        const auto font = QApplication::font();
        applyTheme(Theme::Black, font);
        const auto restore = qScopeGuard([&] { applyTheme(Theme::System, font); });
        // Behind the window, so that nothing else of the screen is looked at.
        QWidget behind{nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint};
        behind.setObjectName("behind");
        behind.setStyleSheet(QStringLiteral("#behind { background: #00ff00; }"));
        behind.resize(1100, 900);
        behind.show();
        QVERIFY(QTest::qWaitForWindowExposed(&behind));
        RECT area{};
        QVERIFY(GetWindowRect(reinterpret_cast<HWND>(behind.winId()), &area));
        QTest::qWait(300);

        Audio audio{false};
        std::unique_ptr<QWidget> window;
        if (kind == 0)
            window = std::make_unique<SettingsDialog>(Settings{}, audio, &behind);
        else if (kind == 1)
            window = std::make_unique<QMessageBox>(QMessageBox::Question, QStringLiteral("Test"),
                                                   QStringLiteral("A question of some length?\n\n\n\n\nReally?"),
                                                   QMessageBox::Yes | QMessageBox::No, &behind);
        else if (kind == 3) {
            auto menu = std::make_unique<QMenu>(&behind);
            for (int i = 0; i < 20; ++i)
                menu->addAction(QStringLiteral("An entry of the menu, long enough to be seen here"));
            menu->move(behind.geometry().center() - QPoint{150, 300});
            window = std::move(menu);
        } else {
            Settings settings;
            settings.theme = Theme::Black;
            settings.save();
            window = std::make_unique<MainWindow>(false);
            window->setWindowFlag(Qt::WindowStaysOnTopHint);
            window->move(behind.geometry().center() - window->rect().center());
        }
        struct Seen {
            qint64 at;
            int point;
            QColor color;
        };
        std::vector<Seen> seen;
        std::atomic<bool> stop = false;
        int looks = 0;
        QElapsedTimer time;
        time.start();
        std::thread watcher{[&] {
            const auto screen = GetDC(nullptr);
            constexpr int kWide = 160, kHigh = 100;
            const auto memory = CreateCompatibleDC(screen);
            BITMAPINFO info{};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), kWide, -kHigh, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
            void* bits = nullptr;
            const auto bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            const auto before = SelectObject(memory, bitmap);
            const QImage image{static_cast<const uchar*>(bits), kWide, kHigh, QImage::Format_RGB32};
            const QPoint points[]{{80, 50}, {5, 5}, {155, 95}};
            QColor last[std::size(points)];
            while (!stop) {
                BitBlt(memory, 0, 0, kWide, kHigh, screen, (area.left + area.right - kWide) / 2,
                       (area.top + area.bottom - kHigh) / 2, SRCCOPY);
                GdiFlush();
                ++looks;
                for (int i = 0; i < static_cast<int>(std::size(points)); ++i)
                    if (const auto color = image.pixelColor(points[i]); color != last[i]) {
                        seen.push_back({time.elapsed(), i, color});
                        last[i] = color;
                    }
            }
            SelectObject(memory, before);
            DeleteObject(bitmap);
            DeleteDC(memory);
            ReleaseDC(nullptr, screen);
        }};
        QTest::qWait(100);
        const auto shownAt = time.elapsed();
        window->show();
        const auto returnedAt = time.elapsed();
        // As if painting took long: what is on the screen before is seen for a moment otherwise, but not
        // reliably by this test.
        QTest::qSleep(200);
        QTest::qWait(700);
        stop = true;
        watcher.join();
        QStringList story;
        bool dark = false, white = false;
        for (const auto& s : seen) {
            story << QStringLiteral("%1 ms point %2 %3").arg(s.at).arg(s.point).arg(s.color.name());
            if (s.color.saturation() < 60) {
                dark |= s.color.lightness() < 60;
                white |= !dark && s.color.lightness() > 150;
            }
        }
        qInfo("show at %lld ms, returned at %lld ms, looked %d times: %s", shownAt, returnedAt, looks,
              qPrintable(story.join(QStringLiteral(", "))));
        QVERIFY(dark);
        QVERIFY(!white);
        QVERIFY(window->isActiveWindow() || kind == 3);
#endif
    }

    void microphoneIsTested() {
        using Test = AudioEngine::MicrophoneTest;
        Window w;
        auto& engine = w.audio().engine();
        SettingsDialog dialog{w.settings(), w.audio(), &w};
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        auto* button = dialog.findChild<QPushButton*>(QStringLiteral("microphoneTest"));
        auto* text = dialog.findChild<QLabel*>(QStringLiteral("microphoneTestText"));
        QVERIFY(button && text);
        const auto idle = button->text();
        picture(dialog, QStringLiteral("settings-microphone"));

        // No sound card is used here, so the test speaks and listens itself, faster than in life.
        const auto run = [&](float volume) {
            button->click();
            QCOMPARE(engine.microphoneTest(), Test::Recording);
            QVERIFY(button->text() != idle);
            std::vector<float> block(960);
            double phase = 0;
            QElapsedTimer time;
            time.start();
            while (engine.microphoneTest() == Test::Recording && time.elapsed() < 6000) {
                for (float& sample : block)
                    sample = volume * static_cast<float>(std::sin(phase += 2 * std::numbers::pi * 440 / 48000));
                engine.capture(block);
                QTest::qWait(1);
            }
            QCOMPARE(engine.microphoneTest(), Test::Playing);
            QTest::qWait(60);
            while (engine.microphoneTest() == Test::Playing && time.elapsed() < 12000)
                engine.render(block);
            QCOMPARE(engine.microphoneTest(), Test::Off);
            QTRY_COMPARE(button->text(), idle);
        };
        auto settings = w.settings();
        settings.processing = {false, false, false};
        w.audio().apply(settings);
        run(0.5f);
        QVERIFY2(text->text().contains(QStringLiteral("sound good")), qPrintable(text->text()));
        run(0.0f);
        QVERIFY2(text->text().contains(QStringLiteral("silent")), qPrintable(text->text()));
        run(0.003f);
        QVERIFY2(text->text().contains(QStringLiteral("too quiet")), qPrintable(text->text()));
        // By hand, and by closing the window.
        button->click();
        button->click();
        QCOMPARE(engine.microphoneTest(), Test::Off);
        {
            SettingsDialog other{w.settings(), w.audio(), &w};
            other.findChild<QPushButton*>(QStringLiteral("microphoneTest"))->click();
            QCOMPARE(engine.microphoneTest(), Test::Recording);
        }
        QCOMPARE(engine.microphoneTest(), Test::Off);
    }

    void settingsKeepWhatChangedMeanwhile() {
        Window w;
        const SavedServer added{QStringLiteral("New"), {QStringLiteral("new.example.org"), true, {}}, true, {}};
        QTimer::singleShot(0, &w, [&] {
            auto* dialog = qobject_cast<SettingsDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            // As when a connection comes up behind the dialog.
            Q_EMIT w.findChild<ConnectPage*>()->serversChanged({added});
            dialog->findChild<QComboBox*>(QStringLiteral("encoding"))->setCurrentIndex(1);
            dialog->accept();
        });
        w.get<QPushButton>("settings")->click();
        QVERIFY(!w.settings().screenHardware);
        QCOMPARE(w.settings().servers.size(), 1);
        QCOMPARE(w.settings().servers.first().name, added.name);
        QCOMPARE(Settings::load().servers.size(), 1);
    }

    void profilesAreExplainedInGerman() {
        QTranslator german;
        QVERIFY(german.load(QStringLiteral(":/i18n/openspeak_de.qm")));
        QCoreApplication::installTranslator(&german);
        QString title;
        QTimer::singleShot(0, this, [&] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                title = dialog->windowTitle();
                dialog->accept();
            }
        });
        const auto profile = ensureProfile(nullptr, QStringLiteral(" Alice "));
        QCoreApplication::removeTranslator(&german);
        QCOMPARE(title, QStringLiteral("Willkommen bei OpenSpeak"));
        QCOMPARE(profile.name, std::string{"Alice"});  // As typed, without asking again.
    }

    void unreadableProfilesAreKept() {
        QSettings store;
        const auto key = QStringLiteral("profile/secret");
        const auto before = store.value(key);
        const auto name = store.value(QStringLiteral("profile/name"));
        const auto foreign = QByteArray{"of somebody else"}.toBase64();
        store.setValue(key, foreign);
        QVERIFY(!loadProfile());
        const auto profile = Profile::create("Neu");
        QVERIFY(saveProfile(profile));
        QCOMPARE(loadProfile()->secret, profile.secret);
        store.beginGroup(QStringLiteral("profile"));
        QStringList kept;
        for (const auto& child : store.childKeys())
            if (child.startsWith(QStringLiteral("unreadable-"))) {
                kept << store.value(child).toString();
                store.remove(child);
            }
        store.endGroup();
        QCOMPARE(kept, QStringList{QString::fromLatin1(foreign)});
        store.setValue(key, before);
        store.setValue(QStringLiteral("profile/name"), name);
    }

    void logFileStartsOver() {
        QTemporaryDir folder;
        LogFile file{folder.path(), 400};
        file.write(log::Level::Warning, "two\nlines");
        const auto read = [](const QString& path) {
            QFile f{path};
            return f.open(QIODevice::ReadOnly | QIODevice::Text) ? QString::fromUtf8(f.readAll()) : QString{};
        };
        QVERIFY(read(file.path()).endsWith(QStringLiteral(" WARN  two lines\n")));

        for (int n = 0; n < 20; ++n)
            file.write(log::Level::Info, "line " + std::to_string(n) + " with some more text in it");
        const auto older = folder.filePath(QStringLiteral("openspeak.1.log"));
        QVERIFY(QFileInfo::exists(older));
        QVERIFY(QFileInfo{file.path()}.size() < 400);
        QVERIFY(read(older).size() + read(file.path()).size() > 400);
        QCOMPARE(QDir{folder.path()}.entryList(QDir::Files).size(), 2);
        // The last line may already have filled the file and made it start over.
        QVERIFY((read(older) + read(file.path())).contains(QStringLiteral(" INFO  line 19 with")));
    }

    void linksAreLoggedByServerOnly() {
        struct Lines {
            std::mutex mutex;
            std::string text;
        };
        const auto lines = std::make_shared<Lines>();
        log::setSink([lines](log::Level, std::string_view text) {
            const std::lock_guard lock{lines->mutex};
            lines->text.append(text).append("\n");
        });
        const auto stop = qScopeGuard([] { log::setSink({}); });
        const auto logged = [&] {
            const std::lock_guard lock{lines->mutex};
            return QString::fromStdString(lines->text);
        };

        Window a;
        // Closes the message about the first link, and declines to join the server of the second.
        QTimer answer;
        connect(&answer, &QTimer::timeout, &a, [&] {
            for (auto* box : a.findChildren<QMessageBox*>()) {
                if (!box->isVisible())
                    continue;
                if (auto* no = box->button(QMessageBox::No))
                    no->click();
                else if (auto* ok = box->button(QMessageBox::Ok))
                    ok->click();
            }
        });
        answer.start(50);

        QVERIFY(!a.openLink(QStringLiteral("openspeak://:secret@voice.example.org")));
        QVERIFY(logged().contains(QStringLiteral("link opened that does not lead to a server")));
        QVERIFY(!logged().contains(QStringLiteral("secret")));

        const QString key(43, u'A');
        QVERIFY(!a.openLink(QStringLiteral("openspeak://voice.example.org:1234#") + key));
        QVERIFY(logged().contains(QStringLiteral("link to voice.example.org:1234 opened")));
        QVERIFY(!logged().contains(key));
    }

    void crashReportsAreNewOnce() {
        QTemporaryDir folder;
        const auto now = QDateTime::currentDateTime();
        const auto report = [&](int n, int secondsAgo) {
            QFile f{folder.filePath(QStringLiteral("crash-%1.dmp").arg(n))};
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("x");
            f.flush();  // Written later, it would get the time of then.
            QVERIFY(f.setFileTime(now.addSecs(-secondsAgo), QFileDevice::FileModificationTime));
        };
        for (int n = 0; n < 7; ++n)
            report(n, 100 + n * 10);
        QFile log{folder.filePath(QStringLiteral("openspeak.log"))};
        QVERIFY(log.open(QIODevice::WriteOnly));
        log.close();

        QCOMPARE(newCrashReports(folder.path()).size(), 5);
        // Only the newest five are kept.
        QCOMPARE(QDir{folder.path()}.entryList({QStringLiteral("crash-*.dmp")}).size(), 5);
        QVERIFY(!QFileInfo::exists(folder.filePath(QStringLiteral("crash-6.dmp"))));
        QVERIFY(QFileInfo::exists(folder.filePath(QStringLiteral("openspeak.log"))));
        QVERIFY(newCrashReports(folder.path()).isEmpty());
        report(7, 0);
        QCOMPARE(newCrashReports(folder.path()), QStringList{folder.filePath(QStringLiteral("crash-7.dmp"))});
    }
};

int main(int argc, char** argv) {
    QApplication app{argc, argv};
    // Where the settings are kept. Several of these programs may run at once, with a name each.
    const auto name = qEnvironmentVariable("OPENSPEAK_TEST_NAME", QStringLiteral("OpenSpeakTest"));
    QApplication::setOrganizationName(name);
    QApplication::setApplicationName(name);
    QApplication::setApplicationVersion(QStringLiteral(OPENSPEAK_VERSION));
    // What the program logs, for finding out why a test failed.
    if (qEnvironmentVariableIsSet("OPENSPEAK_LOG"))
        log::setSink([](log::Level, std::string_view text) {
            std::fprintf(stderr, "log: %.*s\n", static_cast<int>(text.size()), text.data());
        });
    if (argc == 3 && std::string_view{argv[1]} == "--window")
        return showWindow(QString::fromLocal8Bit(argv[2]));
    if (serverProgram().isEmpty()) {
        std::puts("openspeak-server not found, build it in release mode first");
        return 77;
    }
    QTranslator texts;
    const auto language = qEnvironmentVariable("OPENSPEAK_LANGUAGE", "en");
    if (texts.load(QStringLiteral(":/i18n/openspeak_%1.qm").arg(language)))
        QApplication::installTranslator(&texts);
    if (const auto colors = qEnvironmentVariable("OPENSPEAK_COLORS"); !colors.isEmpty())
        QGuiApplication::styleHints()->setColorScheme(colors == QStringLiteral("dark") ? Qt::ColorScheme::Dark
                                                                                       : Qt::ColorScheme::Light);
    if (const auto folder = qEnvironmentVariable("OPENSPEAK_SCREENSHOTS"); !folder.isEmpty())
        for (const int size : {16, 32, 48, 256})
            QIcon{QStringLiteral(":/icons/openspeak.svg")}.pixmap(QSize{size, size}, 1.0)
                .save(QDir{folder}.filePath(QStringLiteral("icon-%1.png").arg(size)));
    showWindowsOncePainted(app);
    AppTest test;
    if (argc > 1)
        return QTest::qExec(&test, argc, argv);
    // On Windows Qt's own output does not reach a pipe, and ctest could not say what failed.
    QTemporaryDir folder;
    const auto path = folder.filePath(QStringLiteral("results.txt"));
    const auto failed =
        QTest::qExec(&test, {QString::fromLocal8Bit(argv[0]), QStringLiteral("-o"), path + QStringLiteral(",txt")});
    if (QFile results{path}; results.open(QIODevice::ReadOnly))
        std::puts(results.readAll().constData());
    return failed;
}

#include "app_test.moc"

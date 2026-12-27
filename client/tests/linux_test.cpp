// What OpenSpeak gets from a desktop for Linux. Neither here nor on GitHub is there one, so the tests
// play its part: an X server without a screen, and compositor and services made up for them.
// Needs a session bus of its own: dbus-run-session openspeak-linux-tests

#include <QApplication>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMetaType>
#include <QLabel>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <wayland-server.h>

#include "app/audio.hpp"
#include "app/desktop_keys_linux.hpp"
#include "app/last_input_linux.hpp"
#include "app/menu_entry.hpp"
#include "app/profile_store.hpp"
#include "app/secrets.hpp"
#include "app/secrets_linux.hpp"
#include "app/settings_dialog.hpp"
#include "ext-idle-notify-v1-server-protocol.h"

// After the headers of Qt, whose names its macros would break.
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#undef Bool
#undef None

using namespace openspeak::app;
using namespace std::chrono_literals;

namespace {

/// As if a desktop were running that this variable tells about.
class Variable {
public:
    Variable(const char* name, const QByteArray& value) : name_{name}, before_{qgetenv(name)} { set(value); }
    ~Variable() { set(before_); }
    Variable(const Variable&) = delete;
    Variable& operator=(const Variable&) = delete;

private:
    void set(const QByteArray& value) {
        if (value.isNull())
            qunsetenv(name_);
        else
            qputenv(name_, value);
    }
    const char* name_;
    QByteArray before_;
};

/// A compositor for Wayland that has nothing but a seat and, if wanted, tells about idle people.
class Compositor {
public:
    explicit Compositor(bool tellsIdle) {
        display_ = wl_display_create();
        wl_display_add_socket(display_, "openspeak-test");
        wl_global_create(display_, &wl_seat_interface, 1, this,
                         [](wl_client* client, void*, std::uint32_t version, std::uint32_t id) {
                             static const struct wl_seat_interface seat {
                                 .get_pointer = [](wl_client*, wl_resource*, std::uint32_t) {},
                                 .get_keyboard = [](wl_client*, wl_resource*, std::uint32_t) {},
                                 .get_touch = [](wl_client*, wl_resource*, std::uint32_t) {},
                                 .release = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
                             };
                             auto* resource =
                                 wl_resource_create(client, &wl_seat_interface, static_cast<int>(version), id);
                             wl_resource_set_implementation(resource, &seat, nullptr, nullptr);
                             wl_seat_send_capabilities(resource, 0);
                         });
        if (tellsIdle)
            wl_global_create(display_, &ext_idle_notifier_v1_interface, 1, this, bindNotifier);
        thread_ = std::thread{[this] { run(); }};
    }
    ~Compositor() {
        ending_ = true;
        thread_.join();
        wl_display_destroy_clients(display_);
        wl_display_destroy(display_);
    }

    int timeout() const { return timeout_; }
    void tell(void (*event)(wl_resource*)) {
        const std::lock_guard lock{mutex_};
        events_.push_back(event);
    }
    void disconnectAll() { tell(nullptr); }

private:
    static void bindNotifier(wl_client* client, void* data, std::uint32_t version, std::uint32_t id) {
        static const struct ext_idle_notifier_v1_interface notifier {
            .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
            .get_idle_notification =
                [](wl_client* of, wl_resource* resource, std::uint32_t name, std::uint32_t timeout, wl_resource*) {
                    static const struct ext_idle_notification_v1_interface notification {
                        .destroy = [](wl_client*, wl_resource* gone) { wl_resource_destroy(gone); },
                    };
                    auto& self = *static_cast<Compositor*>(wl_resource_get_user_data(resource));
                    self.notification_ = wl_resource_create(of, &ext_idle_notification_v1_interface, 1, name);
                    wl_resource_set_implementation(self.notification_, &notification, &self, [](wl_resource* gone) {
                        static_cast<Compositor*>(wl_resource_get_user_data(gone))->notification_ = nullptr;
                    });
                    self.timeout_ = static_cast<int>(timeout);
                },
        };
        auto* resource =
            wl_resource_create(client, &ext_idle_notifier_v1_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &notifier, data, nullptr);
    }

    void run() {
        while (!ending_) {
            wl_event_loop_dispatch(wl_display_get_event_loop(display_), 5);
            std::vector<void (*)(wl_resource*)> events;
            {
                const std::lock_guard lock{mutex_};
                events.swap(events_);
            }
            for (auto* event : events) {
                if (!event)
                    wl_display_destroy_clients(display_);
                else if (notification_)
                    event(notification_);
            }
            wl_display_flush_clients(display_);
        }
    }

    wl_display* display_ = nullptr;
    wl_resource* notification_ = nullptr;
    std::atomic<int> timeout_{0};
    std::atomic<bool> ending_{false};
    std::mutex mutex_;
    std::vector<void (*)(wl_resource*)> events_;
    std::thread thread_;
};

/// The service of GNOME.
class IdleMonitor : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.gnome.Mutter.IdleMonitor")

public:
    IdleMonitor() {
        QDBusConnection::sessionBus().registerObject(QStringLiteral("/org/gnome/Mutter/IdleMonitor/Core"), this,
                                                     QDBusConnection::ExportAllSlots);
        QDBusConnection::sessionBus().registerService(QStringLiteral("org.gnome.Mutter.IdleMonitor"));
    }
    ~IdleMonitor() override {
        QDBusConnection::sessionBus().unregisterService(QStringLiteral("org.gnome.Mutter.IdleMonitor"));
    }
    qulonglong ms = 0;

public Q_SLOTS:
    qulonglong GetIdletime() { return ms; }
};

using Attributes = QMap<QString, QString>;
using Paths = QList<QDBusObjectPath>;

/// A question of the keyring, which is answered as soon as it is asked.
class Question : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Secret.Prompt")

public:
    bool refused = false;
    int asked = 0;
    std::function<void()> agreed;

public Q_SLOTS:
    void Prompt(const QString&) {
        ++asked;
        if (!refused && agreed)
            agreed();
        QTimer::singleShot(50, this, [this] { Q_EMIT Completed(refused, QDBusVariant{QString{}}); });
    }

Q_SIGNALS:
    void Completed(bool dismissed, const QDBusVariant& result);
};

class KeyringItem : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Secret.Item")

public:
    openspeak::app::KeyringSecret secret;

public Q_SLOTS:
    openspeak::app::KeyringSecret GetSecret(const QDBusObjectPath& session) {
        auto answer = secret;
        answer.session = session;
        return answer;
    }
};

class KeyringCollection : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Secret.Collection")

public:
    std::function<void(const Attributes&, const openspeak::app::KeyringSecret&)> store;

public Q_SLOTS:
    QDBusObjectPath CreateItem(const QVariantMap& properties, const openspeak::app::KeyringSecret& secret, bool,
                               QDBusObjectPath& prompt) {
        store(qdbus_cast<Attributes>(properties.value(QStringLiteral("org.freedesktop.Secret.Item.Attributes"))),
              secret);
        prompt = QDBusObjectPath{QStringLiteral("/")};
        return QDBusObjectPath{QStringLiteral("/org/freedesktop/secrets/collection/login/1")};
    }
};

/// A keyring that keeps one secret.
class Keyring : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Secret.Service")

public:
    Keyring() {
        qDBusRegisterMetaType<openspeak::app::KeyringSecret>();
        qDBusRegisterMetaType<Attributes>();
        qDBusRegisterMetaType<Paths>();
        qRegisterMetaType<Paths>("Paths");  // Results are looked up by the name they have here.
        auto bus = QDBusConnection::sessionBus();
        constexpr auto everything = QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals;
        bus.registerObject(QStringLiteral("/org/freedesktop/secrets"), this, everything);
        bus.registerObject(QStringLiteral("/org/freedesktop/secrets/aliases/default"), &collection, everything);
        bus.registerObject(QStringLiteral("/org/freedesktop/secrets/collection/login/1"), &item, everything);
        bus.registerObject(QStringLiteral("/org/freedesktop/secrets/prompt/1"), &question, everything);
        bus.registerService(QStringLiteral("org.freedesktop.secrets"));
        question.agreed = [this] { locked = false; };
        collection.store = [this](const Attributes& given, const openspeak::app::KeyringSecret& secret) {
            attributes = given;
            item.secret = secret;
            ++stored;
        };
    }
    ~Keyring() override { QDBusConnection::sessionBus().unregisterService(QStringLiteral("org.freedesktop.secrets")); }

    bool locked = false;
    int stored = 0;
    Attributes attributes;
    KeyringItem item;
    KeyringCollection collection;
    Question question;

public Q_SLOTS:
    QDBusVariant OpenSession(const QString& algorithm, const QDBusVariant&, QDBusObjectPath& session) {
        session = QDBusObjectPath{algorithm == QStringLiteral("plain")
                                      ? QStringLiteral("/org/freedesktop/secrets/session/1")
                                      : QStringLiteral("/")};
        return QDBusVariant{QString{}};
    }
    Paths SearchItems(const Attributes& wanted, Paths& lockedItems) {
        if (stored == 0 || wanted != attributes)
            return {};
        const Paths found{QDBusObjectPath{QStringLiteral("/org/freedesktop/secrets/collection/login/1")}};
        if (!locked)
            return found;
        lockedItems = found;
        return {};
    }
    Paths Unlock(const Paths& objects, QDBusObjectPath& prompt) {
        prompt = QDBusObjectPath{locked ? QStringLiteral("/org/freedesktop/secrets/prompt/1") : QStringLiteral("/")};
        return locked ? Paths{} : objects;
    }
};

/// The portal of a desktop that follows keys, whose user answers at once.
class Portal : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.GlobalShortcuts")
    Q_PROPERTY(uint version MEMBER version CONSTANT)

public:
    Portal() {
        qDBusRegisterMetaType<PortalShortcuts>();
        qDBusRegisterMetaType<PortalShortcuts::value_type>();
        auto bus = QDBusConnection::sessionBus();
        bus.registerObject(QStringLiteral("/org/freedesktop/portal/desktop"), this,
                           QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals |
                               QDBusConnection::ExportAllProperties);
        bus.registerService(QStringLiteral("org.freedesktop.portal.Desktop"));
    }
    ~Portal() override {
        QDBusConnection::sessionBus().unregisterService(QStringLiteral("org.freedesktop.portal.Desktop"));
    }

    void press(const char* id, bool down) {
        const QDBusObjectPath path{session};
        if (down)
            Q_EMIT Activated(path, QLatin1StringView{id}, 1, {});
        else
            Q_EMIT Deactivated(path, QLatin1StringView{id}, 1, {});
    }
    /// The user has given the keys, or others than before.
    PortalShortcuts keys(const QString& talk) const {
        PortalShortcuts all;
        for (const auto& [id, about] : wanted)
            if (about.contains(QStringLiteral("preferred_trigger")))
                all.append({id, {{QStringLiteral("trigger_description"), id == QStringLiteral("talk") ? talk : id}}});
        return all;
    }
    void end() {
        QDBusConnection::sessionBus().send(QDBusMessage::createSignal(
            session, QStringLiteral("org.freedesktop.portal.Session"), QStringLiteral("Closed")));
    }

    uint version = 2;
    bool refuses = false;
    int asked = 0;
    int configured = 0;
    QString session;
    PortalShortcuts wanted;

public Q_SLOTS:
    QDBusObjectPath CreateSession(const QVariantMap& options) {
        session = QStringLiteral("/org/freedesktop/portal/desktop/session/test/") +
                  options.value(QStringLiteral("session_handle_token")).toString();
        return answer(options, 0, {{QStringLiteral("session_handle"), session}});
    }
    QDBusObjectPath BindShortcuts(const QDBusObjectPath& of, const openspeak::app::PortalShortcuts& shortcuts,
                                  const QString&, const QVariantMap& options) {
        ++asked;
        wanted = shortcuts;
        const bool given = of.path() == session && !refuses;
        return answer(options, given ? 0 : 1,
                      given ? QVariantMap{{QStringLiteral("shortcuts"), QVariant::fromValue(keys(QStringLiteral("Press F8")))}}
                            : QVariantMap{});
    }
    void ConfigureShortcuts(const QDBusObjectPath& of, const QString&, const QVariantMap&) {
        ++configured;
        Q_EMIT ShortcutsChanged(of, keys(QStringLiteral("Press Insert")));
    }

Q_SIGNALS:
    void Activated(const QDBusObjectPath& session, const QString& id, qulonglong time, const QVariantMap& options);
    void Deactivated(const QDBusObjectPath& session, const QString& id, qulonglong time, const QVariantMap& options);
    void ShortcutsChanged(const QDBusObjectPath& session, const openspeak::app::PortalShortcuts& shortcuts);

private:
    static QDBusObjectPath answer(const QVariantMap& options, uint result, const QVariantMap& values) {
        auto sender = QDBusConnection::sessionBus().baseService().mid(1).replace(u'.', u'_');
        const auto path = QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2")
                              .arg(sender, options.value(QStringLiteral("handle_token")).toString());
        auto response = QDBusMessage::createSignal(path, QStringLiteral("org.freedesktop.portal.Request"),
                                                   QStringLiteral("Response"));
        response << result << values;
        QDBusConnection::sessionBus().send(response);
        return QDBusObjectPath{path};
    }
};

auto idleOf(LastInputSource& source) { return std::chrono::steady_clock::now() - source.lastInput(); }

class LinuxTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void idleWithX11() {
        if (!qEnvironmentVariableIsSet("DISPLAY"))
            QSKIP("no X server");
        const Variable type{"XDG_SESSION_TYPE", "x11"}, wayland{"WAYLAND_DISPLAY", {}};
        const auto source = LastInputSource::create();
        QVERIFY(source);
        auto* hands = XOpenDisplay(nullptr);
        QVERIFY(hands);
        const auto press = [hands] {
            XTestFakeRelativeMotionEvent(hands, 1, 1, 0);
            XSync(hands, False);
        };
        press();
        QTRY_VERIFY(idleOf(*source) < 1s);
        QTest::qWait(1500);
        QVERIFY(idleOf(*source) >= 1400ms);
        QVERIFY(idleOf(*source) < 10s);
        press();
        QVERIFY(idleOf(*source) < 1s);
        XCloseDisplay(hands);
    }

    void idleWithWayland() {
        QTemporaryDir folder;
        const Variable runtime{"XDG_RUNTIME_DIR", folder.path().toLocal8Bit()};
        const Variable type{"XDG_SESSION_TYPE", "wayland"}, wayland{"WAYLAND_DISPLAY", "openspeak-test"};
        Compositor compositor{true};
        const auto source = LastInputSource::create();
        QVERIFY(source);
        QTRY_VERIFY(compositor.timeout() > 0);
        const std::chrono::milliseconds quiet{compositor.timeout()};
        QVERIFY(idleOf(*source) < 1s);
        // Told only after a while without anything, so that the last input was before.
        compositor.tell(ext_idle_notification_v1_send_idled);
        QTRY_VERIFY(idleOf(*source) >= quiet);
        const auto then = source->lastInput();
        QTest::qWait(300);
        QCOMPARE(source->lastInput(), then);
        compositor.tell(ext_idle_notification_v1_send_resumed);
        QTRY_VERIFY(idleOf(*source) < 1s);
        // The desktop goes away, for example when it crashes: nothing is known any more.
        compositor.disconnectAll();
        QTRY_COMPARE(source->lastInput(), std::chrono::steady_clock::time_point::min());
        QCOMPARE(source->lastInput(), std::chrono::steady_clock::time_point::min());
    }

    void idleWithGnome() {
        QTemporaryDir folder;
        const Variable runtime{"XDG_RUNTIME_DIR", folder.path().toLocal8Bit()};
        const Variable type{"XDG_SESSION_TYPE", "wayland"}, wayland{"WAYLAND_DISPLAY", "openspeak-test"};
        Compositor compositor{false};
        QVERIFY2(!LastInputSource::create(), "nobody tells anything");
        IdleMonitor monitor;
        monitor.ms = 90'000;
        const auto source = LastInputSource::create();
        QVERIFY(source);
        QVERIFY(idleOf(*source) >= 90s);
        QVERIFY(idleOf(*source) < 100s);
        monitor.ms = 0;
        QTRY_VERIFY(idleOf(*source) < 5s);
    }

    void desktopFollowsTheKeys() {
        const Variable type{"XDG_SESSION_TYPE", "wayland"}, wayland{"WAYLAND_DISPLAY", "openspeak-test"};
        Portal portal;
        Audio audio{false};
        audio.engine().setSink([](auto) {});
        QVERIFY(audio.desktopKeys());
        QVERIFY(audio.keysSupported());
        Settings settings;
        settings.gate.mode = openspeak::TransmitMode::PushToTalk;
        audio.apply(settings);

        SettingsDialog dialog{settings, audio};
        auto* talk = dialog.findChild<KeyButton*>(QStringLiteral("talkKey"));
        auto* mute = dialog.findChild<KeyButton*>(QStringLiteral("muteKey"));
        QVERIFY(talk && mute);
        const auto none = talk->text();
        QTest::qWait(200);
        QVERIFY2(portal.session.isEmpty(), "no window of the desktop before somebody wants a key");

        portal.refuses = true;
        talk->click();
        QTRY_COMPARE(portal.asked, 1);
        QTest::qWait(100);
        QVERIFY(!audio.desktopKeys()->running());
        QCOMPARE(talk->text(), none);

        portal.refuses = false;
        talk->click();
        QTRY_VERIFY(audio.desktopKeys()->running());
        QCOMPARE(portal.asked, 2);
        QCOMPARE(portal.wanted.size(), 5);
        QCOMPARE(audio.keyName(KeyAction::Talk), QStringLiteral("Press F8"));
        QCOMPARE(audio.keyName(KeyAction::Mute), QString{});
        QCOMPARE(talk->text(), QStringLiteral("Press F8"));
        QCOMPARE(mute->text(), none);

        const auto speaks = [&audio] {
            audio.engine().capture(std::vector<float>(960, 0.1f));
            return audio.engine().transmitting();
        };
        QVERIFY(!speaks());
        portal.press("talk", true);
        QTRY_VERIFY(speaks());
        portal.press("talk", false);
        QTRY_VERIFY(!speaks());
        QSignalSpy muted{&audio, &Audio::muteKeyPressed};
        portal.press("mute", true);
        portal.press("mute", false);
        QTRY_COMPARE(muted.size(), 1);
        portal.press("whisper", true);
        QTRY_VERIFY(audio.whisperHeld());

        // Once there are keys, the same button changes them.
        talk->click();
        QTRY_COMPARE(portal.configured, 1);
        QTRY_COMPARE(talk->text(), QStringLiteral("Press Insert"));
        QCOMPARE(portal.asked, 2);

        // Nobody whispers on because the desktop forgot to say that the key was let go.
        QVERIFY(audio.whisperHeld());
        portal.end();
        QTRY_VERIFY(!audio.desktopKeys()->running());
        QVERIFY(!audio.whisperHeld());
        QCOMPARE(talk->text(), none);
    }

    void keysComeBackByThemselves() {
        const Variable type{"XDG_SESSION_TYPE", "wayland"}, wayland{"WAYLAND_DISPLAY", "openspeak-test"};
        Portal portal;
        portal.version = 1;
        Settings settings;
        settings.desktopKeys = true;
        Audio audio{false};
        audio.apply(settings);
        QTest::qWait(100);
        QVERIFY2(portal.session.isEmpty(), "nobody is connected");
        const Audio::Use use{audio};
        QTRY_VERIFY(audio.desktopKeys()->running());
        audio.apply(settings);
        QTest::qWait(100);
        QCOMPARE(portal.asked, 1);

        // This one cannot show its window again, only its own settings help.
        SettingsDialog dialog{settings, audio};
        const auto* whisper = dialog.findChild<KeyButton*>(QStringLiteral("whisperKey"));
        QVERIFY(whisper);
        QVERIFY(!whisper->isEnabled());
        QCOMPARE(whisper->text(), QStringLiteral("whisper"));
    }

    void menuGetsAnEntry() {
        QApplication::setDesktopFileName(QStringLiteral("io.github.bonkersger.OpenSpeak"));
        const auto name = QStringLiteral("applications/io.github.bonkersger.OpenSpeak.desktop");
        QTemporaryDir folder;
        const auto file = [&folder](const QString& path) { return folder.filePath(path); };
        const auto put = [](const QString& path, const QByteArray& content) {
            QVERIFY(QDir{}.mkpath(QFileInfo{path}.path()));
            QFile out{path};
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write(content);
        };
        const auto read = [](const QString& path) {
            QFile in{path};
            return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray{};
        };
        put(file(QStringLiteral("app/usr/share/") + name),
            "[Desktop Entry]\nName=OpenSpeak\nExec=openspeak %u\nMimeType=x-scheme-handler/openspeak;\n");
        put(file(QStringLiteral("app/usr/share/icons/hicolor/scalable/apps/io.github.bonkersger.OpenSpeak.svg")), "<svg/>");
        const auto image = file(QStringLiteral("My $ 100% OpenSpeak.AppImage"));
        put(image, "x");
        const Variable data{"XDG_DATA_HOME", file(QStringLiteral("home")).toUtf8()},
            system{"XDG_DATA_DIRS", file(QStringLiteral("system")).toUtf8()};
        const auto entry = file(QStringLiteral("home/")) + name;
        QVERIFY2(!menu::possible(), "it is not an AppImage");

        const Variable folderOf{"APPDIR", file(QStringLiteral("app")).toUtf8()};
        {
            const Variable appImage{"APPIMAGE", image.toUtf8()};
            QVERIFY(menu::possible());
            QVERIFY(!menu::exists());
            menu::refresh();
            QVERIFY2(!QFile::exists(entry), "nobody was asked");
            QVERIFY(menu::add());
            QVERIFY(menu::exists());
            const auto text = read(entry);
            QVERIFY2(text.contains("My \\\\$ 100%% OpenSpeak.AppImage\" %u\n"), text);
            QVERIFY2(text.contains("TryExec=" + image.toUtf8() + '\n'), text);
            QVERIFY(text.contains("MimeType=x-scheme-handler/openspeak;"));
            QVERIFY(QFile::exists(file(QStringLiteral("home/icons/hicolor/scalable/apps/io.github.bonkersger.OpenSpeak.svg"))));
        }

        const auto other = file(QStringLiteral("OpenSpeak-2.AppImage"));
        put(other, "x");
        const Variable appImage{"APPIMAGE", other.toUtf8()};
        menu::refresh();
        QVERIFY2(!read(entry).contains("OpenSpeak-2"), "the first one is still there");
        QVERIFY(QFile::remove(image));
        menu::refresh();
        QVERIFY(read(entry).contains("OpenSpeak-2"));
        QVERIFY(!read(entry).contains("100%%"));

        menu::remove();
        QVERIFY(!QFile::exists(entry));
        // Somebody else takes care of it: a package, or the user by hand.
        put(entry, "[Desktop Entry]\nExec=/opt/mine\n");
        QVERIFY(!menu::possible());
        menu::remove();
        QVERIFY(QFile::exists(entry));
    }

    void sealedTextsOpenWithTheirKeyOnly() {
        const QByteArray key(32, 'k'), other(32, 'o'), plain{"correct horse battery staple"};
        const auto sealed = sealWith(key, plain);
        QVERIFY(!sealed.isEmpty());
        QVERIFY(!sealed.contains(plain));
        QCOMPARE(openWith(key, sealed), plain);
        QVERIFY2(sealWith(key, plain) != sealed, "the same password must not look the same twice");
        QVERIFY(openWith(other, sealed).isEmpty());
        auto changed = sealed;
        changed[changed.size() - 20] = static_cast<char>(changed[changed.size() - 20] ^ 1);
        QVERIFY(openWith(key, changed).isEmpty());
        for (qsizetype size = 0; size < sealed.size(); ++size)
            QVERIFY(openWith(key, sealed.first(size)).isEmpty());
        QVERIFY(sealWith({}, plain).isEmpty());
        QVERIFY(openWith({}, sealed).isEmpty());
    }

    void keyringKeepsTheKey() {
        QVERIFY2(fetchKeyringKey().isEmpty(), "there is no keyring");
        Keyring keyring;
        const auto key = fetchKeyringKey();
        QCOMPARE(key.size(), 32);
        QCOMPARE(keyring.stored, 1);
        QCOMPARE(keyring.item.secret.value, key);
        QCOMPARE(fetchKeyringKey(), key);
        QCOMPARE(keyring.stored, 1);

        // Whoever is asked for the password of the keyring may also say no.
        keyring.locked = true;
        keyring.question.refused = true;
        QVERIFY(fetchKeyringKey().isEmpty());
        QCOMPARE(keyring.question.asked, 1);
        QVERIFY2(keyring.stored == 1, "a new key would make everything saved unreadable");
        keyring.question.refused = false;
        QCOMPARE(fetchKeyringKey(), key);
        QCOMPARE(keyring.question.asked, 2);

        // The same as the client uses it.
        QVERIFY(canProtect());
        const auto sealed = protect("pw");
        QVERIFY(!sealed.isEmpty());
        QCOMPARE(unprotect(sealed), QByteArray{"pw"});
        QVERIFY(unprotect({}).isEmpty());
        QVERIFY(unprotect("pw").isEmpty());
    }

    void lockedKeyringOfSomebodyNew() {
        Keyring keyring;
        keyring.locked = true;
        const auto key = fetchKeyringKey();
        QCOMPARE(key.size(), 32);
        QCOMPARE(keyring.question.asked, 1);
        QCOMPARE(keyring.item.secret.value, key);
    }

    /// The secret of the profile is in there.
    void settingsBelongToTheirOwner() {
        QTemporaryDir folder;
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, folder.path());
        QApplication::setOrganizationName(QStringLiteral("OpenSpeak"));
        QApplication::setApplicationName(QStringLiteral("OpenSpeak"));
        const auto file = QSettings{}.fileName();
        QVERIFY(file.startsWith(folder.path()));
        const auto readable = [&file] {
            return QFile::permissions(file) &
                   (QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther | QFile::WriteOther);
        };
        const auto profile = openspeak::Profile::create("anna");
        QVERIFY(saveProfile(profile));
        QCOMPARE(readable(), QFile::Permissions{});
        Settings{}.save();
        QCOMPARE(readable(), QFile::Permissions{});
        QVERIFY(loadProfile());
        QCOMPARE(loadProfile()->secret, profile.secret);

        // Somebody has copied it from elsewhere, for example.
        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther));
        QVERIFY(readable());
        QVERIFY(saveProfile(profile));
        QCOMPARE(readable(), QFile::Permissions{});
    }
};

}  // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    const QApplication app{argc, argv};
    LinuxTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "linux_test.moc"

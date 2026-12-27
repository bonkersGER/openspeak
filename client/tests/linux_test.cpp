// What OpenSpeak gets from a desktop for Linux. Neither here nor on GitHub is there one, so the tests
// play its part: an X server without a screen, and compositor and services made up for them.
// Needs a session bus of its own: dbus-run-session openspeak-linux-tests

#include <QApplication>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMetaType>
#include <QDBusUnixFileDescriptor>
#include <QDir>
#include <QLabel>
#include <QSettings>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QtTest>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <pulse/simple.h>
#include <signal.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server.h>

#include "app/audio.hpp"
#include "app/desktop_keys_linux.hpp"
#include "app/last_input_linux.hpp"
#include "app/menu_entry.hpp"
#include "app/notifications_linux.hpp"
#include "app/profile_store.hpp"
#include "app/screen_capture.hpp"
#include "app/screen_cast_linux.hpp"
#include "app/screen_grabber_linux.hpp"
#include "app/secrets.hpp"
#include "app/secrets_linux.hpp"
#include "app/settings_dialog.hpp"
#include "app/sound_capture_linux.hpp"
#include "ext-idle-notify-v1-server-protocol.h"

// After the headers of Qt, whose names its macros would break.
#include <X11/Xatom.h>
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

/// What shows messages on a desktop.
class MessageServer : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")

public:
    explicit MessageServer(QStringList can) : capabilities{std::move(can)} {
        auto bus = QDBusConnection::sessionBus();
        bus.registerObject(QStringLiteral("/org/freedesktop/Notifications"), this,
                           QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals);
        bus.registerService(QStringLiteral("org.freedesktop.Notifications"));
    }
    ~MessageServer() override {
        QDBusConnection::sessionBus().unregisterService(QStringLiteral("org.freedesktop.Notifications"));
    }
    QStringList capabilities, titles, texts, actions;
    QVariantMap hints;
    int asked = 0;

public Q_SLOTS:
    QStringList GetCapabilities() {
        ++asked;
        return capabilities;
    }
    uint Notify(const QString&, uint, const QString&, const QString& title, const QString& text,
                const QStringList& offered, const QVariantMap& given, int) {
        titles << title;
        texts << text;
        actions = offered;
        hints = given;
        return static_cast<uint>(titles.size()) + 100;
    }

Q_SIGNALS:
    void ActionInvoked(uint id, const QString& action);
    void NotificationClosed(uint id, uint reason);
    void ActivationToken(uint id, const QString& token);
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

/// Answers a question to a portal, as if the user had done so at once.
QDBusObjectPath answer(const QVariantMap& options, uint result, const QVariantMap& values) {
    auto sender = QDBusConnection::sessionBus().baseService().mid(1).replace(u'.', u'_');
    const auto path = QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2")
                          .arg(sender, options.value(QStringLiteral("handle_token")).toString());
    auto response = QDBusMessage::createSignal(path, QStringLiteral("org.freedesktop.portal.Request"),
                                               QStringLiteral("Response"));
    response << result << values;
    QDBusConnection::sessionBus().send(response);
    return QDBusObjectPath{path};
}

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
};

/// The real PipeWire, with nothing in it but what the test puts there.
class PipeWire {
public:
    PipeWire() : runtime_{"XDG_RUNTIME_DIR", folder_.path().toLocal8Bit()}, remote_{"PIPEWIRE_REMOTE", {}} {
        service_.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        service_.start(QStringLiteral("pipewire"), QStringList{});
    }
    ~PipeWire() {
        service_.kill();
        service_.waitForFinished();
    }
    bool installed() { return service_.waitForStarted(); }
    bool running() const { return service_.state() == QProcess::Running && QFile::exists(socket()); }
    /// Like what a portal hands out.
    int connection() const {
        const int result = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        qstrncpy(address.sun_path, socket().toLocal8Bit().constData(), sizeof(address.sun_path));
        return ::connect(result, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 ? result : -1;
    }

private:
    QString socket() const { return folder_.filePath(QStringLiteral("pipewire-0")); }

    QTemporaryDir folder_;
    Variable runtime_, remote_;
    QProcess service_;
};

/// What a desktop shows, and that it brings this and who wants to see it together.
class ShownScreen {
public:
    ShownScreen(QSize size, spa_video_format format) : size_{size}, format_{format} {
        pw_init(nullptr, nullptr);
        loop_ = pw_thread_loop_new("test-screen", nullptr);
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        pw_thread_loop_start(loop_);
        pw_thread_loop_lock(loop_);
        core_ = pw_context_connect(context_, nullptr, 0);
        if (core_)
            begin();
        pw_thread_loop_unlock(loop_);
    }
    ~ShownScreen() {
        pw_thread_loop_stop(loop_);
        if (stream_)
            pw_stream_destroy(stream_);
        if (registry_)
            pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry_));
        if (core_)
            pw_core_disconnect(core_);
        pw_context_destroy(context_);
        pw_thread_loop_destroy(loop_);
    }
    ShownScreen(const ShownScreen&) = delete;
    ShownScreen& operator=(const ShownScreen&) = delete;

    std::uint32_t node() const {
        pw_thread_loop_lock(loop_);
        const auto id = stream_ ? pw_stream_get_node_id(stream_) : SPA_ID_INVALID;
        pw_thread_loop_unlock(loop_);
        return id;
    }
    bool watched() const { return state_ == PW_STREAM_STATE_STREAMING; }
    /// The pixel at the top left of `part` in one color, all others in another.
    void show(std::uint32_t corner, std::uint32_t others, QRect part = {}, bool broken = false) {
        pw_thread_loop_lock(loop_);
        corner_ = corner;
        others_ = others;
        part_ = part;
        broken_ = broken;
        // Asked for from another thread, each picture would only be sent with the next one.
        const auto send = [](spa_loop*, bool, std::uint32_t, const void*, std::size_t, void* self) {
            return pw_stream_trigger_process(static_cast<ShownScreen*>(self)->stream_);
        };
        pw_loop_invoke(pw_thread_loop_get_loop(loop_), send, 1, nullptr, 0, false, this);
        pw_thread_loop_unlock(loop_);
    }

private:
    void begin() {
        registry_ = pw_core_get_registry(core_, PW_VERSION_REGISTRY, 0);
        static const pw_registry_events registryEvents = [] {
            pw_registry_events e{};
            e.version = PW_VERSION_REGISTRY_EVENTS;
            e.global = [](void* self, std::uint32_t id, std::uint32_t, const char* type, std::uint32_t,
                          const spa_dict* about) { static_cast<ShownScreen*>(self)->found(id, type, about); };
            return e;
        }();
        pw_registry_add_listener(registry_, &registryListener_, &registryEvents, this);

        stream_ = pw_stream_new(core_, "screen", pw_properties_new(PW_KEY_NODE_NAME, "test-screen", PW_KEY_MEDIA_CLASS,
                                                                   "Video/Source", nullptr));
        static const pw_stream_events streamEvents = [] {
            pw_stream_events e{};
            e.version = PW_VERSION_STREAM_EVENTS;
            e.state_changed = [](void* self, pw_stream_state, pw_stream_state state, const char*) {
                static_cast<ShownScreen*>(self)->state_ = state;
            };
            e.param_changed = [](void* self, std::uint32_t id, const spa_pod* param) {
                if (id == SPA_PARAM_Format && param)
                    static_cast<ShownScreen*>(self)->agreed();
            };
            e.process = [](void* self) { static_cast<ShownScreen*>(self)->paint(); };
            return e;
        }();
        pw_stream_add_listener(stream_, &streamListener_, &streamEvents, this);
        std::array<std::uint8_t, 1024> room{};
        spa_pod_builder builder{};
        builder.data = room.data();
        builder.size = room.size();
        const spa_rectangle size{static_cast<std::uint32_t>(size_.width()), static_cast<std::uint32_t>(size_.height())};
        const spa_fraction whenever{0, 1}, most{60, 1}, least{1, 1};
        const auto* format = static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &builder, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format, SPA_POD_Id(format_),
            SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size), SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&whenever),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&most, &least, &most)));
        pw_stream_connect(stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                          static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS), &format, 1);
    }

    void agreed() {
        std::array<std::uint8_t, 1024> room{};
        spa_pod_builder builder{};
        builder.data = room.data();
        builder.size = room.size();
        const std::array<const spa_pod*, 2> params{
            static_cast<const spa_pod*>(spa_pod_builder_add_object(
                &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers, SPA_POD_Int(4),
                SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size, SPA_POD_Int(stride() * size_.height()),
                SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride()), SPA_PARAM_BUFFERS_dataType,
                SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_MemFd))),
            static_cast<const spa_pod*>(spa_pod_builder_add_object(
                &builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop),
                SPA_PARAM_META_size, SPA_POD_Int(static_cast<int>(sizeof(spa_meta_region)))))};
        pw_stream_update_params(stream_, const_cast<const spa_pod**>(params.data()), params.size());
    }

    void paint() {
        auto* buffer = pw_stream_dequeue_buffer(stream_);
        if (!buffer)
            return;
        auto& data = buffer->buffer->datas[0];
        for (int y = 0; y < size_.height(); ++y)
            std::fill_n(reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(data.data) + y * stride()),
                        size_.width(), others_);
        std::memcpy(static_cast<std::uint8_t*>(data.data) + part_.y() * stride() + part_.x() * 4, &corner_, 4);
        if (auto* crop = static_cast<spa_meta_region*>(
                spa_buffer_find_meta_data(buffer->buffer, SPA_META_VideoCrop, sizeof(spa_meta_region))))
            crop->region = SPA_REGION(part_.x(), part_.y(), static_cast<std::uint32_t>(part_.isEmpty() ? 0 : part_.width()),
                                      static_cast<std::uint32_t>(part_.isEmpty() ? 0 : part_.height()));
        data.chunk->offset = 0;
        data.chunk->stride = stride();
        data.chunk->size = static_cast<std::uint32_t>(broken_ ? 0 : stride() * size_.height());
        pw_stream_queue_buffer(stream_, buffer);
    }

    /// With some room at the end of each line, as graphics cards like it.
    int stride() const { return size_.width() * 4 + 64; }

    /// Otherwise a program next to PipeWire connects the two.
    void found(std::uint32_t id, const char* type, const spa_dict* about) {
        const auto text = [about](const char* key) { return QByteArray{about ? spa_dict_lookup(about, key) : nullptr}; };
        if (qstrcmp(type, PW_TYPE_INTERFACE_Node) == 0 && text(PW_KEY_NODE_NAME) == "OpenSpeak")
            viewer_ = id;
        if (qstrcmp(type, PW_TYPE_INTERFACE_Port) != 0 || viewer_ == 0 || text(PW_KEY_NODE_ID).toUInt() != viewer_)
            return;
        const auto from = QByteArray::number(pw_stream_get_node_id(stream_)), to = QByteArray::number(viewer_);
        auto* properties = pw_properties_new(PW_KEY_LINK_OUTPUT_NODE, from.constData(), PW_KEY_LINK_INPUT_NODE,
                                             to.constData(), PW_KEY_OBJECT_LINGER, "true", nullptr);
        pw_core_create_object(core_, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &properties->dict, 0);
        pw_properties_free(properties);
    }

    QSize size_;
    spa_video_format format_;
    pw_thread_loop* loop_ = nullptr;
    pw_context* context_ = nullptr;
    pw_core* core_ = nullptr;
    pw_registry* registry_ = nullptr;
    pw_stream* stream_ = nullptr;
    spa_hook registryListener_{}, streamListener_{};
    std::atomic<int> state_{PW_STREAM_STATE_UNCONNECTED};
    std::uint32_t viewer_ = 0;
    std::uint32_t corner_ = 0, others_ = 0;
    QRect part_;
    bool broken_ = false;
};

/// What the desktop has allowed.
class CastSession : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Session")

public:
    int closed = 0;

public Q_SLOTS:
    void Close() { ++closed; }

Q_SIGNALS:
    void Closed(const QVariantMap& details);
};

using Streams = QList<std::pair<uint, QVariantMap>>;

/// The portal of a desktop that shows what is on the screen.
class CastPortal : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.ScreenCast")
    Q_PROPERTY(uint version MEMBER version CONSTANT)
    Q_PROPERTY(uint AvailableSourceTypes MEMBER types CONSTANT)
    Q_PROPERTY(uint AvailableCursorModes MEMBER pointers CONSTANT)

public:
    explicit CastPortal(PipeWire& p) : pipeWire{p} {
        qDBusRegisterMetaType<Streams::value_type>();
        qDBusRegisterMetaType<Streams>();
        auto bus = QDBusConnection::sessionBus();
        bus.registerObject(QStringLiteral("/org/freedesktop/portal/desktop"), this,
                           QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllProperties);
        bus.registerService(QStringLiteral("org.freedesktop.portal.Desktop"));
    }
    ~CastPortal() override {
        QDBusConnection::sessionBus().unregisterService(QStringLiteral("org.freedesktop.portal.Desktop"));
    }

    PipeWire& pipeWire;
    uint version = 4, types = 7, pointers = 7;
    uint result = 0;
    uint kind = 1;
    uint node = 0;
    QVariantMap wanted;
    CastSession session;

public Q_SLOTS:
    QDBusObjectPath CreateSession(const QVariantMap& options) {
        const auto path = QStringLiteral("/org/freedesktop/portal/desktop/session/cast/") +
                          options.value(QStringLiteral("session_handle_token")).toString();
        QDBusConnection::sessionBus().registerObject(path, &session,
                                                     QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals);
        return answer(options, 0, {{QStringLiteral("session_handle"), path}});
    }
    QDBusObjectPath SelectSources(const QDBusObjectPath&, const QVariantMap& options) {
        wanted = options;
        return answer(options, 0, {});
    }
    QDBusObjectPath Start(const QDBusObjectPath&, const QString&, const QVariantMap& options) {
        const Streams streams{{node, {{QStringLiteral("source_type"), kind}}}};
        return answer(options, result, result ? QVariantMap{} : QVariantMap{{QStringLiteral("streams"), QVariant::fromValue(streams)}});
    }
    QDBusUnixFileDescriptor OpenPipeWireRemote(const QDBusObjectPath&, const QVariantMap&) {
        QDBusUnixFileDescriptor result;
        result.giveFileDescriptor(pipeWire.connection());
        return result;
    }
};

/// PulseAudio, or PipeWire in its place, with a device that nobody hears and a microphone.
class SoundServer {
public:
    explicit SoundServer(bool pipeWire)
        : home_{"HOME", folder_.path().toLocal8Bit()}, config_{"XDG_CONFIG_HOME", folder_.path().toLocal8Bit()},
          state_{"XDG_STATE_HOME", folder_.path().toLocal8Bit()}, runtime_{"XDG_RUNTIME_DIR", folder_.path().toLocal8Bit()},
          address_{"PULSE_SERVER", "unix:" + folder_.filePath(QStringLiteral("pulse/native")).toLocal8Bit()} {
        QDir{folder_.path()}.mkdir(QStringLiteral("pulse"));
        if (pipeWire) {
            start(QStringLiteral("pipewire"), {});
            // The others give up when they cannot reach that one.
            [[maybe_unused]] const bool there =
                QTest::qWaitFor([this] { return QFile::exists(folder_.filePath(QStringLiteral("pipewire-0"))); });
            // Bluetooth takes a whole system with systemd, and without that it ends.
            QFile usual{QStringLiteral("/usr/share/wireplumber/wireplumber.conf")}, ours{folder_.filePath(QStringLiteral("ours.conf"))};
            if (usual.open(QFile::ReadOnly) && ours.open(QFile::WriteOnly))
                for (const auto& line : usual.readAll().split('\n'))
                    if (!line.contains("bluetooth.lua"))
                        ours.write(line + '\n');
            ours.close();
            start(QStringLiteral("wireplumber"), {QStringLiteral("-c"), ours.fileName()});
            start(QStringLiteral("pipewire-pulse"), {});
        } else {
            start(QStringLiteral("pulseaudio"),
                  {QStringLiteral("-n"), QStringLiteral("--daemonize=no"), QStringLiteral("--exit-idle-time=-1"),
                   QStringLiteral("--use-pid-file=no"), QStringLiteral("--log-level=error"), QStringLiteral("-L"),
                   QStringLiteral("module-native-protocol-unix auth-anonymous=1 socket=") +
                       folder_.filePath(QStringLiteral("pulse/native")),
                   QStringLiteral("-L"), QStringLiteral("module-stream-restore")});
        }
    }
    ~SoundServer() { stop(); }

    bool installed() const {
        return std::ranges::all_of(parts_, [](const auto& p) { return p->waitForStarted(); });
    }
    /// Whether it plays sound now.
    bool ready() {
        if (devices_)
            return true;
        if (ask({QStringLiteral("info")}).isEmpty())
            return false;
        devices_ = !ask({QStringLiteral("load-module"), QStringLiteral("module-null-sink"), QStringLiteral("sink_name=device"),
                         QStringLiteral("rate=48000"), QStringLiteral("channels=2")})
                        .isEmpty();
        if (parts_.size() > 1)
            ask({QStringLiteral("load-module"), QStringLiteral("module-null-sink"),
                 QStringLiteral("media.class=Audio/Source/Virtual"), QStringLiteral("sink_name=microphone")});
        else
            ask({QStringLiteral("load-module"), QStringLiteral("module-null-source"),
                 QStringLiteral("source_name=microphone")});
        ask({QStringLiteral("set-default-sink"), QStringLiteral("device")});
        ask({QStringLiteral("set-default-source"), QStringLiteral("microphone")});
        return devices_;
    }
    static int recordings() {
        const auto list = ask({QStringLiteral("list"), QStringLiteral("short"), QStringLiteral("source-outputs")});
        return static_cast<int>(list.count('\n'));
    }
    /// Whatever plays goes on to another device.
    static void moveAll() {
        ask({QStringLiteral("load-module"), QStringLiteral("module-null-sink"), QStringLiteral("sink_name=other"),
             QStringLiteral("rate=48000"), QStringLiteral("channels=2")});
        const auto list = ask({QStringLiteral("list"), QStringLiteral("short"), QStringLiteral("sink-inputs")});
        for (const auto& line : list.split('\n'))
            if (!line.isEmpty())
                ask({QStringLiteral("move-sink-input"), QString::fromLatin1(line.split('\t').front()), QStringLiteral("other")});
    }
    void stop() {
        for (const auto& part : parts_) {
            part->kill();
            part->waitForFinished();
        }
    }

private:
    void start(const QString& program, const QStringList& arguments) {
        parts_.push_back(std::make_unique<QProcess>());
        parts_.back()->setProcessChannelMode(QProcess::ForwardedErrorChannel);
        parts_.back()->start(program, arguments);
    }
    static QByteArray ask(const QStringList& what) {
        QProcess control;
        control.start(QStringLiteral("pactl"), what);
        return control.waitForFinished(5000) && control.exitCode() == 0 ? control.readAllStandardOutput() : QByteArray{};
    }

    QTemporaryDir folder_;
    Variable home_, config_, state_, runtime_, address_;
    std::vector<std::unique_ptr<QProcess>> parts_;
    bool devices_ = false;
};

/// A program whose sound is one and the same value all the time, and which plays it from another process, as
/// browsers do.
class Player {
public:
    explicit Player(float level) {
        if (!sound_.open())
            return;
        const std::vector<float> second(96000, level);
        for (int i = 0; i < 30; ++i)
            sound_.write(reinterpret_cast<const char*>(second.data()), static_cast<qint64>(second.size() * sizeof(float)));
        sound_.close();
        shell_.start(QStringLiteral("sh"),
                     {QStringLiteral("-c"),
                      QStringLiteral("pacat --playback --raw --format=float32le --rate=48000 --channels=2 --latency-msec=30 "
                                     "< \"$0\" & echo $!; wait"),
                      sound_.fileName()});
        shell_.waitForReadyRead();
        player_ = shell_.readLine().trimmed().toInt();
    }
    ~Player() {
        stop();
        shell_.waitForFinished();
    }
    void stop() {
        if (player_ > 1)
            ::kill(std::exchange(player_, 0), SIGKILL);
    }
    pid_t program() const { return static_cast<pid_t>(shell_.processId()); }

private:
    QTemporaryFile sound_;
    QProcess shell_;
    pid_t player_ = 0;
};

/// What OpenSpeak itself plays.
class OwnSound {
public:
    explicit OwnSound(float level)
        : thread_{[level](const std::stop_token& stop) {
              constexpr pa_sample_spec format{PA_SAMPLE_FLOAT32NE, 48000, 2};
              auto* out = pa_simple_new(nullptr, "OpenSpeak", PA_STREAM_PLAYBACK, nullptr, "voices", &format, nullptr,
                                        nullptr, nullptr);
              const std::vector<float> piece(960, level);
              while (out && !stop.stop_requested())
                  pa_simple_write(out, piece.data(), piece.size() * sizeof(float), nullptr);
              if (out)
                  pa_simple_free(out);
          }} {}

private:
    std::jthread thread_;
};

/// What arrives of all that.
class Listener {
public:
    explicit Listener(std::optional<pid_t> program = {})
        : sounds_{program,
                  [this](std::span<const float> samples) {
                      last_ = samples.back();
                      samples_ += static_cast<int>(samples.size());
                  },
                  [this](bool begun) { ended_ = begun ? 1 : 0; }} {}

    bool hears(float level) const { return std::abs(last_ - level) < 0.01f; }
    int samples() const { return samples_; }
    int ended() const { return ended_; }  ///< -1 until then.

private:
    std::atomic<float> last_{0};
    std::atomic<int> samples_{0}, ended_{-1};
    ProgramSounds sounds_;
};

/// Windows on the X server that the tests run with, made without Qt as that has no screen here.
class Desktop {
public:
    Desktop() : display{XOpenDisplay(nullptr)} {}
    ~Desktop() { XCloseDisplay(display); }
    Desktop(const Desktop&) = delete;
    Desktop& operator=(const Desktop&) = delete;

    ::Window open(const char* title, QRect at, unsigned long color, int border = 0) const {
        const auto window = XCreateSimpleWindow(display, root(), at.x(), at.y(), static_cast<unsigned>(at.width()),
                                                static_cast<unsigned>(at.height()), static_cast<unsigned>(border), 0xffffff,
                                                color);
        XStoreName(display, window, title);
        XMapWindow(display, window);
        XSync(display, False);
        return window;
    }
    void set(::Window window, const char* name, Atom type, const std::vector<long>& values) const {
        XChangeProperty(display, window, atom(name), type, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(values.data()), static_cast<int>(values.size()));
        XSync(display, False);
    }
    void set(::Window window, const char* name, const char* value) const {
        set(window, name, XA_ATOM, {static_cast<long>(atom(value))});
    }
    void movePointer(QPoint to) const {
        XTestFakeMotionEvent(display, -1, to.x(), to.y(), 0);
        XSync(display, False);
    }
    Atom atom(const char* name) const { return XInternAtom(display, name, False); }
    ::Window root() const { return DefaultRootWindow(display); }

    Display* display;
};

QColor colorAt(const ScreenGrabber& grabber, int x, int y) {
    const auto picture = grabber.picture();
    if (!picture.pixels || x >= picture.width || y >= picture.height)
        return {};
    const auto* pixel = picture.pixels + static_cast<std::size_t>(y) * picture.stride + static_cast<std::size_t>(x) * 4;
    return {pixel[2], pixel[1], pixel[0]};
}

QSize sizeOf(const ScreenGrabber& grabber) { return {grabber.picture().width, grabber.picture().height}; }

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

    void windowsAreShownWithX11() {
        if (!qEnvironmentVariableIsSet("DISPLAY"))
            QSKIP("no X server");
        const Desktop desktop;
        desktop.movePointer({5, 5});
        const auto window = desktop.open("Größer", {100, 50, 300, 200}, 0x2060a0, 3);
        const auto grabber = x11::grabWindow(static_cast<std::uint32_t>(window));
        QVERIFY(grabber->update());
        QCOMPARE(sizeOf(*grabber), QSize(300, 200));
        QCOMPARE(colorAt(*grabber, 0, 0), QColor(0x20, 0x60, 0xa0));
        QCOMPARE(colorAt(*grabber, 299, 199), QColor(0x20, 0x60, 0xa0));
        QVERIFY2(!grabber->update(), "nothing has changed");

        // What covers it is not shown, neither is the pointer above that.
        const auto above = desktop.open("Above", {0, 0, 600, 400}, 0xff0000);
        desktop.movePointer({200, 100});
        QVERIFY(!grabber->update());
        QCOMPARE(colorAt(*grabber, 150, 100), QColor(0x20, 0x60, 0xa0));
        XDestroyWindow(desktop.display, above);
        XSync(desktop.display, False);
        QVERIFY2(grabber->update(), "now the pointer is above the window");
        QCOMPARE(colorAt(*grabber, 0, 0), QColor(0x20, 0x60, 0xa0));

        XResizeWindow(desktop.display, window, 320, 90);
        XSetWindowBackground(desktop.display, window, 0xc08020);
        XClearWindow(desktop.display, window);
        XSync(desktop.display, False);
        QVERIFY(grabber->update());
        QCOMPARE(sizeOf(*grabber), QSize(320, 90));
        QCOMPARE(colorAt(*grabber, 310, 80), QColor(0xc0, 0x80, 0x20));
        // Around windows that draw their own frame there is a shadow, which nobody wants to see.
        desktop.set(window, "_GTK_FRAME_EXTENTS", XA_CARDINAL, {10, 20, 5, 15});
        QVERIFY(grabber->update());
        QCOMPARE(sizeOf(*grabber), QSize(290, 70));

        // Minimized, it stays as it was.
        XUnmapWindow(desktop.display, window);
        XSync(desktop.display, False);
        QVERIFY(!grabber->update());
        grabber->idle();
        QCOMPARE(sizeOf(*grabber), QSize(290, 70));
        XMapWindow(desktop.display, window);
        XSync(desktop.display, False);
        grabber->update();
        QCOMPARE(colorAt(*grabber, 280, 60), QColor(0xc0, 0x80, 0x20));

        XDestroyWindow(desktop.display, window);
        XSync(desktop.display, False);
        QVERIFY_THROWS_EXCEPTION(SourceGone, grabber->update());
        QVERIFY_THROWS_EXCEPTION(SourceGone, grabber->idle());
        QVERIFY_THROWS_EXCEPTION(SourceGone, x11::grabWindow(static_cast<std::uint32_t>(window)));
    }

    void screensAreShownWithX11() {
        if (!qEnvironmentVariableIsSet("DISPLAY"))
            QSKIP("no X server");
        const Desktop desktop;
        desktop.movePointer({5, 5});
        // As if the second of two screens began there.
        QRect place{200, 100, 160, 120};
        const auto window = desktop.open("Window", {180, 80, 300, 300}, 0x2060a0);
        const auto grabber = x11::grabScreen([&place] { return place; });
        QVERIFY(grabber->update());
        QCOMPARE(sizeOf(*grabber), QSize(160, 120));
        QCOMPARE(colorAt(*grabber, 0, 0), QColor(0x20, 0x60, 0xa0));
        QVERIFY(!grabber->update());
        desktop.movePointer({280, 160});
        QVERIFY2(grabber->update(), "the pointer is on it");
        QCOMPARE(colorAt(*grabber, 0, 0), QColor(0x20, 0x60, 0xa0));
        // Half of it outside, once the screens have been arranged anew.
        place.moveTo(DisplayWidth(desktop.display, 0) - 80, 0);
        QVERIFY(grabber->update());
        QCOMPARE(sizeOf(*grabber), QSize(80, 120));
        place = {};
        QVERIFY(!grabber->update());
        XDestroyWindow(desktop.display, window);
    }

    void windowsAreListedWithX11() {
        if (!qEnvironmentVariableIsSet("DISPLAY"))
            QSKIP("no X server");
        const Desktop desktop;
        const auto titles = [] {
            QStringList result;
            for (const auto& window : x11::windows())
                result.append(window.title);
            result.sort();
            return result;
        };
        const auto front = [](::Window window) {
            const auto found = x11::inFront(static_cast<std::uint32_t>(window));
            return found ? found->title : QString{};
        };
        const auto main = desktop.open("Editor", {0, 0, 100, 100}, 0);
        const auto dialog = desktop.open("Save as", {0, 0, 50, 50}, 0);
        const auto panel = desktop.open("Panel", {0, 0, 100, 10}, 0);
        desktop.open("", {0, 0, 10, 10}, 0);
        const auto quiet = desktop.open("Quiet", {0, 0, 10, 10}, 0);
        desktop.set(main, "_NET_WM_PID", XA_CARDINAL, {4711});
        QCOMPARE(x11::programOf(static_cast<std::uint32_t>(main)), std::optional{4711});
        QCOMPARE(x11::programOf(static_cast<std::uint32_t>(dialog)), std::nullopt);
        desktop.set(dialog, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DIALOG");
        desktop.set(dialog, "WM_TRANSIENT_FOR", XA_WINDOW, {static_cast<long>(main)});
        desktop.set(panel, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DOCK");
        desktop.set(quiet, "_NET_WM_STATE", "_NET_WM_STATE_SKIP_TASKBAR");
        QCOMPARE(titles(), (QStringList{QStringLiteral("Editor"), QStringLiteral("Save as")}));
        QCOMPARE(front(main), QStringLiteral("Editor"));
        QCOMPARE(front(dialog), QStringLiteral("Editor"));
        QCOMPARE(front(panel), QString{});
        QVERIFY2(!x11::inFront(), "no window manager says which one it is");

        // With one, only what it knows counts.
        desktop.set(desktop.root(), "_NET_CLIENT_LIST", XA_WINDOW, {static_cast<long>(dialog), static_cast<long>(panel)});
        desktop.set(desktop.root(), "_NET_ACTIVE_WINDOW", XA_WINDOW, {static_cast<long>(dialog)});
        QCOMPARE(titles(), QStringList{QStringLiteral("Save as")});
        QCOMPARE(x11::inFront()->id, static_cast<std::uint32_t>(main));
        desktop.set(desktop.root(), "_NET_ACTIVE_WINDOW", XA_WINDOW, {0});
        QVERIFY(!x11::inFront());
        for (const auto* name : {"_NET_CLIENT_LIST", "_NET_ACTIVE_WINDOW"})
            XDeleteProperty(desktop.display, desktop.root(), desktop.atom(name));
        XSync(desktop.display, False);
    }

    void programsAreHeard_data() {
        QTest::addColumn<bool>("pipeWire");
        QTest::newRow("PulseAudio") << false;
        QTest::newRow("PipeWire") << true;
    }
    void programsAreHeard() {
        QFETCH(const bool, pipeWire);
        SoundServer server{pipeWire};
        if (!server.installed()) {
            QVERIFY2(!qEnvironmentVariableIsSet("CI"), "nobody would notice that this is never tested");
            QSKIP("no such server");
        }
        QTRY_VERIFY(server.ready());
        const OwnSound own{0.5f};
        auto music = std::make_unique<Player>(0.25f);
        {
            Player game{0.125f};
            const Listener all, one{game.program()};
            QTRY_VERIFY(all.hears(0.375f));
            QTRY_VERIFY(one.hears(0.125f));
            QTRY_COMPARE(SoundServer::recordings(), 3);
            const int soFar = one.samples();
            SoundServer::moveAll();
            QTRY_VERIFY(one.samples() > soFar + 48000);
            QTRY_VERIFY(all.hears(0.375f) && one.hears(0.125f));
            QTRY_COMPARE(SoundServer::recordings(), 3);
            // Neither one that ends nor one that begins disturbs the others.
            game.stop();
            QTRY_VERIFY(all.hears(0.25f));
            QTRY_COMPARE(SoundServer::recordings(), 1);
            const int before = one.samples();
            Player next{-0.5f};
            QTRY_VERIFY(all.hears(-0.25f));
            next.stop();
            music.reset();
            // Now there is nothing, and above all not the microphone.
            QTRY_COMPARE(SoundServer::recordings(), 0);
            QTest::qWait(300);
            QCOMPARE(SoundServer::recordings(), 0);
            QCOMPARE(one.samples(), before);
            QCOMPARE(all.ended(), -1);
            server.stop();
            QTRY_COMPARE(all.ended(), 1);
        }
        const Listener late;
        QTRY_COMPARE(late.ended(), 0);
    }

    void desktopShowsItsScreen_data() {
        QTest::addColumn<bool>("redFirst");
        QTest::newRow("BGRx") << false;
        QTest::newRow("RGBx") << true;
    }
    void desktopShowsItsScreen() {
        QFETCH(const bool, redFirst);
        const auto color = [redFirst](QRgb value) {
            return redFirst ? QColor(qBlue(value), qGreen(value), qRed(value)) : QColor(value);
        };
        PipeWire service;
        if (!service.installed()) {
            QVERIFY2(!qEnvironmentVariableIsSet("CI"), "nobody would notice that this is never tested");
            QSKIP("no PipeWire");
        }
        QTRY_VERIFY2(service.running(), "PipeWire does not start here");
        ShownScreen screen{{64, 48}, redFirst ? SPA_VIDEO_FORMAT_RGBx : SPA_VIDEO_FORMAT_BGRx};
        QTRY_VERIFY(screen.node() != SPA_ID_INVALID);
        CastPortal portal{service};
        portal.node = screen.node();
        QVERIFY(ScreenCast::supported());

        std::optional<std::optional<ScreenCapture::Source>> chosen;
        QString why;
        const auto ask = [&] {
            chosen.reset();
            ScreenCapture::ask(this, [&](const std::optional<ScreenCapture::Source>& source, const QString& reason) {
                chosen = source;
                why = reason;
            });
        };
        // Whoever closes the window of the desktop need not be told what they did.
        portal.result = 1;
        ask();
        QTRY_VERIFY(chosen);
        QVERIFY(!*chosen && why.isEmpty());
        QTRY_COMPARE(portal.session.closed, 1);
        portal.result = 2;
        ask();
        QTRY_VERIFY(chosen);
        QVERIFY(!*chosen && !why.isEmpty());

        portal.result = 0;
        portal.kind = 2;
        ask();
        QTRY_VERIFY(chosen);
        QVERIFY2(*chosen, qPrintable(why));
        QCOMPARE(portal.wanted.value(QStringLiteral("types")).toUInt(), 3u);
        QCOMPARE(portal.wanted.value(QStringLiteral("cursor_mode")).toUInt(), 2u);
        QCOMPARE(portal.wanted.value(QStringLiteral("multiple")).toBool(), false);
        const auto window = **chosen;
        QVERIFY(ScreenCapture::isWindow(window));
        QVERIFY(!ScreenCapture::hasToAsk(window));
        QVERIFY(ScreenCapture::same(window, window));
        portal.kind = 1;
        ask();
        QTRY_VERIFY(chosen && *chosen);
        QVERIFY(!ScreenCapture::isWindow(**chosen));
        QVERIFY(!ScreenCapture::same(window, **chosen));

        const auto cast = std::any_cast<std::shared_ptr<ScreenCast>>(window.window);
        {
            const auto grabber = cast->grab(30);
            // Each picture is new only once.
            const auto next = [&] { return QTest::qWaitFor([&] { return grabber->update(); }); };
            QTRY_VERIFY(screen.watched());
            screen.show(0xff2060a0, 0xffc08020);
            QVERIFY(next());
            QCOMPARE(sizeOf(*grabber), QSize(64, 48));
            QCOMPARE(colorAt(*grabber, 0, 0), color(0xff2060a0));
            QCOMPARE(colorAt(*grabber, 63, 47), color(0xffc08020));
            QVERIFY(!grabber->update());
            // Only the pointer has moved, or something went wrong: the picture stays.
            screen.show(0, 0, {}, true);
            QTest::qWait(100);
            QVERIFY(!grabber->update());
            // A window is a part of it, even if that claims to be larger.
            screen.show(0xff112233, 0xff445566, {10, 20, 30, 15});
            QVERIFY(next());
            QCOMPARE(sizeOf(*grabber), QSize(30, 15));
            QCOMPARE(colorAt(*grabber, 0, 0), color(0xff112233));
            QCOMPARE(colorAt(*grabber, 29, 14), color(0xff445566));
            screen.show(0xff112233, 0xff445566, {60, 40, 1000, 1000});
            QVERIFY(next());
            QCOMPARE(sizeOf(*grabber), QSize(4, 8));
            // Nobody watches for a while.
            grabber->idle();
            QTRY_VERIFY(!screen.watched());
            grabber->update();
            QTRY_VERIFY(screen.watched());
        }
        QTRY_VERIFY(!screen.watched());

        // As the client uses it, until the window is closed.
        openspeak::ScreenEngine engine;
        ScreenCapture capture{engine};
        QSignalSpy failed{&capture, &ScreenCapture::failed};
        capture.start(window, 30);
        QTest::qWait(300);
        QCOMPARE(failed.size(), 0);
        Q_EMIT portal.session.Closed({});
        QTRY_COMPARE(failed.size(), 1);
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

    void messagesAreShown() {
        const Variable token{"XDG_ACTIVATION_TOKEN", {}};
        {
            MessageServer desktop{{QStringLiteral("body"), QStringLiteral("body-markup"), QStringLiteral("actions")}};
            Notifications messages;
            QSignalSpy clicked{&messages, &Notifications::clicked};
            QTRY_COMPARE(desktop.asked, 1);
            messages.show(QStringLiteral("Ben to you"), QStringLiteral("<b>1 & 2</b>"));
            QTRY_COMPARE(desktop.titles, QStringList{QStringLiteral("Ben to you")});
            // What others write is no markup.
            QCOMPARE(desktop.texts.last(), QStringLiteral("&lt;b&gt;1 &amp; 2&lt;/b&gt;"));
            QCOMPARE(desktop.actions.value(0), QStringLiteral("default"));
            QCOMPARE(desktop.hints.value(QStringLiteral("suppress-sound")).toBool(), true);
            QTest::qWait(100);

            // Others show messages as well.
            Q_EMIT desktop.ActivationToken(7, QStringLiteral("theirs"));
            Q_EMIT desktop.ActionInvoked(7, QStringLiteral("default"));
            QTest::qWait(100);
            QCOMPARE(clicked.size(), 0);
            QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));
            // A click brings the window to the front, for which Wayland wants to see this.
            Q_EMIT desktop.ActivationToken(101, QStringLiteral("ours"));
            Q_EMIT desktop.ActionInvoked(101, QStringLiteral("default"));
            QTRY_COMPARE(clicked.size(), 1);
            QCOMPARE(qgetenv("XDG_ACTIVATION_TOKEN"), QByteArray{"ours"});
            Q_EMIT desktop.NotificationClosed(101, 2);
            Q_EMIT desktop.ActionInvoked(101, QStringLiteral("default"));
            QTest::qWait(100);
            QCOMPARE(clicked.size(), 1);
        }
        // One that shows the text as it is, and tells about nothing.
        MessageServer simple{{QStringLiteral("body")}};
        Notifications messages;
        QTRY_COMPARE(simple.asked, 1);
        QTest::qWait(100);
        messages.show(QStringLiteral("Ben to you"), QStringLiteral("1 & 2"));
        QTRY_COMPARE(simple.texts, QStringList{QStringLiteral("1 & 2")});
        QVERIFY(simple.actions.isEmpty());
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

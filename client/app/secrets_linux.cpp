#include "app/secrets.hpp"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QTimer>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <memory>
#include <optional>

#include "app/secrets_linux.hpp"
#include "core/log.hpp"

namespace openspeak::app {

QDBusArgument& operator<<(QDBusArgument& argument, const KeyringSecret& secret) {
    argument.beginStructure();
    argument << secret.session << secret.parameters << secret.value << secret.contentType;
    argument.endStructure();
    return argument;
}

const QDBusArgument& operator>>(const QDBusArgument& argument, KeyringSecret& secret) {
    argument.beginStructure();
    argument >> secret.session >> secret.parameters >> secret.value >> secret.contentType;
    argument.endStructure();
    return argument;
}

namespace {

/// GNOME Keyring, KWallet and KeePassXC all speak this.
constexpr QLatin1StringView kService{"org.freedesktop.secrets"};
constexpr QLatin1StringView kRoot{"/org/freedesktop/secrets"};
constexpr QLatin1StringView kDefaultCollection{"/org/freedesktop/secrets/aliases/default"};
constexpr int kTimeoutMs = 5000;
/// For whoever has to type in the password of the keyring.
constexpr int kPromptMs = 120'000;

constexpr int kKeySize = 32;
constexpr int kNonceSize = 12;
constexpr int kTagSize = 16;
/// Before everything that is encrypted here, should it ever have to look different.
constexpr QByteArrayView kFormat{"k1:"};

using Attributes = QMap<QString, QString>;
Attributes attributes() {
    return {{QStringLiteral("application"), QStringLiteral("OpenSpeak")},
            {QStringLiteral("purpose"), QStringLiteral("key for saved passwords")}};
}

/// The answer of the keyring, or nothing if it refuses or is not there.
std::optional<QVariantList> ask(const QString& path, const char* interface, const char* method,
                                const QVariantList& arguments) {
    auto message = QDBusMessage::createMethodCall(kService, path, QLatin1StringView{interface}, QLatin1StringView{method});
    message.setArguments(arguments);
    const auto answer = QDBusConnection::sessionBus().call(message, QDBus::Block, kTimeoutMs);
    if (answer.type() == QDBusMessage::ReplyMessage)
        return answer.arguments();
    log::info(std::string{"keyring: "} + method + ": " + answer.errorMessage().toStdString());
    return std::nullopt;
}

/// Lets the keyring ask the user for something. True if they agreed.
bool prompt(const QDBusObjectPath& path) {
    if (path.path() == QStringLiteral("/"))
        return true;
    KeyringPrompt waiting;
    QEventLoop loop;
    QObject::connect(&waiting, &KeyringPrompt::done, &loop, &QEventLoop::quit);
    QTimer::singleShot(kPromptMs, &loop, &QEventLoop::quit);
    auto bus = QDBusConnection::sessionBus();
    const QString interface = QStringLiteral("org.freedesktop.Secret.Prompt");
    if (!bus.connect(kService, path.path(), interface, QStringLiteral("Completed"), &waiting,
                     SLOT(completed(bool, QDBusVariant))) ||
        !ask(path.path(), "org.freedesktop.Secret.Prompt", "Prompt", {QString{}}))
        return false;
    if (!waiting.finished)
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    return waiting.finished && !waiting.dismissed;
}

QList<QDBusObjectPath> paths(const QVariant& value) { return qdbus_cast<QList<QDBusObjectPath>>(value); }

/// The key that was stored, or a new one that is stored now.
QByteArray fetchKey() {
    qDBusRegisterMetaType<KeyringSecret>();
    qDBusRegisterMetaType<Attributes>();
    if (!QDBusConnection::sessionBus().isConnected())
        return {};
    const auto opened = ask(kRoot, "org.freedesktop.Secret.Service", "OpenSession",
                            {QStringLiteral("plain"), QVariant::fromValue(QDBusVariant{QString{}})});
    if (!opened || opened->size() != 2)
        return {};
    const auto session = opened->at(1).value<QDBusObjectPath>();

    const auto found = ask(kRoot, "org.freedesktop.Secret.Service", "SearchItems", {QVariant::fromValue(attributes())});
    if (!found || found->size() != 2)
        return {};
    auto items = paths(found->at(0));
    if (const auto locked = paths(found->at(1)); items.isEmpty() && !locked.isEmpty()) {
        const auto unlocked =
            ask(kRoot, "org.freedesktop.Secret.Service", "Unlock", {QVariant::fromValue(locked)});
        // Never a new key then: it would replace the one that everything stored needs.
        if (!unlocked || unlocked->size() != 2 || !prompt(unlocked->at(1).value<QDBusObjectPath>()))
            return {};
        items = locked;
    }
    if (!items.isEmpty()) {
        const auto secret = ask(items.first().path(), "org.freedesktop.Secret.Item", "GetSecret",
                                {QVariant::fromValue(session)});
        return secret && !secret->isEmpty() ? qdbus_cast<KeyringSecret>(secret->first()).value : QByteArray{};
    }

    QByteArray key(kKeySize, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(key.data()), kKeySize) != 1)
        return {};
    // It may be locked, or not be there yet when somebody has never used a keyring.
    const QList<QDBusObjectPath> collection{QDBusObjectPath{kDefaultCollection}};
    const auto unlocked = ask(kRoot, "org.freedesktop.Secret.Service", "Unlock", {QVariant::fromValue(collection)});
    if (!unlocked || unlocked->size() != 2 || !prompt(unlocked->at(1).value<QDBusObjectPath>()))
        return {};
    const QVariantMap properties{
        {QStringLiteral("org.freedesktop.Secret.Item.Label"), QStringLiteral("OpenSpeak: key for saved passwords")},
        {QStringLiteral("org.freedesktop.Secret.Item.Attributes"), QVariant::fromValue(attributes())}};
    const auto created =
        ask(kDefaultCollection, "org.freedesktop.Secret.Collection", "CreateItem",
            {properties, QVariant::fromValue(KeyringSecret{session, {}, key, QStringLiteral("application/octet-stream")}),
             true});
    if (!created || created->size() != 2 || !prompt(created->at(1).value<QDBusObjectPath>()))
        return {};
    return key;
}

/// Asked for once, when it is needed for the first time: whoever said no is not asked again and again.
const QByteArray& key() {
    static const QByteArray result = [] {
        auto fetched = fetchKey();
        if (fetched.size() != kKeySize) {
            log::info("keyring: there is none that can be used, so passwords are not saved");
            fetched.clear();
        }
        return fetched;
    }();
    return result;
}

struct FreeCipher {
    void operator()(EVP_CIPHER_CTX* cipher) const { EVP_CIPHER_CTX_free(cipher); }
};
const unsigned char* bytes(QByteArrayView view) { return reinterpret_cast<const unsigned char*>(view.data()); }

}  // namespace

QByteArray sealWith(const QByteArray& key, const QByteArray& plain) {
    QByteArray sealed{kFormat.data(), kFormat.size()};
    sealed.resize(kFormat.size() + kNonceSize + plain.size() + kTagSize);
    auto* nonce = reinterpret_cast<unsigned char*>(sealed.data()) + kFormat.size();
    auto* text = nonce + kNonceSize;
    const std::unique_ptr<EVP_CIPHER_CTX, FreeCipher> cipher{EVP_CIPHER_CTX_new()};
    int size = 0;
    if (key.size() != kKeySize || !cipher || RAND_bytes(nonce, kNonceSize) != 1 ||
        EVP_EncryptInit_ex(cipher.get(), EVP_aes_256_gcm(), nullptr, bytes(key), nonce) != 1 ||
        EVP_EncryptUpdate(cipher.get(), text, &size, bytes(plain), static_cast<int>(plain.size())) != 1 ||
        EVP_EncryptFinal_ex(cipher.get(), text + size, &size) != 1 ||
        EVP_CIPHER_CTX_ctrl(cipher.get(), EVP_CTRL_GCM_GET_TAG, kTagSize, text + plain.size()) != 1)
        return {};
    return sealed;
}

QByteArray openWith(const QByteArray& key, const QByteArray& sealed) {
    if (key.size() != kKeySize || !sealed.startsWith(kFormat) ||
        sealed.size() < kFormat.size() + kNonceSize + kTagSize)
        return {};
    const auto nonce = QByteArrayView{sealed}.sliced(kFormat.size(), kNonceSize);
    const auto text = QByteArrayView{sealed}.sliced(kFormat.size() + kNonceSize).chopped(kTagSize);
    auto tag = sealed.last(kTagSize);
    QByteArray plain(text.size(), '\0');
    auto* out = reinterpret_cast<unsigned char*>(plain.data());
    const std::unique_ptr<EVP_CIPHER_CTX, FreeCipher> cipher{EVP_CIPHER_CTX_new()};
    int size = 0;
    if (!cipher || EVP_DecryptInit_ex(cipher.get(), EVP_aes_256_gcm(), nullptr, bytes(key), bytes(nonce)) != 1 ||
        EVP_DecryptUpdate(cipher.get(), out, &size, bytes(text), static_cast<int>(text.size())) != 1 ||
        EVP_CIPHER_CTX_ctrl(cipher.get(), EVP_CTRL_GCM_SET_TAG, kTagSize, tag.data()) != 1 ||
        EVP_DecryptFinal_ex(cipher.get(), out + size, &size) != 1)
        return {};
    return plain;
}

QByteArray fetchKeyringKey() { return fetchKey(); }

bool canProtect() {
    static const bool result = [] {
        const auto* bus = QDBusConnection::sessionBus().interface();
        return bus && (bus->isServiceRegistered(kService).value() ||
                       bus->activatableServiceNames().value().contains(kService));
    }();
    return result;
}
QByteArray protect(const QByteArray& plain) { return canProtect() ? sealWith(key(), plain) : QByteArray{}; }
QByteArray unprotect(const QByteArray& sealed) {
    // Without anything to read, nobody needs to be asked for the password of a keyring.
    return sealed.startsWith(kFormat) && canProtect() ? openWith(key(), sealed) : QByteArray{};
}
QByteArray protectProfile(const QByteArray& plain) { return plain; }
QByteArray unprotectProfile(const QByteArray& sealed) { return sealed; }

void keepSettingsPrivate() {
    const auto path = QSettings{}.fileName();
    QDir{}.mkpath(QFileInfo{path}.path());
    // Made before Qt does, which would let others read it. It keeps the permissions there are.
    const int file = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (file < 0 || ::fchmod(file, S_IRUSR | S_IWUSR) != 0)
        log::warning("others may be able to read the settings");
    if (file >= 0)
        ::close(file);
}

}  // namespace openspeak::app

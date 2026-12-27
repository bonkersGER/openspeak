#include "app/profile_store.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>

#include "app/secrets.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

/// lupdate files texts outside of classes under the namespace.
QString tr(const char* text) { return QCoreApplication::translate("openspeak::app", text); }

QString defaultName() {
    const auto user = qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER"));
    return user.trimmed().left(32);
}

QByteArray sealedSecret() {
    return QByteArray::fromBase64(QSettings{}.value(QStringLiteral("profile/secret")).toByteArray());
}

/// Tells that a profile only lasts until the program ends, if so.
void saveOrTell(QWidget* parent, const Profile& profile) {
    if (!saveProfile(profile))
        QMessageBox::warning(parent, tr("Profile"),
                             tr("Your profile could not be saved on this computer. After a restart you would be "
                                "somebody else for the servers, so export it in the settings."));
}

}  // namespace

std::optional<Profile> loadProfile() {
    const QSettings store;
    const auto sealed = sealedSecret();
    if (sealed.isEmpty())
        return std::nullopt;
    const auto secret = unprotectProfile(sealed);
    if (secret.size() != 32) {
        log::warning("the saved profile cannot be read, for example as it comes from another Windows user");
        return std::nullopt;
    }
    Profile profile;
    std::copy(secret.begin(), secret.end(), profile.secret.begin());
    profile.name = store.value(QStringLiteral("profile/name")).toString().toStdString();
    return profile;
}

bool saveProfile(const Profile& profile) {
    keepSettingsPrivate();
    QSettings store;
    // One that cannot be read may still be readable for somebody else, or later.
    if (const auto before = sealedSecret(); !before.isEmpty() && unprotectProfile(before).size() != 32)
        store.setValue(QStringLiteral("profile/unreadable-") +
                           QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss")),
                       before.toBase64());
    const QByteArray secret{reinterpret_cast<const char*>(profile.secret.data()),
                            static_cast<qsizetype>(profile.secret.size())};
    const auto sealed = protectProfile(secret);
    if (sealed.isEmpty()) {
        log::error("the profile cannot be encrypted, so it is not saved");
        return false;
    }
    store.setValue(QStringLiteral("profile/secret"), sealed.toBase64());
    store.setValue(QStringLiteral("profile/name"), QString::fromStdString(profile.name));
    store.sync();
    if (store.status() != QSettings::NoError) {
        log::error("the settings cannot be written, so the profile is not saved");
        return false;
    }
    return true;
}

Profile ensureProfile(QWidget* parent, const QString& nickname) {
    if (auto profile = loadProfile())
        return *profile;
    if (!sealedSecret().isEmpty())
        QMessageBox::warning(parent, tr("Profile"),
                             tr("The profile on this computer cannot be read, for example as it comes from another "
                                "Windows user. OpenSpeak creates a new one, and servers do not know you by it yet. "
                                "If you have exported the old one, import it in the settings."));
    else
        QMessageBox::information(parent, tr("Welcome to OpenSpeak"),
                                 tr("OpenSpeak creates a profile for you on this computer. Servers recognize "
                                    "you by it, without a password."));
    auto name = nickname.trimmed().left(32);
    if (name.isEmpty())
        name = defaultName().isEmpty() ? QStringLiteral("Guest") : defaultName();
    auto profile = Profile::create(name.toStdString());
    saveOrTell(parent, profile);
    log::info("created a new profile");
    return profile;
}

bool exportProfileTo(QWidget* parent, const Profile& profile) {
    bool ok = false;
    const auto password =
        QInputDialog::getText(parent, tr("Export profile"),
                              tr("Choose a password for the file. You need it to import the profile on "
                                 "another computer. Whoever has the file and the password can be you."),
                              QLineEdit::Password, {}, &ok);
    if (!ok)
        return false;
    if (password.size() < 8) {
        QMessageBox::warning(parent, tr("Export profile"), tr("The password needs at least 8 characters."));
        return false;
    }
    const auto again = QInputDialog::getText(parent, tr("Export profile"), tr("Enter the password again."),
                                             QLineEdit::Password, {}, &ok);
    if (!ok)
        return false;
    if (again != password) {
        QMessageBox::warning(parent, tr("Export profile"), tr("The passwords differ."));
        return false;
    }
    const auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const auto path = QFileDialog::getSaveFileName(parent, tr("Export profile"),
                                                   folder + QStringLiteral("/OpenSpeak profile.ospprofile"),
                                                   tr("OpenSpeak profile (*.ospprofile)"));
    if (path.isEmpty())
        return false;
    // An export there before is only replaced once the new one is complete.
    QSaveFile file{path};
    const auto text = QByteArray::fromStdString(exportProfile(profile, password.toStdString()));
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit()) {
        QMessageBox::warning(parent, tr("Export profile"), tr("The file cannot be written."));
        return false;
    }
    log::info("exported the profile");
    return true;
}

std::optional<Profile> importProfileFrom(QWidget* parent) {
    const auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const auto path = QFileDialog::getOpenFileName(parent, tr("Import profile"), folder,
                                                   tr("OpenSpeak profile (*.ospprofile)"));
    if (path.isEmpty())
        return std::nullopt;
    QFile file{path};
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024) {
        QMessageBox::warning(parent, tr("Import profile"), tr("The file cannot be read."));
        return std::nullopt;
    }
    const auto text = file.readAll().toStdString();
    bool ok = false;
    const auto password = QInputDialog::getText(parent, tr("Import profile"), tr("Password of the file:"),
                                                QLineEdit::Password, {}, &ok);
    if (!ok)
        return std::nullopt;
    auto profile = importProfile(text, password.toStdString());
    if (profile)
        saveOrTell(parent, *profile);
    else
        QMessageBox::warning(parent, tr("Import profile"),
                             tr("This is no OpenSpeak profile, or the password is wrong."));
    return profile;
}

}  // namespace openspeak::app

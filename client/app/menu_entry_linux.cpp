#include "app/menu_entry.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMessageBox>
#include <QProcess>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#include "core/log.hpp"

namespace openspeak::app::menu {
namespace {

/// Tells ours from one that somebody wrote by hand, and which file it starts.
constexpr QByteArrayView kOurs{"X-OpenSpeak-AppImage="};

QString id() { return QGuiApplication::desktopFileName(); }
QString appImage() { return qEnvironmentVariable("APPIMAGE"); }
/// What the AppImage brings along.
QString brought(const QString& file) { return qEnvironmentVariable("APPDIR") + QStringLiteral("/usr/share/") + file; }
QString home(const QString& file) {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u'/' + file;
}
QString entryName() { return QStringLiteral("applications/%1.desktop").arg(id()); }
QString iconName() { return QStringLiteral("icons/hicolor/scalable/apps/%1.svg").arg(id()); }

QByteArray content(const QString& path) {
    QFile file{path};
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool write(const QString& path, const QByteArray& content) {
    if (!QDir{}.mkpath(QFileInfo{path}.path()))
        return false;
    QSaveFile file{path};
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.commit();
}

/// Which file the entry there is starts, or empty if there is none of ours.
QString started() {
    for (const auto& line : content(home(entryName())).split('\n'))
        if (line.startsWith(kOurs))
            return QString::fromUtf8(line.sliced(kOurs.size()));
    return {};
}

/// The entry that packages would install, but for this file.
QByteArray entry() {
    QByteArray result;
    for (const auto& line : content(brought(entryName())).trimmed().split('\n')) {
        if (line.startsWith("Exec="))
            // Without the file, the entry disappears.
            result += "Exec=" + quoted(appImage()).toUtf8() + " %u\nTryExec=" +
                      appImage().replace(u'\\', QStringLiteral("\\\\")).toUtf8() + '\n' +
                      kOurs.toByteArray() + appImage().toUtf8() + '\n';
        else
            result += line + '\n';
    }
    return result;
}

/// Desktops look for programs that open links in a list of their own.
void updateList() {
    const auto program = QStandardPaths::findExecutable(QStringLiteral("update-desktop-database"));
    if (!program.isEmpty())
        QProcess::startDetached(program, {home(QStringLiteral("applications"))});
}

}  // namespace

QString quoted(const QString& path) {
    QString result{u'"'};
    for (const auto c : path) {
        // First for the shell-like rules of this line, and then for those of the whole file.
        if (c == u'"' || c == u'`' || c == u'$')
            result += QStringLiteral("\\\\");
        else if (c == u'\\')
            result += QStringLiteral("\\\\\\");
        else if (c == u'%')
            result += u'%';
        result += c;
    }
    return result + u'"';
}

bool possible() {
    if (appImage().isEmpty() || !QFileInfo::exists(brought(entryName())) || appImage().contains(u'\n'))
        return false;
    const auto there = QStandardPaths::locate(QStandardPaths::GenericDataLocation, entryName());
    return there.isEmpty() || !started().isEmpty();
}

bool exists() { return !started().isEmpty(); }

bool add() {
    const auto wanted = entry();
    // The picture first: some desktops look for it only when they see the entry for the first time.
    if (wanted.isEmpty() || !write(home(iconName()), content(brought(iconName()))) || !write(home(entryName()), wanted)) {
        log::warning("the entry for the menu of programs cannot be written");
        return false;
    }
    log::info("the menu of programs has OpenSpeak now");
    updateList();
    return true;
}

void remove() {
    if (!exists())
        return;
    QFile::remove(home(entryName()));
    QFile::remove(home(iconName()));
    updateList();
}

bool offerOnce() {
    const auto asked = QStringLiteral("menu/asked");
    if (!possible() || exists() || QSettings{}.value(asked).toBool())
        return false;
    QMessageBox question{QMessageBox::Question, QStringLiteral("OpenSpeak"),
                         QCoreApplication::translate("openspeak::app",
                                                     "Shall your menu of programs have OpenSpeak? Then links to servers "
                                                     "work as well, and with Wayland also keys while another program is "
                                                     "in front. You can change it in the settings."),
                         QMessageBox::Yes | QMessageBox::No};
    question.setDefaultButton(QMessageBox::Yes);
    const auto answer = question.exec();
    QSettings{}.setValue(asked, true);
    return answer == QMessageBox::Yes && add();
}

void refresh() {
    const auto other = started();
    if (other.isEmpty() || !possible())
        return;
    // Of two AppImages, the one that made the entry keeps it.
    if (other != appImage() && QFileInfo::exists(other))
        return;
    if (content(home(entryName())) != entry())
        add();
}

}  // namespace openspeak::app::menu

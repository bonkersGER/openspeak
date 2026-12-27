#pragma once

#include <QString>

/// The entry of OpenSpeak in the menu of programs. On Windows the installer makes it. On Linux, a
/// program in a single file has to do so itself. Links of openspeak:// need it as well, and desktops
/// with Wayland only give keys to programs that have one.
namespace openspeak::app::menu {

/// Whether this program can make one: it is an AppImage, and there is none of a package.
bool possible();
/// Whether there is one of ours, for this AppImage or another.
bool exists();
/// False if it could not be written.
bool add();
void remove();
/// Asks the user, unless that has been done before. True if there is an entry since then.
bool offerOnce();
/// Corrects the one there is, if this file has been moved or is another version.
void refresh();

/// A path as the line "Exec" wants it.
QString quoted(const QString& path);

}  // namespace openspeak::app::menu

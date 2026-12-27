#pragma once

#include <QByteArray>

namespace openspeak::app {

/// Whether the system offers something for protect(), so that it makes sense to offer keeping a
/// password. On Linux this is a keyring.
bool canProtect();
/// Encrypts something for this user of this computer; empty if that fails. A keyring may first ask
/// for its own password, and the user may refuse.
QByteArray protect(const QByteArray& plain);
/// Empty if somebody else protected it.
QByteArray unprotect(const QByteArray& sealed);

/// The same for the secret of the profile, which must not get lost. On Linux it stays as it is in the
/// settings, which only their owner can read, like a key for SSH: another desktop has another keyring,
/// and whoever changed over would be a stranger to all servers.
QByteArray protectProfile(const QByteArray& plain);
QByteArray unprotectProfile(const QByteArray& sealed);
/// Before any of that is written to the settings: makes sure that nobody else can read them.
void keepSettingsPrivate();

}  // namespace openspeak::app

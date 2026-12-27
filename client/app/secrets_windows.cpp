#include "app/secrets.hpp"

#include <windows.h>
#include <dpapi.h>

namespace openspeak::app {

bool canProtect() { return true; }

QByteArray protect(const QByteArray& plain) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"OpenSpeak", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    QByteArray sealed{reinterpret_cast<const char*>(out.pbData), static_cast<qsizetype>(out.cbData)};
    LocalFree(out.pbData);
    return sealed;
}

QByteArray unprotect(const QByteArray& sealed) {
    DATA_BLOB in{static_cast<DWORD>(sealed.size()), reinterpret_cast<BYTE*>(const_cast<char*>(sealed.data()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    QByteArray plain{reinterpret_cast<const char*>(out.pbData), static_cast<qsizetype>(out.cbData)};
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
}

QByteArray protectProfile(const QByteArray& plain) { return protect(plain); }
QByteArray unprotectProfile(const QByteArray& sealed) { return unprotect(sealed); }
void keepSettingsPrivate() {}  // Everybody has a registry of their own.

}  // namespace openspeak::app

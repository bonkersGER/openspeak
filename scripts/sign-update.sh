#!/usr/bin/env bash
# Signs an installer for the clients that update themselves, and writes the signature next to it,
# into <installer>.sig. Needs OpenSSL 3, which also comes with Git for Windows:
#   scripts/sign-update.sh openspeak-update.pem OpenSpeak-Setup-1.2.3.exe
# How to make the key, and how clients check it: docs/signing-updates.md
set -euo pipefail
[ $# -eq 2 ] || { echo "usage: $0 <private key> OpenSpeak-Setup-<version>.exe" >&2; exit 1; }
key=$1
installer=$2
name=$(basename "$installer")
version=${name#OpenSpeak-Setup-}
version=${version%.exe}
[[ $name == OpenSpeak-Setup-*.exe && $version =~ ^[0-9]+(\.[0-9]+)*$ ]] ||
    { echo "$name is not named like an installer" >&2; exit 1; }

# The version is signed as well, so that nobody can offer an old installer as a new one.
# The same text as in signedText() in client/app/updates.cpp.
temp=$(mktemp -d)
trap 'rm -rf -- "${temp:?}"' EXIT
hash=$(sha256sum <"$installer" | cut -d ' ' -f 1)
printf 'openspeak update v1\n%s\n%s' "$version" "$hash" >"$temp/text"
openssl pkeyutl -sign -rawin -inkey "$key" -in "$temp/text" -out "$temp/signature"
openssl base64 -A -in "$temp/signature" -out "$installer.sig"
echo "$installer.sig, to be checked with the public key"
openssl pkey -in "$key" -pubout -outform DER | tail -c 32 | openssl base64

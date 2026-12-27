#!/usr/bin/env bash
# Builds and tests the client on Linux. Fetches vcpkg and Qt into .tools on first use.
# README.md lists the system packages this needs.
#
# With OPENSPEAK_TRIPLET=x64-linux-release, dependencies are built without their debug
# variant, which takes half the time.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)

# One commit instead of the whole history: the one vcpkg.json asks for.
export VCPKG_ROOT="$root/.tools/vcpkg"
baseline=$(sed -n 's/.*"builtin-baseline": "\([0-9a-f]*\)".*/\1/p' "$root/client/vcpkg.json")
# HEAD only changes once everything is checked out, so an interrupted run is noticed.
if [ ! -d "$VCPKG_ROOT/.git" ] || [ "$(git -C "$VCPKG_ROOT" rev-parse --verify --quiet HEAD)" != "$baseline" ]; then
    git init --quiet "$VCPKG_ROOT"
    git -C "$VCPKG_ROOT" fetch --quiet --depth 1 https://github.com/microsoft/vcpkg "$baseline"
    git -C "$VCPKG_ROOT" checkout --quiet --force --detach FETCH_HEAD
    rm -f "$VCPKG_ROOT/vcpkg"  # Every version wants its own program.
fi
if [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
    "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
fi

# The Qt of many distributions is too old.
python3 "$root/scripts/get-qt.py" linux

cd "$root/client"
cmake --preset linux ${OPENSPEAK_TRIPLET:+"-DVCPKG_TARGET_TRIPLET=$OPENSPEAK_TRIPLET"}
cmake --build --preset linux
# The tests need neither a screen nor a sound card. An X server without a screen lets them press keys.
# It must not start afresh whenever nobody is connected, as whoever comes then is turned away.
screen=()
if [ -z "${DISPLAY:-}" ] && command -v xvfb-run >/dev/null; then
    screen=(xvfb-run --auto-servernum --server-args='-screen 0 1280x1024x24 -noreset')
fi
QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen} "${screen[@]}" ctest --preset linux

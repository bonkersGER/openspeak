#!/usr/bin/env bash
# Starts the AppImage as somebody on another distribution would, with X11 and with Wayland, neither
# of which needs a screen here: test-appimage.sh OpenSpeak-x.y.z-x86_64.AppImage
# Needs Xvfb, xwininfo and weston, and what .github/workflows/client.yml installs for each distribution.
set -euo pipefail
image=$(readlink -f "$1")
temp=$(mktemp -d)
jobs=()
trap 'kill "${jobs[@]}" 2>/dev/null || true; wait 2>/dev/null || true; rm -rf -- "${temp:?}"' EXIT
mkdir -m 700 "$temp/home" "$temp/run"
export HOME=$temp/home XDG_RUNTIME_DIR=$temp/run LC_ALL=C.UTF-8
unset DISPLAY WAYLAND_DISPLAY XDG_CONFIG_HOME XDG_DATA_HOME

echo '--- the version, which also finds missing plugins'
# Mounting it needs FUSE, which containers do not have.
QT_QPA_PLATFORM=offscreen "$image" --appimage-extract-and-run --version | tee "$temp/version"
grep -qF -- "-$(cut -d' ' -f2 "$temp/version")-" <<<"$(basename "$image")" || { echo 'of another version than its name' >&2; exit 1; }

(cd "$temp" && "$image" --appimage-extract >/dev/null)
# As if the question for the menu of programs had been answered, which comes before the window.
mkdir -p "$HOME/.config/OpenSpeak"
printf '[menu]\nasked=true\n' >"$HOME/.config/OpenSpeak/OpenSpeak.conf"

# Waits until a command succeeds.
within() {
    for _ in $(seq "$1"); do
        if "${@:2}"; then return 0; fi
        sleep 1
    done
    return 1
}
# Starts the program, and waits for its window as the given command sees it.
window() {
    local name=$1; shift
    "$temp/squashfs-root/AppRun" >"$temp/$name.log" 2>&1 &
    local program=$!
    jobs+=("$program")
    if ! within 30 "$@"; then
        echo "no window with $name" >&2; cat "$temp/$name.log" >&2; exit 1
    fi
    sleep 3
    kill -0 "$program" 2>/dev/null || { echo "it ended by itself with $name" >&2; cat "$temp/$name.log" >&2; exit 1; }
    kill "$program"; wait "$program" 2>/dev/null || true
    echo "a window with $name"
}

echo '--- X11'
Xvfb :77 -screen 0 1280x800x24 >"$temp/xvfb.log" 2>&1 &
jobs+=($!)
within 20 test -S /tmp/.X11-unix/X77 || { cat "$temp/xvfb.log" >&2; exit 1; }
x_window() { xwininfo -display :77 -root -tree 2>/dev/null | grep -q '"OpenSpeak"'; }
DISPLAY=:77 window X11 x_window

echo '--- Wayland'
# Its name was longer before Weston 11.
for backend in headless headless-backend.so; do
    weston --backend="$backend" --socket=openspeak-test --idle-time=0 >"$temp/weston.log" 2>&1 &
    jobs+=($!)
    if within 5 test -S "$XDG_RUNTIME_DIR/openspeak-test"; then break; fi
done
[ -S "$XDG_RUNTIME_DIR/openspeak-test" ] || { cat "$temp/weston.log" >&2; exit 1; }
wayland_window() { grep -q 'set_title("OpenSpeak")' "$temp/Wayland.log"; }
WAYLAND_DISPLAY=openspeak-test XDG_SESSION_TYPE=wayland WAYLAND_DEBUG=1 window Wayland wayland_window
echo 'all passed'

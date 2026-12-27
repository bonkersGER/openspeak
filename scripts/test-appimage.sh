#!/usr/bin/env bash
# Starts the AppImage as somebody on another distribution would, with X11 and with Wayland, neither
# of which needs a screen here, and lets it update itself: test-appimage.sh OpenSpeak-x86_64.AppImage
# Needs Xvfb, xwininfo, xdotool, weston and Python, and what .github/workflows/client.yml installs for
# each distribution.
set -euo pipefail
image=$(readlink -f "$1")
temp=$(mktemp -d)
jobs=()
trap 'kill "${jobs[@]}" 2>/dev/null || true; wait 2>/dev/null || true; rm -rf -- "${temp:?}"' EXIT
mkdir -m 700 "$temp/home" "$temp/run"
export HOME=$temp/home XDG_RUNTIME_DIR=$temp/run LC_ALL=C.UTF-8
unset DISPLAY WAYLAND_DISPLAY XDG_CONFIG_HOME XDG_DATA_HOME XDG_CACHE_HOME
log=$HOME/.local/share/OpenSpeak/logs/openspeak.log

echo '--- the version, which also finds missing plugins'
# Mounting it needs FUSE, which not every container has.
if [ -z "${NEEDS_FUSE:-}" ] && ! [ -r /dev/fuse ]; then
    echo 'unpacked for each start'
    export APPIMAGE_EXTRACT_AND_RUN=1
fi
QT_QPA_PLATFORM=offscreen "$image" --version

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
fail() {
    echo "$1" >&2; shift
    cat "$@" >&2 || true
    exit 1
}
# Starts the program, and waits for its window as the given command sees it.
start() {
    local name=$1; shift
    "$temp/squashfs-root/AppRun" >"$temp/$name.log" 2>&1 &
    program=$!
    jobs+=("$program")
    within 30 "$@" || fail "no window with $name" "$temp/$name.log"
    sleep 3
    kill -0 "$program" 2>/dev/null || fail "it ended by itself with $name" "$temp/$name.log"
}
window() {
    start "$@"
    # As a desktop does when somebody logs out.
    kill "$program"
    wait "$program" || fail "it did not end properly with $1" "$log"
    echo "a window with $1"
}

echo '--- X11'
Xvfb :77 -screen 0 1280x800x24 >"$temp/xvfb.log" 2>&1 &
jobs+=($!)
within 20 test -S /tmp/.X11-unix/X77 || { cat "$temp/xvfb.log" >&2; exit 1; }
x_window() { xwininfo -display :77 -root -tree 2>/dev/null | grep -q '"OpenSpeak"'; }
DISPLAY=:77 window X11 x_window

echo '--- a link, for the one that runs, even if another one crashed before'
DISPLAY=:77 start crash x_window
kill -9 "$program"; wait "$program" 2>/dev/null || true
DISPLAY=:77 start link x_window
DISPLAY=:77 timeout 20 "$temp/squashfs-root/AppRun" openspeak://voice.example.org || fail 'the link opened a second OpenSpeak' "$log"
kill "$program"; wait "$program" || fail 'it did not end properly with a question open' "$log"

echo '--- an update'
mkdir "$temp/web" "$temp/programs"
old=$temp/programs/OpenSpeak-x86_64.AppImage new=$temp/web/new
downloaded=$HOME/.cache/OpenSpeak/OpenSpeak/updates/OpenSpeak-x86_64.AppImage
# It does not mind what comes after its end.
{ cat "$image"; echo 'another version'; } >"$new"
cat >"$temp/web/latest" <<END
{"tag_name": "v999.0.0", "assets": [{"name": "OpenSpeak-x86_64.AppImage", "size": $(stat -c %s "$new"),
 "digest": "sha256:$(sha256sum "$new" | cut -d' ' -f1)", "browser_download_url": "http://127.0.0.1:8099/new"}]}
END
python3 -m http.server --bind 127.0.0.1 --directory "$temp/web" 8099 >"$temp/web.log" 2>&1 &
jobs+=($!)
# The program itself, which the AppImage has started from wherever it put it.
running() {
    local exe
    for exe in /proc/[0-9]*/exe; do
        case $(readlink "$exe") in */usr/bin/openspeak) echo "${exe//[!0-9]/}" ;; esac
    done
}
starts() { grep -c ' started on ' "$log"; }
started() { [ "$(starts)" = "$1" ]; }
gone() { [ -z "$(running)" ]; }
offered() { [ -e "$downloaded" ]; }
mounted_once() { [ -n "${APPIMAGE_EXTRACT_AND_RUN:-}" ] || [ "$(grep -c "$(basename "$old")" /proc/mounts)" = 1 ]; }
# Starts the old version, and waits until it has the new one.
outdated() {
    # What still runs cannot be overwritten, only replaced.
    rm -f -- "$old" "$downloaded"
    cp "$image" "$old"
    DISPLAY=:77 OPENSPEAK_UPDATE_URL=http://127.0.0.1:8099/latest "$old" >"$temp/update.log" 2>&1 &
    jobs+=($!)
    within 60 offered || fail 'it does not find the update' "$temp/update.log" "$temp/web.log" "$log"
    sleep 1
}
updated() { [ "$(sha256sum <"$old")" = "$(sha256sum <"$new")" ]; }

outdated
before=$(starts)
# "Install now" is the first button in the window.
DISPLAY=:77 xdotool search --name '^OpenSpeak$' mousemove --window %1 60 46 click 1
within 30 updated || fail 'it did not update itself at once' "$temp/update.log" "$log"
within 30 started $((before + 1)) || fail 'it did not start again' "$temp/update.log" "$log"
within 10 mounted_once || fail 'the old one is still mounted' /proc/mounts
sleep 3
kill "$(running)"
within 20 gone || fail 'it does not end' "$log"
echo 'updated at once'

printf '[updates]\ninstall=true\n' >>"$HOME/.config/OpenSpeak/OpenSpeak.conf"
outdated
! updated || fail 'it did not wait until the end'
before=$(starts)
kill "$(running)"
within 20 gone || fail 'it does not end' "$log"
updated || fail 'it did not update itself at the end' "$temp/update.log" "$log"
started "$before" || fail 'it started again' "$log"
echo 'updated at the end'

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

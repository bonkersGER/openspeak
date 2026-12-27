#!/usr/bin/env python3
"""Packs the Linux client into one file that runs on any current distribution:
client/build/appimage/OpenSpeak-x86_64.AppImage

Build the client with scripts/build-client.sh first, on Debian 12: what is built with a newer C library
does not start with an older one. Needs patchelf, binutils and squashfs-tools.

Every library is on one of the lists below, so that nothing slips in, or is missing, unnoticed.
"""

import hashlib
import os
import re
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "client" / "build"
QT_VERSION = "6.12.1"
QT = ROOT / ".tools" / "qt" / QT_VERSION / "gcc_64"
FFMPEG_VERSION = "9.0.2"
APP = "io.github.bonkersger.OpenSpeak"

# What mounts the image when the file is started. See https://github.com/AppImage/type2-runtime
RUNTIME = "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64"
RUNTIME_SHA256 = "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"

# Every desktop has these. They belong to its kernel, graphics driver, sound or fonts, and another
# version than the one that the driver was built for can keep it from working.
HOST = {
    "ld-linux-x86-64.so.2", "libc.so.6", "libdl.so.2", "libm.so.6", "libpthread.so.0", "libresolv.so.2",
    "librt.so.1", "libgcc_s.so.1", "libstdc++.so.6",
    "libEGL.so.1", "libGL.so.1", "libGLX.so.0", "libOpenGL.so.0", "libdrm.so.2", "libgbm.so.1",
    "libX11-xcb.so.1", "libX11.so.6", "libwayland-client.so.0", "libwayland-egl.so.1", "libxcb.so.1",
    "libasound.so.2", "libpulse.so.0",
    "libdbus-1.so.3", "libfontconfig.so.1", "libfreetype.so.6", "libglib-2.0.so.0", "libgthread-2.0.so.0",
    "libgssapi_krb5.so.2", "libz.so.1", "libzstd.so.1",
}  # fmt: skip
# Only for the plugin that makes Qt look like GNOME, which stays unused without them.
HOST |= {
    "libatk-1.0.so.0", "libcairo.so.2", "libcairo-gobject.so.2", "libgdk-3.so.0", "libgdk_pixbuf-2.0.so.0",
    "libgio-2.0.so.0", "libgobject-2.0.so.0", "libgtk-3.so.0", "libharfbuzz.so.0", "libpango-1.0.so.0",
    "libpangocairo-1.0.so.0",
}  # fmt: skip
# Not everywhere, but where they are, the driver needs that one. See AppRun.
FALLBACK = {"libva-drm.so.2", "libva.so.2"}
# Small ones that many systems lack.
BUNDLED = {
    "libXext.so.6", "libXi.so.6", "libXrandr.so.2", "libXrender.so.1", "libbrotlicommon.so.1",
    "libbrotlidec.so.1", "libbz2.so.1", "libwayland-cursor.so.0",
    "libxcb-composite.so.0", "libxcb-cursor.so.0", "libxcb-glx.so.0", "libxcb-icccm.so.4", "libxcb-image.so.0", "libxcb-keysyms.so.1",
    "libxcb-randr.so.0", "libxcb-render-util.so.0", "libxcb-render.so.0", "libxcb-shape.so.0",
    "libxcb-shm.so.0", "libxcb-sync.so.1", "libxcb-util.so.1", "libxcb-xfixes.so.0", "libxcb-xkb.so.1",
    "libxkbcommon-x11.so.0", "libxkbcommon.so.0",
}  # fmt: skip

PLUGINS = [
    "iconengines/libqsvgicon.so",
    "imageformats/libqgif.so", "imageformats/libqico.so", "imageformats/libqjpeg.so",
    "imageformats/libqsvg.so",
    "multimedia/libffmpegmediaplugin.so",
    "platforminputcontexts/*.so",
    "platforms/libqoffscreen.so", "platforms/libqwayland*.so", "platforms/libqxcb.so",
    "platformthemes/*.so",
    "tls/libqopensslbackend.so",
    "wayland-decoration-client/*.so", "wayland-graphics-integration-client/libqt-plugin-wayland-egl.so",
    "wayland-shell-integration/libxdg-shell.so",
    "xcbglintegrations/*.so",
]  # fmt: skip


def run(*command: object, **options) -> str:
    return subprocess.run([str(c) for c in command], check=True, text=True, stdout=subprocess.PIPE, **options).stdout


def version() -> str:
    text = (ROOT / "client" / "CMakeLists.txt").read_text(encoding="utf-8")
    found = re.search(r"project\(openspeak-client VERSION ([0-9]+\.[0-9]+\.[0-9]+)", text)
    if not found:
        sys.exit("no version in client/CMakeLists.txt")
    if os.environ.get("GITHUB_REF_TYPE") == "tag" and os.environ["GITHUB_REF_NAME"] != f"v{found[1]}":
        sys.exit(f"the tag {os.environ['GITHUB_REF_NAME']} does not match version {found[1]} in client/CMakeLists.txt")
    return found[1]


def needed(file: Path) -> list[str]:
    return re.findall(r"\(NEEDED\).*\[(.+)\]", run("readelf", "--dynamic", "--wide", file))


def system_library(name: str) -> Path:
    for line in run("/sbin/ldconfig", "-p").splitlines():
        found = re.match(rf"\s*{re.escape(name)} \(libc6,x86-64.*=> (.+)", line)
        if found:
            return Path(found[1])
    # A second name for one that ldconfig lists by its first.
    link = Path("/usr/lib/x86_64-linux-gnu") / name
    if link.exists():
        return link
    sys.exit(f"{name} is not installed here")


def copy_libraries(app: Path) -> set[Path]:
    """Copies what the programs and plugins need. Returns where those of the system came from."""
    lib = app / "usr" / "lib"
    lib.mkdir(parents=True, exist_ok=True)
    taken = set()
    waiting = [f for f in app.rglob("*") if f.is_file() and f.read_bytes()[:4] == b"\x7fELF"]
    seen = set()
    unknown = []
    while waiting:
        file = waiting.pop()
        for name in needed(file):
            if name in seen or name in HOST:
                continue
            seen.add(name)
            if (QT / "lib" / name).exists():
                source, target = QT / "lib" / name, lib / name
            elif name in BUNDLED or name in FALLBACK:
                source = system_library(name)
                target = (lib / "fallback" / name / name) if name in FALLBACK else lib / name
                taken.add(source)
            else:
                unknown.append(f"{file.name} needs {name}")
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(source.resolve(), target)
            waiting.append(target)
    if unknown:
        sys.exit("\n".join([*unknown, f"which is on no list in {Path(__file__).name}"]))
    return taken


def set_paths(app: Path) -> None:
    """Lets everything find the libraries next to it, wherever the image is mounted."""
    usr = app / "usr"
    for file, path in (
        [(f, "$ORIGIN/../lib") for f in (usr / "bin").iterdir() if f.name == "openspeak"]
        + [(f, "$ORIGIN") for f in (usr / "lib").glob("*.so*")]
        + [(f, "$ORIGIN/../../lib") for f in (usr / "plugins").rglob("*.so")]
    ):
        file.chmod(0o755)
        if run("patchelf", "--print-rpath", file).strip() != path:
            run("patchelf", "--set-rpath", path, file)


def copy_licenses(app: Path, taken: set[Path]) -> None:
    docs = app / "usr" / "share" / "doc" / "openspeak"
    licenses = docs / "licenses"
    licenses.mkdir(parents=True)
    shutil.copy(ROOT / "LICENSE", docs / "LICENSE.txt")
    for text in (ROOT / "client" / "installer" / "licenses").iterdir():
        shutil.copy(text, licenses)
    triplet = re.search(r"^VCPKG_TARGET_TRIPLET:[A-Z]*=(.*)$", (BUILD / "CMakeCache.txt").read_text(), re.M)[1]
    for text in (BUILD / "vcpkg_installed" / triplet / "share").glob("*/copyright"):
        if text.parent.name != "doctest":
            shutil.copy(text, licenses / f"{text.parent.name}.txt")
    for library in taken:
        # Debian knows files by the place that a package put them, /lib or /usr/lib, which are the same by now.
        places = [Path(root + str(path).removeprefix("/usr")) for path in (library, library.resolve())
                  for root in ("", "/usr")]  # fmt: skip
        owner = next(
            (found.stdout.split(":")[0] for found in
             (subprocess.run(["dpkg", "-S", str(p)], text=True, capture_output=True) for p in places)
             if found.returncode == 0), None)  # fmt: skip
        if not owner:
            sys.exit(f"nobody knows where {library} is from, so its license is missing")
        shutil.copy(Path("/usr/share/doc") / owner / "copyright", licenses / f"{owner}.txt")
    (licenses / "Qt.txt").write_text(f"""\
OpenSpeak uses the Qt libraries {QT_VERSION} (usr/lib/libQt6*.so.6 and usr/plugins) under the GNU Lesser
General Public License version 3, see LGPL-3.0.txt and GPL-3.0.txt. You may replace them with your own
build of the same version: start the AppImage with --appimage-extract, change the files in the folder
squashfs-root, and start squashfs-root/AppRun. The source code of Qt is at
https://download.qt.io/official_releases/qt/{QT_VERSION.rpartition(".")[0]}/{QT_VERSION}/single/
""", encoding="utf-8")  # fmt: skip
    if f"FFmpeg-n{FFMPEG_VERSION}".encode() not in next((app / "usr" / "lib").glob("libavutil.so.*")).read_bytes():
        sys.exit(f"Qt brings another FFmpeg than {FFMPEG_VERSION}: correct the version here")
    (licenses / "FFmpeg.txt").write_text(f"""\
OpenSpeak uses libraries of the FFmpeg project (https://ffmpeg.org), version {FFMPEG_VERSION}, as they come
with Qt: libavcodec, libavformat, libavutil, libswresample and libswscale in usr/lib. They are under the
GNU Lesser General Public License version 2.1 or later, here version 3, see LGPL-3.0.txt and GPL-3.0.txt.
You may replace them as described in Qt.txt. The source code is at
https://ffmpeg.org/releases/ffmpeg-{FFMPEG_VERSION}.tar.xz
""", encoding="utf-8")  # fmt: skip


def runtime() -> bytes:
    file = ROOT / ".tools" / f"appimage-runtime-{RUNTIME_SHA256[:12]}"
    if not file.exists():
        with urllib.request.urlopen(RUNTIME, timeout=60) as answer:
            content = answer.read()
        if hashlib.sha256(content).hexdigest() != RUNTIME_SHA256:
            sys.exit(f"{RUNTIME} is not the expected file")
        file.write_bytes(content)
    content = file.read_bytes()
    if hashlib.sha256(content).hexdigest() != RUNTIME_SHA256:
        sys.exit(f"{file} is damaged, delete it")
    return content


def main() -> None:
    if not (BUILD / "Release" / "openspeak").exists():
        sys.exit("the client is missing, run scripts/build-client.sh first")
    packed = version()
    out = BUILD / "appimage"
    # Not with the version, as it keeps its name when it updates itself.
    result = out / "OpenSpeak-x86_64.AppImage"
    shutil.rmtree(out, ignore_errors=True)
    app = out / "AppDir"
    usr = app / "usr"
    run("cmake", "--install", BUILD, "--config", "Release", "--prefix", usr, "--strip")

    for pattern in PLUGINS:
        files = list((QT / "plugins").glob(pattern))
        if not files:
            sys.exit(f"Qt has no plugin {pattern}")
        for file in files:
            target = usr / "plugins" / file.parent.name / file.name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(file, target)
    (usr / "bin" / "qt.conf").write_text("[Paths]\nPrefix = ..\nPlugins = plugins\nTranslations = translations\n")
    # The texts of Qt itself, in one file as windeployqt makes it.
    (usr / "translations").mkdir()
    texts = [QT / "translations" / f"{part}_de.qm" for part in ("qtbase", "qtmultimedia")]
    run(QT / "bin" / "lconvert", "-o", usr / "translations" / "qt_de.qm", *texts)

    taken = copy_libraries(app)
    set_paths(app)
    copy_licenses(app, taken)

    shutil.copy(ROOT / "client" / "linux" / "AppRun", app / "AppRun")
    (app / "AppRun").chmod(0o755)
    shutil.copy(usr / "share" / "applications" / f"{APP}.desktop", app)
    shutil.copy(usr / "share" / "icons" / "hicolor" / "scalable" / "apps" / f"{APP}.svg", app)
    (app / ".DirIcon").symlink_to(f"{APP}.svg")

    # The same content gives the same file.
    time = os.environ.get("SOURCE_DATE_EPOCH") or run(
        "git", "-c", f"safe.directory={ROOT}", "log", "-1", "--format=%ct", cwd=ROOT
    ).strip()
    image = out / "image.squashfs"
    environment = {k: v for k, v in os.environ.items() if k != "SOURCE_DATE_EPOCH"}
    run("mksquashfs", app, image, "-root-owned", "-noappend", "-no-progress", "-comp", "zstd",
        "-Xcompression-level", "19", "-mkfs-time", time, "-all-time", time, env=environment)  # fmt: skip
    result.write_bytes(runtime() + image.read_bytes())
    result.chmod(0o755)
    image.unlink()
    print(f"{result}: OpenSpeak {packed}, {result.stat().st_size / 1e6:.0f} MB")


if __name__ == "__main__":
    main()

"""Downloads the parts of Qt that the client needs into .tools/qt, unless they are there.

Usage: get-qt.py windows|linux

Takes them from the repository of Qt's own installer. The checksums are written down here, so
that nobody can replace the files on a mirror. For another version, change VERSION and take the
new names and checksums from Updates.xml and the .sha256 files next to the archives. The version
is also in client/CMakePresets.json and scripts/build-installer.ps1.

Qt brings the libraries of FFmpeg, but not their headers. On Linux, where the client uses FFmpeg itself,
those come from its own release, into .tools/qt/ffmpeg-<version>/include.
"""

import hashlib
import shutil
import subprocess
import sys
import tarfile
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

VERSION = "6.12.1"
SERVER = "https://download.qt.io/online/qtsdkrepository"
ROOT = Path(__file__).resolve().parent.parent

# The version that Qt brings. The checksum was taken after checking the signature next to the file on ffmpeg.org.
FFMPEG = "9.0.2"
FFMPEG_SHA256 = "8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e"

# The folder on the server, the folder here, and the archives with their SHA-256. qtdeclarative is
# for lupdate, which collects the texts to translate, and on Linux for capturing screens.
SYSTEMS = {
    "windows": (
        "windows_x86/desktop/qt6_6121/qt6_6121_msvc2022_64",
        "msvc2022_64",
        {
            "qt.qt6.6121.win64_msvc2022_64/6.12.1-0-202611180427qtbase-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z":
                "7e96dac9569f350c4e328be9f4a53ed18175ebfeec3e997cdd16832582ceb71e",
            "qt.qt6.6121.win64_msvc2022_64/6.12.1-0-202611180427qtdeclarative-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z":
                "00e0c3b59893fdb19379a50d695a795ba0264c5038c99b6f291f5b42752ebbe1",
            "qt.qt6.6121.addons.qtmultimedia.win64_msvc2022_64/6.12.1-0-202611180427qtmultimedia-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z":
                "f70caa38a0d3eb7203e361965eb52dba287710f653c18bb71e7f767cf9705b05",
            "qt.qt6.6121.addons.qtshadertools.win64_msvc2022_64/6.12.1-0-202611180427qtshadertools-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z":
                "3786e83a79860aa5974384466d6245e4a14651b0f2bf8ceeef95f48f92e8df27",
            "qt.qt6.6121.win64_msvc2022_64/6.12.1-0-202611180427qtsvg-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z":
                "a45551f4e5876ad1b2cd8d969967f78f5040f3c31cf9991892a3da130b8ee739",
            "qt.qt6.6121.win64_msvc2022_64/6.12.1-0-202611180427qttools-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z":
                "38870d9905d612d6801d2b2e0d2a1e48dc84a641f0674ee7106df3a80f820215",
            "qt.qt6.6121.win64_msvc2022_64/6.12.1-0-202611180427qttranslations-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z":
                "716a4c98a0a9db9f1ef043be44eac7a711e165f19e7b882625ba311617298a3e",
        },
    ),
    "linux": (
        "linux_x64/desktop/qt6_6121/qt6_6121",
        "gcc_64",
        {
            "qt.qt6.6121.linux_gcc_64/6.12.1-0-202611180427icu-linux-Rhel8.6-x86_64.7z":
                "5e2f2e0016e4c3264a2eb38073e65f4a39b7aea8d48424e205551b3ac44c5937",
            "qt.qt6.6121.linux_gcc_64/6.12.1-0-202611180427qtbase-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z":
                "4d788ab11c38af56f0d6fead23cf6e133e5fb9c8c31ffe41bfc1df2a21c1dc39",
            "qt.qt6.6121.linux_gcc_64/6.12.1-0-202611180427qtdeclarative-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z":
                "f1099a9debf5c610ea4d59504dda85b62536febc62e68f47e47cb65c870f08d5",
            "qt.qt6.6121.addons.qtmultimedia.linux_gcc_64/6.12.1-0-202611180427qtmultimedia-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z":
                "dee0a33e0e301d53ec853876cff870b8be6e369ce634f198d29312bbfb1ded5a",
            "qt.qt6.6121.addons.qtshadertools.linux_gcc_64/6.12.1-0-202611180427qtshadertools-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z":
                "2bedd95167d4af3ae0fde66bcf018cc464ebad151d4c9cbd6a085c1b807f43fb",
            "qt.qt6.6121.linux_gcc_64/6.12.1-0-202611180427qtsvg-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z":
                "7f1be015cf4adb403e671410931605da3ec4d446cd18407fdac16199dab2e75e",
            "qt.qt6.6121.linux_gcc_64/6.12.1-0-202611180427qttools-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z":
                "a1933d2e769cb6492fb175f12bbf4541b7adcd205366108e1d1c37614c58bd98",
            "qt.qt6.6121.linux_gcc_64/6.12.1-0-202611180427qttranslations-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z":
                "08a80343d60079d763e92d12a8be58240a35677ccdcfc1beabe41164fef69546",
        },
    ),
}


def download(url: str, checksum: str, target: Path) -> None:
    for attempt in range(3):
        try:
            with urllib.request.urlopen(url, timeout=120) as answer, target.open("wb") as file:
                shutil.copyfileobj(answer, file)
            break
        except OSError:
            if attempt == 2:
                raise
    with target.open("rb") as file:
        found = hashlib.file_digest(file, "sha256").hexdigest()
    if found != checksum:
        raise SystemExit(f"{url} has the checksum {found} instead of {checksum}")


def get_ffmpeg_headers() -> None:
    target = ROOT / ".tools" / "qt" / f"ffmpeg-{FFMPEG}"
    if target.exists():
        return
    work = target.with_name(target.name + ".part")
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    archive = work / "ffmpeg.tar.xz"
    download(f"https://ffmpeg.org/releases/ffmpeg-{FFMPEG}.tar.xz", FFMPEG_SHA256, archive)
    with tarfile.open(archive) as source:
        for member in source:
            path = Path(member.name)
            if member.isfile() and path.suffix == ".h" and path.parts[1:-1] in (("libavcodec",), ("libavutil",)):
                place = work / "include" / path.parts[1]
                place.mkdir(parents=True, exist_ok=True)
                (place / path.name).write_bytes(source.extractfile(member).read())
    # Made when FFmpeg is configured; this is what it says for the processors that OpenSpeak runs on.
    (work / "include" / "libavutil" / "avconfig.h").write_text(
        "#pragma once\n#define AV_HAVE_BIGENDIAN 0\n#define AV_HAVE_FAST_UNALIGNED 1\n"
    )
    archive.unlink()
    work.rename(target)


def main() -> int:
    if len(sys.argv) != 2 or sys.argv[1] not in SYSTEMS:
        print(__doc__, file=sys.stderr)
        return 2
    if sys.argv[1] == "linux":
        get_ffmpeg_headers()
    folder, compiler, archives = SYSTEMS[sys.argv[1]]
    target = ROOT / ".tools" / "qt" / VERSION / compiler
    if target.exists():
        return 0
    print(f"Downloading Qt {VERSION}")
    # Gets its name only when it is complete.
    work = target.with_name(compiler + ".part")
    shutil.rmtree(work, ignore_errors=True)
    files = work / "download"
    files.mkdir(parents=True)
    with ThreadPoolExecutor(4) as pool:
        list(pool.map(lambda item: download(f"{SERVER}/{folder}/{item[0]}", item[1], files / Path(item[0]).name),
                      archives.items()))
    for archive in sorted(files.iterdir()):
        place = work / "lib" if "icu-" in archive.name else work
        place.mkdir(exist_ok=True)
        subprocess.run(["cmake", "-E", "tar", "xf", str(archive)], cwd=place, check=True)
    shutil.rmtree(files)
    work.rename(target)
    return 0


if __name__ == "__main__":
    sys.exit(main())

"""Tells when the C++ libraries of the client, or that of the Python bots, are out of date.

cargo audit and npm audit know nothing of vcpkg and Qt. This fails if a library has a known
security hole, is no longer supported, lacks a correction that has been out for a month, or if
nobody has renewed the libraries for a quarter of a year. Other new versions are only listed. For
the bots, whose library everybody installs with pip, only known security holes count.

FFmpeg comes with Qt, which chooses its version. Of what others send, it only ever sees H.264, and
only on Linux; otherwise it reads the pictures of one's own webcam. So only holes that have to do
with H.264 count, but for those that have been looked at, see FFMPEG_HARMLESS.
"""

import datetime
import json
import os
import re
import subprocess
import sys
import tomllib
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OVERLAY = ROOT / "client" / "vcpkg-overlay"
TODAY = datetime.date.today()
MAX_AGE = 90  # Days that the versions of vcpkg may stay the same.
MAX_WAIT = 30  # Days that a correction may be out.

# Everything that ends up in the program, with its repository and how versions are tagged there.
LIBRARIES = {
    "abseil": ("abseil/abseil-cpp", "{}"),
    "libdatachannel": ("paullouisageneau/libdatachannel", "v{}"),
    "libjuice": ("paullouisageneau/libjuice", "v{}"),
    "libsrtp": ("cisco/libsrtp", "v{}"),
    "libvpx": ("webmproject/libvpx", "v{}"),
    "miniaudio": ("mackron/miniaudio", "{}"),
    "nlohmann-json": ("nlohmann/json", "v{}"),
    "openssl": ("openssl/openssl", "openssl-{}"),
    "opus": ("xiph/opus", "v{}"),
    "plog": ("SergiusTheBest/plog", "{}"),
}

# These speak of H.264, but not of the decoder that OpenSpeak uses: the one on the processor.
FFMPEG_HARMLESS = {
    "CVE-2026-125186",  # The filter dts2pts.
    "CVE-2026-125191",  # The decoder of V4L2, which Qt leaves out.
    "CVE-2026-125242",  # Decoding with VDPAU.
    "CVE-2026-125252",  # Decoding with VA-API.
    "CVE-2026-125262",  # LCEVC, whose library Qt leaves out.
    "CVE-2026-125263",  # Likewise.
    "CVE-2026-125269",  # The filter h264_metadata.
    "CVE-2026-154770",  # The program ffprobe.
}

errors: list[str] = []


def error(text: str) -> None:
    errors.append(text)
    print(f"::error::{text}")


def fetch(url: str, body: object = None) -> object:
    headers = {"User-Agent": "library-check", "Content-Type": "application/json"}
    token = os.environ.get("GITHUB_TOKEN")
    if token and url.startswith("https://api.github.com/"):
        headers["Authorization"] = f"Bearer {token}"
    data = None if body is None else json.dumps(body).encode()
    with urllib.request.urlopen(urllib.request.Request(url, data, headers), timeout=60) as answer:
        return json.load(answer)


def tagged(repository: str, tag: str) -> str:
    """The commit of a tag."""
    lines = subprocess.run(
        ["git", "ls-remote", f"https://github.com/{repository}", f"refs/tags/{tag}", f"refs/tags/{tag}^{{}}"],
        capture_output=True, text=True, check=True).stdout.split("\n")
    commits = [line.split("\t")[0] for line in lines if line]
    if not commits:
        raise SystemExit(f"{repository} has no tag {tag}: correct LIBRARIES in this script")
    return commits[-1]  # The commit itself comes after the object of an annotated tag.


def holes(name: str, version: str, query: dict[str, object]) -> None:
    found = [hole["id"] for hole in fetch("https://api.osv.dev/v1/query", query).get("vulns", [])]
    print(f"{name} {version}: {', '.join(found) or 'no known holes'}")
    if found:
        error(f"{name} {version} has known security holes: {', '.join(found)}")


def ffmpeg() -> None:
    version = re.search(r'^FFMPEG = "([0-9.]+)"', (ROOT / "scripts" / "get-qt.py").read_text(encoding="utf-8"), re.M)[1]
    found = fetch("https://api.osv.dev/v1/query", {"commit": tagged("FFmpeg/FFmpeg", f"n{version}")}).get("vulns", [])
    about = {hole["id"] for hole in found
             if re.search(r"h\.?264", f"{hole.get('summary', '')} {hole.get('details', '')}", re.I)}
    print(f"ffmpeg {version}: {len(found)} known holes, {len(about)} of them about H.264")
    if serious := sorted(about - FFMPEG_HARMLESS):
        error(f"ffmpeg {version} has security holes that may concern its H.264 decoder: {', '.join(serious)}. "
              "Look at them: either Qt has to be renewed, or they belong into FFMPEG_HARMLESS")


def supported(name: str, version: str) -> None:
    cycle = ".".join(version.split(".")[:2])
    for entry in fetch(f"https://endoflife.date/api/{name}.json"):
        if entry["cycle"] != cycle:
            continue
        end = entry["eol"]
        if end is True or (end and datetime.date.fromisoformat(end) <= TODAY):
            error(f"{name} {cycle} is no longer supported")
        waiting = (TODAY - datetime.date.fromisoformat(entry["latestReleaseDate"])).days
        if entry["latest"] != version:
            text = f"{name} {entry['latest']} has been out for {waiting} days, OpenSpeak uses {version}"
            error(text) if waiting > MAX_WAIT else print(f"::warning::{text}")
        return
    error(f"endoflife.date does not know {name} {cycle}")


def bots() -> None:
    """The oldest version that pip leaves in place, and the newest, which it installs otherwise."""
    project = tomllib.loads((ROOT / "bots" / "python" / "pyproject.toml").read_text(encoding="utf-8"))["project"]
    for dependency in project["dependencies"]:
        name, oldest = dependency.split(">=")
        newest = fetch(f"https://pypi.org/pypi/{name}/json")["info"]["version"]
        for version in (oldest, newest):
            holes(name, version, {"package": {"name": name, "ecosystem": "PyPI"}, "version": version})


def main() -> int:
    manifest = json.loads((ROOT / "client" / "vcpkg.json").read_text(encoding="utf-8"))
    baseline = manifest["builtin-baseline"]
    raw = "https://raw.githubusercontent.com/microsoft/vcpkg"
    used = fetch(f"{raw}/{baseline}/versions/baseline.json")["default"]
    newest = fetch(f"{raw}/master/versions/baseline.json")["default"]

    date = fetch(f"https://api.github.com/repos/microsoft/vcpkg/commits/{baseline}")["commit"]["committer"]["date"]
    age = (TODAY - datetime.date.fromisoformat(date[:10])).days
    print(f"The versions of vcpkg are {age} days old.")
    if age > MAX_AGE:
        error(f"The baseline in client/vcpkg.json is {age} days old: take a newer one")

    for name, (repository, tag) in LIBRARIES.items():
        version = used[name]["baseline"]
        port = OVERLAY / name / "vcpkg.json"
        if port.exists():
            own = json.loads(port.read_text(encoding="utf-8"))
            mine = next(own[key] for key in ("version", "version-semver", "version-date") if key in own)
            if mine != version:
                error(f"client/vcpkg-overlay/{name} has version {mine}, but the baseline {version}")
            version = mine
        holes(name, version, {"commit": tagged(repository, tag.format(version))})
        if newest[name]["baseline"] != version:
            print(f"::notice::{name} {newest[name]['baseline']} is out, OpenSpeak uses {version}")

    # Has no releases any more, so it follows what libdatachannel brings along.
    commit = re.search(r"REF ([0-9a-f]{40})", (OVERLAY / "usrsctp" / "portfile.cmake").read_text(encoding="utf-8"))[1]
    datachannel = json.loads((OVERLAY / "libdatachannel" / "vcpkg.json").read_text(encoding="utf-8"))["version-semver"]
    wanted = fetch("https://api.github.com/repos/paullouisageneau/libdatachannel/contents/deps/usrsctp"
                   f"?ref=v{datachannel}")["sha"]
    holes("usrsctp", commit[:9], {"commit": commit})
    if commit != wanted:
        error(f"libdatachannel {datachannel} comes with usrsctp {wanted}, client/vcpkg-overlay/usrsctp has {commit}")

    supported("openssl", used["openssl"]["baseline"])
    presets = (ROOT / "client" / "CMakePresets.json").read_text(encoding="utf-8")
    supported("qt", re.search(r"/\.tools/qt/([0-9.]+)/", presets)[1])
    ffmpeg()
    bots()
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

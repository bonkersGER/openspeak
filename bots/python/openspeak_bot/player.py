"""Plays files and web streams through a bot. ffmpeg turns them into Opus, the server passes
that on to the bot's channel like speech."""

from __future__ import annotations

import asyncio
import ipaddress
import logging
import os
import re
import shutil
import socket
import time
from pathlib import Path
from typing import TYPE_CHECKING, AsyncIterator, Collection
from urllib.parse import urlsplit

if TYPE_CHECKING:
    from .bot import Bot

log = logging.getLogger("openspeak_bot")

SAMPLE_RATE = 48000
FRAME_SAMPLES = 960  # 20 ms
# Sent ahead of time to bridge delays on the way, well below what the server queues (1 s).
LEAD = 0.2
# A source this far behind, such as a radio after a pause, is not caught up with: the server would
# refuse what comes too fast.
BEHIND = 0.5


class PlayerError(Exception):
    """A source that cannot be played, or ffmpeg is missing."""


def ffmpeg_program() -> str:
    program = os.environ.get("OPENSPEAK_FFMPEG") or shutil.which("ffmpeg")
    if not program:
        raise PlayerError("ffmpeg is needed to play sound; install it or set OPENSPEAK_FFMPEG")
    return program


def source_arguments(source: str | os.PathLike[str]) -> list[str]:
    """What ffmpeg is told to read. Links must be http(s), anything else is a local file:
    ffmpeg understands many more kinds of addresses, and some of them read other files."""
    text = os.fspath(source)
    if "://" in text:
        if not text.lower().startswith(("http://", "https://")):
            raise PlayerError("only http and https links can be played")
        return ["-protocol_whitelist", "http,https,tcp,tls,crypto", "-i", text]
    path = Path(text).resolve()
    if not path.is_file():
        raise PlayerError(f"no such file: {path}")
    return ["-protocol_whitelist", "file", "-i", f"file:{path}"]


def _on_the_internet(address: str) -> bool:
    ip = ipaddress.ip_address(address)
    ip = getattr(ip, "ipv4_mapped", None) or ip
    return ip.is_global and not ip.is_multicast


async def check_link(link: str, hosts: Collection[str] | None = None) -> None:
    """For links that come from other people: raises `PlayerError` for those that lead to this
    computer or into a private network. With `hosts`, only links to these are allowed, wherever
    they are.

    This looks at the link alone. ffmpeg asks for the address of the name again, and follows
    redirects and playlists to other places by itself."""
    # Python leaves these out when it reads a link, ffmpeg does not.
    if not link.isprintable() or " " in link:
        raise PlayerError("this is no link: it has spaces or invisible characters")
    try:
        parts = urlsplit(link)
        host, port = parts.hostname, parts.port
    except ValueError as error:
        raise PlayerError(f"this is no link: {error}") from None
    if parts.scheme not in ("http", "https") or not host:
        raise PlayerError("only http and https links can be played")
    if hosts is not None:
        if host not in {h.lower() for h in hosts}:
            raise PlayerError(f"{host} is not among the allowed hosts")
        return
    try:
        # Also turns other spellings, such as 127.1 or 0x7f000001, into the address they mean.
        found = await asyncio.get_running_loop().getaddrinfo(host, port, type=socket.SOCK_STREAM)
    except (OSError, UnicodeError) as error:
        raise PlayerError(f"cannot find {host}: {error}") from None
    addresses = {entry[4][0] for entry in found}
    if not addresses or not all(map(_on_the_internet, addresses)):
        raise PlayerError(f"{host} is not on the internet: {', '.join(sorted(addresses))}")


async def ogg_packets(stream: asyncio.StreamReader) -> AsyncIterator[bytes]:
    """The packets in an Ogg stream (RFC 3533), without the two Opus headers."""
    packet = b""
    count = 0
    while True:
        try:
            header = await stream.readexactly(27)
        except asyncio.IncompleteReadError:
            return
        if header[:4] != b"OggS":
            raise PlayerError("ffmpeg sent something other than Ogg")
        try:
            segments = await stream.readexactly(header[26])
            data = await stream.readexactly(sum(segments))
        except asyncio.IncompleteReadError:
            return  # ffmpeg has ended in the middle, and says why itself.
        position = 0
        for size in segments:
            packet += data[position : position + size]
            position += size
            if size < 255:  # The packet ends here.
                if count >= 2:  # OpusHead and OpusTags come first.
                    yield packet
                count += 1
                packet = b""


async def last_words(stream: asyncio.StreamReader) -> str:
    """Reads until the end, as ffmpeg waits if nobody does, and keeps only the last of it."""
    last = b""
    while data := await stream.read(4096):
        last = (last + data)[-2000:]
    return last.decode(errors="replace").strip()


async def has_end(link: str) -> bool:
    """Whether a link is a song that can go on where it was, rather than something live."""
    process = await asyncio.create_subprocess_exec(
        ffmpeg_program(), "-hide_banner", "-nostdin", *source_arguments(link),
        stdout=asyncio.subprocess.DEVNULL, stderr=asyncio.subprocess.PIPE,
    )
    assert process.stderr is not None
    try:
        about = await asyncio.wait_for(process.stderr.read(), 10)
    except asyncio.TimeoutError:
        return False
    finally:
        if process.returncode is None:
            try:
                process.kill()
            except ProcessLookupError:
                pass
        await process.wait()
    return re.search(rb"Duration: \d", about) is not None


class Player:
    """What a bot plays. One thing at a time; `Bot.play` starts it."""

    def __init__(self, bot: Bot):
        self._bot = bot
        self._volume = 1.0
        self._task: asyncio.Task[None] | None = None
        self._source: str | os.PathLike[str] | None = None
        self._position = 0.0  # Seconds played of the current source.
        self._paused = False
        self._live: bool | None = None  # Whether a link has no end; None as long as nobody asked.
        self._restart = asyncio.Event()
        self._resumed = asyncio.Event()
        self._resumed.set()

    @property
    def playing(self) -> bool:
        return self._task is not None and not self._task.done()

    @property
    def paused(self) -> bool:
        return self.playing and self._paused

    @property
    def position(self) -> float:
        """Seconds played of what is playing."""
        return self._position

    @property
    def volume(self) -> float:
        return self._volume

    @volume.setter
    def volume(self, volume: float) -> None:
        """1 is the original volume, 0 silence, up to 2 for quiet sources."""
        volume = min(max(float(volume), 0.0), 2.0)
        if volume != self._volume:
            self._volume = volume
            self._restart.set()  # ffmpeg applies it; it continues where it was.

    def play(self, source: str | os.PathLike[str]) -> asyncio.Task[None]:
        """Stops what is playing and starts `source`: a file, or an http(s) link such as web
        radio. Await the result to wait until it has ended, or do not to go on meanwhile."""
        source_arguments(source)  # Refuses what cannot be played at once.
        ffmpeg_program()
        self.stop()
        self._source, self._position, self._paused = source, 0.0, False
        self._live = None
        self._resumed.set()
        self._task = asyncio.create_task(self._run(source))
        return self._task

    def pause(self) -> None:
        if self.playing and not self._paused:
            self._paused = True
            self._resumed.clear()
            self._restart.set()

    def resume(self) -> None:
        if self._paused:
            self._paused = False
            self._resumed.set()

    def stop(self) -> None:
        if self._task and not self._task.done():
            self._task.cancel()  # Which ends its ffmpeg as well.
        self._task = None

    async def _run(self, source: str | os.PathLike[str]) -> None:
        while True:
            await self._resumed.wait()
            self._restart.clear()
            if await self._stream(source):
                return  # The end of the source.

    async def _stream(self, source: str | os.PathLike[str]) -> bool:
        """Plays until the source ends (True) or something asks for a restart (False)."""
        if self._position > 0 and self._live is None:
            self._live = "://" in os.fspath(source) and not await has_end(os.fspath(source))
        # Files are entered in the middle. Not every web server can do that, so links are read up
        # to there instead; something live just goes on.
        skip = ["-ss", f"{self._position:.3f}"] if self._position > 0 and not self._live else []
        link = "://" in os.fspath(source)
        process = await asyncio.create_subprocess_exec(
            ffmpeg_program(), "-hide_banner", "-loglevel", "error", "-nostdin",
            *([] if link else skip), *source_arguments(source), *(skip if link else []),
            "-vn", "-af", f"volume={self._volume:.3f}",
            "-c:a", "libopus", "-b:a", "128k", "-ac", "2", "-ar", str(SAMPLE_RATE),
            "-frame_duration", "20", "-application", "audio",
            "-f", "ogg", "-page_duration", "20000", "pipe:1",
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
        )
        assert process.stdout is not None and process.stderr is not None
        try:
            errors = asyncio.create_task(last_words(process.stderr))
            began: float | None = None  # The first packet may take a while.
            sent = 0.0
            async for packet in ogg_packets(process.stdout):
                if self._restart.is_set():
                    return False
                now = time.monotonic()
                if began is None or now - began - sent > BEHIND:
                    began, sent = now, 0.0
                await self._bot._send_sound(packet)
                sent += FRAME_SAMPLES / SAMPLE_RATE
                self._position += FRAME_SAMPLES / SAMPLE_RATE
                ahead = sent - (time.monotonic() - began)
                if ahead > LEAD:
                    await asyncio.sleep(ahead - LEAD)
                if not self._bot.connected:
                    # Whatever was sent meanwhile is lost; time starts anew once back.
                    await self._bot._connected.wait()
                    began = None
            problem = await errors
            await process.wait()
        finally:
            # Its own only: by now, another one may play what comes next.
            if process.returncode is None:
                try:
                    process.kill()
                except ProcessLookupError:
                    pass
        if self._restart.is_set():
            return False
        if process.returncode not in (0, None) and problem:
            raise PlayerError(f"ffmpeg cannot play {os.fspath(source)}: {problem.splitlines()[-1]}")
        return True


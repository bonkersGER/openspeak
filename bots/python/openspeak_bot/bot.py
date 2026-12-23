"""The connection of a bot to an OpenSpeak server, and what it knows about the server."""

from __future__ import annotations

import asyncio
import base64
import hashlib
import inspect
import json
import logging
import os
import ssl
import time
from dataclasses import dataclass, field
from typing import Any, Awaitable, Callable, Collection
from urllib.parse import urlsplit

from websockets.asyncio.client import ClientConnection, connect
from websockets.exceptions import ConnectionClosed, InvalidHandshake

from .player import Player

log = logging.getLogger("openspeak_bot")

PROTOCOL_VERSION = 2
# Unless set otherwise, the server lets ten messages follow each other, then one per second.
BURST = 10
INTERVAL = 1.0
# After these, connecting again would only be refused again.
FINAL_ERRORS = {"authentication_failed", "banned", "kicked", "unsupported_version",
                "certificate_changed"}
# As in the voice client, for addresses and links without a port.
DEFAULT_PORT = 9870
# The server sends all channels and people at once, which is long on a large one.
MAX_MESSAGE = 8 * 1024 * 1024
LOCAL_HOSTS = {"127.0.0.1", "localhost", "::1"}


def _element(der: bytes, at: int) -> tuple[int, int]:
    """Where the content of the DER element at `at` starts, and where the element ends."""
    length = der[at + 1]
    at += 2
    if length & 0x80:
        count = length & 0x7F
        length = int.from_bytes(der[at:at + count], "big")
        at += count
    return at, at + length


def key_fingerprint(certificate: bytes) -> str:
    """What identifies a server: SHA-256 of the public key in its certificate (DER), in Base64
    for URLs, as the server shows it in its log and web interface."""
    tbs, _ = _element(certificate, 0)
    at, _ = _element(certificate, tbs)
    if certificate[at] == 0xA0:  # The version, if it is there.
        at = _element(certificate, at)[1]
    for _ in range(5):  # Serial number, signature, issuer, validity, subject.
        at = _element(certificate, at)[1]
    key = certificate[at:_element(certificate, at)[1]]
    return base64.urlsafe_b64encode(hashlib.sha256(key).digest()).rstrip(b"=").decode()


class BotError(Exception):
    """The server refused something. `code` is one of the error codes in docs/protocol.md."""

    def __init__(self, code: str, message: str = ""):
        super().__init__(f"{code}: {message}" if message else code)
        self.code = code
        self.message = message


@dataclass
class User:
    session_id: int
    nickname: str
    channel_id: int
    account_id: int | None = None
    muted: bool = False
    deafened: bool = False
    away: bool = False
    sharing: bool = False
    bot: bool = False
    admin: bool = False
    # Of the profile's key, like 7F3A-91C2-4B5D-0E11. Accounts with a password and bots have none.
    fingerprint: str | None = None

    @classmethod
    def _of(cls, data: dict[str, Any]) -> User:
        return cls(
            session_id=data["session_id"],
            nickname=data["nickname"],
            channel_id=data["channel_id"],
            account_id=data.get("account_id"),
            muted=data.get("muted", False),
            deafened=data.get("deafened", False),
            away=data.get("away", False),
            sharing=data.get("sharing", False),
            bot=data.get("bot", False),
            admin=data.get("admin", False),
            fingerprint=data.get("fingerprint"),
        )


@dataclass
class Channel:
    id: int
    name: str
    parent_id: int | None = None
    temporary: bool = False
    afk: bool = False
    password: bool = False
    """Whether a password leads into it, for those who may not join otherwise."""

    @classmethod
    def _of(cls, data: dict[str, Any]) -> Channel:
        return cls(
            id=data["id"],
            name=data["name"],
            parent_id=data.get("parent_id"),
            temporary=data.get("temporary", False),
            afk=data.get("afk", False),
            password=data.get("password", False),
        )


@dataclass
class Message:
    """A text in a channel, or to the bot alone if `private`."""

    bot: Bot = field(repr=False)
    text: str
    author: User | None
    author_name: str
    channel_id: int | None
    private: bool

    async def reply(self, text: str) -> None:
        """Answers where the message was written: privately, or in the channel."""
        if self.private and self.author:
            await self.bot.send_private(self.author.session_id, text)
        elif self.channel_id is not None:
            await self.bot.send(self.channel_id, text)


Handler = Callable[..., Awaitable[None]]


def _people(allowed: Collection[str | int]) -> frozenset[str | int]:
    """Fingerprints and account ids, ready to compare. Anything else is a mistake, such as None from
    a setting that is missing, which must not let in those without a fingerprint."""
    if isinstance(allowed, str) or not all(isinstance(who, (str, int)) for who in allowed):
        raise TypeError("allowed is a list of fingerprints and account ids")
    return frozenset(who.strip().upper() if isinstance(who, str) else who for who in allowed)


def _with_port(address: str) -> str:
    host, slash, path = address.partition("/")
    if urlsplit("//" + host).port is None:
        host = f"{host}:{DEFAULT_PORT}"
    return host + slash + path


class Bot:
    """Connects to `address` (`host:port`, a link such as `openspeak://host:port#key`, or a
    `wss://` URL) with the bot's `key`. Without a port it is 9870, or 443 in a `wss://` URL.

    Servers encrypt with a certificate they made for themselves, unless an authority signed
    theirs. For such a certificate, give the key the server shows as `fingerprint`, or use a link
    with it. Only this computer can be reached without encryption, with `tls=False`.

    Register handlers with the decorators, then call `run()`. The bot connects again by itself
    after the connection is lost, unless its key was refused or it was kicked or banned.
    """

    def __init__(
        self,
        address: str,
        key: str,
        *,
        prefix: str = "!",
        fingerprint: str | None = None,
        tls: bool = True,
    ):
        if address.lower().startswith("openspeak://"):
            link = urlsplit(address)
            fingerprint = fingerprint or link.fragment or None
            plain = "tls=0" in link.query.split("&")
            address = ("ws://" if plain else "wss://") + _with_port(link.netloc)
        elif "://" not in address:
            address = ("wss://" if tls else "ws://") + _with_port(address)
        self.url = address.rstrip("/") + ("" if address.endswith("/ws") else "/ws")
        parts = urlsplit(self.url)  # Whose scheme is in small letters, however it was written.
        if parts.scheme not in ("ws", "wss"):
            raise ValueError("an address is host:port, or starts with openspeak:// or wss://")
        if parts.scheme == "ws" and (parts.hostname or "") not in LOCAL_HOSTS:
            raise ValueError("only this computer can be reached without encryption")
        self.key = key
        self.prefix = prefix
        self.fingerprint = fingerprint
        self._ssl: ssl.SSLContext | None = None
        if parts.scheme == "wss":
            self._ssl = ssl.create_default_context()
            if fingerprint:  # The key counts, compared after the handshake.
                self._ssl.check_hostname = False
                self._ssl.verify_mode = ssl.CERT_NONE

        self.session_id: int | None = None
        self.server_name = ""
        self.users: dict[int, User] = {}
        self.channels: dict[int, Channel] = {}

        self._handlers: dict[str, list[Handler]] = {}
        # With those who may give the command, or None for everybody.
        self._commands: dict[str, tuple[Handler, frozenset[str | int] | None]] = {}
        self._connection: ClientConnection | None = None
        self._connected = asyncio.Event()
        self.player = Player(self)
        self._tasks: set[asyncio.Task[None]] = set()
        self._tokens = float(BURST)
        self._interval = INTERVAL
        self._turn = asyncio.Lock()
        self._welcomed = False
        self._refilled = time.monotonic()
        self._stop = asyncio.Event()

    # --- What the bot knows -------------------------------------------------------------

    @property
    def me(self) -> User | None:
        return self.users.get(self.session_id) if self.session_id is not None else None

    def channel_named(self, name: str) -> Channel | None:
        return next((c for c in self.channels.values() if c.name.lower() == name.lower()), None)

    def user_named(self, nickname: str) -> User | None:
        return next((u for u in self.users.values() if u.nickname.lower() == nickname.lower()), None)

    def users_in(self, channel_id: int) -> list[User]:
        return [u for u in self.users.values() if u.channel_id == channel_id]

    @property
    def connected(self) -> bool:
        return self._connection is not None

    # --- Handlers --------------------------------------------------------------------------

    def _register(self, event: str) -> Callable[[Handler], Handler]:
        def register(handler: Handler) -> Handler:
            if not inspect.iscoroutinefunction(handler):
                raise TypeError(f"{handler.__name__} must be declared with async def")
            self._handlers.setdefault(event, []).append(handler)
            return handler

        return register

    def on_ready(self, handler: Handler) -> Handler:
        """`handler()` after every (re)connection, once users and channels are known."""
        return self._register("ready")(handler)

    def on_message(self, handler: Handler) -> Handler:
        """`handler(message)` for every text the bot receives, except its own."""
        return self._register("message")(handler)

    def on_join(self, handler: Handler) -> Handler:
        """`handler(user)` when somebody connects to the server."""
        return self._register("join")(handler)

    def on_leave(self, handler: Handler) -> Handler:
        """`handler(user)` when somebody disconnects."""
        return self._register("leave")(handler)

    def on_move(self, handler: Handler) -> Handler:
        """`handler(user, old_channel_id)` when somebody changes the channel."""
        return self._register("move")(handler)

    def command(
        self, name: str, *, allowed: Collection[str | int] | None = None
    ) -> Callable[[Handler], Handler]:
        """`handler(message, arguments)` for messages like `!name arguments`, from everybody or
        only from those in `allowed`: fingerprints of profiles, such as "7F3A-91C2-4B5D-0E11",
        and account ids. A nickname proves nothing, somebody else can take it."""
        people = None if allowed is None else _people(allowed)

        def register(handler: Handler) -> Handler:
            if not inspect.iscoroutinefunction(handler):
                raise TypeError(f"{handler.__name__} must be declared with async def")
            self._commands[name.lower()] = handler, people
            return handler

        return register

    # --- Doing things ------------------------------------------------------------------------

    async def send(self, channel_id: int, text: str) -> None:
        """Writes in a channel. The bot must be in it; see `join`."""
        await self._send("send_channel_message", channel_id=channel_id, text=text)

    async def send_private(self, session_id: int, text: str) -> None:
        await self._send("send_private_message", session_id=session_id, text=text)

    async def join(self, channel_id: int, password: str | None = None) -> None:
        """Goes into a channel. Once the password of one is given, the server remembers it until the
        connection ends or the password changes."""
        given = {} if password is None else {"password": password}
        await self._send("join", channel_id=channel_id, **given)

    async def move(self, session_id: int, channel_id: int) -> None:
        await self._send("move_user", session_id=session_id, channel_id=channel_id)

    async def kick(self, session_id: int, reason: str | None = None) -> None:
        await self._send("kick", session_id=session_id, reason=reason or "")

    def play(self, source: str | os.PathLike[str]) -> asyncio.Task[None]:
        """Plays a file, or an http(s) link such as web radio, in the bot's channel. Needs
        ffmpeg and the permission to speak there. See `player` for pausing, volume and more."""
        return self.player.play(source)

    async def _send_sound(self, packet: bytes) -> None:
        if self._connection is not None:
            try:
                await self._connection.send(packet)
            except ConnectionClosed:
                pass  # The connection loop notices and connects again.

    async def _send(self, kind: str, **data: Any) -> None:
        if kind.startswith("send_") and self._connection is not None:
            await self._wait_for_turn()
        connection = self._connection  # May have gone while waiting.
        if connection is None:
            raise BotError("not_connected", "the bot is not connected")
        message = {"v": PROTOCOL_VERSION, "type": kind, "data": data}
        await connection.send(json.dumps(message))

    async def _wait_for_turn(self) -> None:
        """Paces messages so that the server does not refuse them."""
        async with self._turn:  # One after the other, or all would wait for the same moment.
            now = time.monotonic()
            self._tokens = min(BURST, self._tokens + (now - self._refilled) / self._interval)
            self._refilled = now
            if self._tokens < 1:
                await asyncio.sleep((1 - self._tokens) * self._interval * 1.05)  # A little to spare.
                self._tokens = 1.0
                self._refilled = time.monotonic()
            self._tokens -= 1

    def _slow_down(self) -> None:
        """This server allows less than others."""
        self._interval = min(self._interval * 2, 60.0)
        self._tokens = min(self._tokens, 0.0)
        self._refilled = time.monotonic()

    # --- Running -----------------------------------------------------------------------------

    def run(self) -> None:
        """Runs until stopped with Ctrl+C, or until the server refuses the bot for good."""
        try:
            asyncio.run(self.start())
        except KeyboardInterrupt:
            pass

    async def start(self) -> None:
        """Like `run`, inside a running event loop."""
        delay = 1.0
        self._stop.clear()
        while not self._stop.is_set():
            self._welcomed = False
            try:
                await self._session()
            except BotError as error:
                if error.code in FINAL_ERRORS:
                    raise
                log.warning("refused: %s", error)
            # InvalidHandshake: a proxy in front of the server answers while that starts again.
            except (OSError, ConnectionClosed, InvalidHandshake, asyncio.TimeoutError) as error:
                log.warning("connection lost: %s", error)
            if self._stop.is_set():
                break
            if self._welcomed:  # However it ended, the server was there.
                delay = 1.0
            log.info("connecting again in %.0f seconds", delay)
            try:
                await asyncio.wait_for(self._stop.wait(), delay)
            except asyncio.TimeoutError:
                pass
            delay = min(delay * 2, 60.0)

    async def stop(self) -> None:
        self._stop.set()
        self.player.stop()
        if self._connection is not None:
            await self._connection.close()

    async def _session(self) -> None:
        async with connect(self.url, ssl=self._ssl, max_size=MAX_MESSAGE, open_timeout=10) as connection:
            # Without encryption, which only this computer can do, there is no certificate.
            if self.fingerprint and self._ssl:
                certificate = connection.transport.get_extra_info("ssl_object").getpeercert(True)
                if key_fingerprint(certificate) != self.fingerprint:
                    raise BotError("certificate_changed",
                                   "the server's certificate has another key than the one given")
            hello = {"nickname": "", "bot_key": self.key}
            await connection.send(json.dumps({"v": PROTOCOL_VERSION, "type": "hello", "data": hello}))
            first = json.loads(await asyncio.wait_for(connection.recv(), 10))
            if first["type"] == "challenge":
                # For people's profiles; bots log in with their key instead.
                first = json.loads(await asyncio.wait_for(connection.recv(), 10))
            if first["type"] == "error":
                raise BotError(first["data"]["code"], first["data"].get("message", ""))
            self._welcome(first["data"])
            self._welcomed = True
            if self._stop.is_set():  # While it was connecting.
                return
            self._connection = connection
            self._connected.set()
            try:
                log.info("connected to %s as %s", self.server_name, self.me and self.me.nickname)
                self._emit("ready")
                async for raw in connection:
                    await self._receive(json.loads(raw))
            finally:
                self._connection = None
                self._connected.clear()

    def _welcome(self, data: dict[str, Any]) -> None:
        self.session_id = data["session_id"]
        self.server_name = data.get("server_name", "")
        self.channels = {c["id"]: Channel._of(c) for c in data["channels"]}
        self.users = {u["session_id"]: User._of(u) for u in data["users"]}

    async def _receive(self, message: dict[str, Any]) -> None:
        kind, data = message.get("type"), message.get("data") or {}
        if kind == "error":
            error = BotError(data["code"], data.get("message", ""))
            if error.code in FINAL_ERRORS:
                raise error
            if error.code == "too_many_messages":
                self._slow_down()
            log.warning("the server refused a request: %s", error)
        elif kind == "user_joined":
            user = User._of(data["user"])
            self.users[user.session_id] = user
            self._emit("join", user)
        elif kind == "user_left":
            user = self.users.pop(data["session_id"], None)
            if user:
                self._emit("leave", user)
        elif kind == "user_moved":
            user = self.users.get(data["session_id"])
            if user:
                old, user.channel_id = user.channel_id, data["channel_id"]
                self._emit("move", user, old)
        elif kind == "user_state":
            user = self.users.get(data["session_id"])
            if user:
                user.muted = data.get("muted", user.muted)
                user.deafened = data.get("deafened", user.deafened)
                user.away = data.get("away", user.away)
        elif kind == "user_badges":
            user = self.users.get(data["session_id"])
            if user:
                user.admin = data.get("admin", user.admin)
        elif kind == "user_sharing":
            user = self.users.get(data["session_id"])
            if user:
                user.sharing = data["sharing"]
        elif kind in ("channel_created", "channel_changed"):
            channel = Channel._of(data["channel"])
            self.channels[channel.id] = channel
        elif kind == "channel_removed":
            self.channels.pop(data["channel_id"], None)
        elif kind in ("channel_message", "private_message"):
            await self._text(kind == "private_message", data)
        # Anything else is of no interest to bots, or newer than this library.

    async def _text(self, private: bool, data: dict[str, Any]) -> None:
        sender = data.get("from", 0)
        if sender == self.session_id:
            return  # The server confirms our own messages.
        author = self.users.get(sender)
        name = author.nickname if author else data.get("bot_name") or "?"
        message = Message(
            bot=self,
            text=data["text"],
            author=author,
            author_name=name,
            channel_id=None if private else data.get("channel_id"),
            private=private,
        )
        self._emit("message", message)
        if author and not author.bot and message.text.startswith(self.prefix):
            name, _, arguments = message.text[len(self.prefix) :].partition(" ")
            handler, people = self._commands.get(name.lower(), (None, None))
            if handler and people is not None and people.isdisjoint((author.fingerprint, author.account_id)):
                log.info("%s may not use the command %s", author.nickname, name.lower())
            elif handler:
                self._start(handler, message, arguments.strip())

    def _emit(self, event: str, *arguments: Any) -> None:
        for handler in self._handlers.get(event, []):
            self._start(handler, *arguments)

    def _start(self, handler: Handler, *arguments: Any) -> None:
        """Runs a handler apart: one that takes long, such as one that waits until a song has
        ended, must not keep the bot from hearing what comes meanwhile."""
        task = asyncio.create_task(self._call(handler, *arguments))
        self._tasks.add(task)  # Or it could be thrown away while it runs.
        task.add_done_callback(self._tasks.discard)

    async def _call(self, handler: Handler, *arguments: Any) -> None:
        # A mistake in one handler must not take the bot offline.
        try:
            await handler(*arguments)
        except (BotError, ConnectionClosed) as error:
            log.warning("%s: %s", handler.__name__, error)
        except Exception:
            log.exception("error in %s", handler.__name__)

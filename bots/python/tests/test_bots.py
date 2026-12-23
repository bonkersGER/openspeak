"""Runs the example bots against a real server, with people played by plain WebSocket clients.

Needs the server built in release mode, which keeps its data in an SQLite file of its own:

    python -m unittest discover -s tests
"""

import asyncio
import base64
import hashlib
import http.server
import importlib
import json
import os
import shutil
import re
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from pathlib import Path
from unittest import mock

from websockets.asyncio.client import connect
from websockets.asyncio.server import serve

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE.parent), str(HERE.parent / "examples")]

from openspeak_bot import Bot, BotError, PlayerError, check_link  # noqa: E402
from openspeak_bot.player import Player, ffmpeg_program, ogg_packets, source_arguments  # noqa: E402

import ed25519  # noqa: E402

EXE = ".exe" if os.name == "nt" else ""
PROGRAM = os.environ.get("OPENSPEAK_SERVER") or str(ROOT / f"server/target/release/openspeak-server{EXE}")
# A real client that only listens; see client/tests/e2e.cpp.
LISTENER = os.environ.get("OPENSPEAK_E2E") or str(ROOT / f"client/build/Release/openspeak-e2e{EXE}")
if not Path(LISTENER).exists():
    LISTENER = str(ROOT / f"client/build/openspeak-e2e{EXE}")
BUNDLED_FFMPEG = next(ROOT.glob(".tools/ffmpeg/*/bin/ffmpeg.exe"), None)
if BUNDLED_FFMPEG and not os.environ.get("OPENSPEAK_FFMPEG"):
    os.environ["OPENSPEAK_FFMPEG"] = str(BUNDLED_FFMPEG)
FFMPEG = os.environ.get("OPENSPEAK_FFMPEG") or shutil.which("ffmpeg")


def tone(path: Path, seconds: float, left_only: bool = False) -> Path:
    """A 440 Hz tone, on both sides or only the left."""
    pan = "pan=stereo|c0=c0|c1=0*c0" if left_only else "pan=stereo|c0=c0|c1=c0"
    subprocess.run([FFMPEG, "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi",
                    "-i", f"sine=frequency=440:duration={seconds}", "-af", pan, str(path)],
                   check=True)
    return path


@unittest.skipUnless(FFMPEG, "ffmpeg is not installed")
class SoundTest(unittest.IsolatedAsyncioTestCase):
    """Without a server."""

    async def test_only_files_and_web_links_are_played(self):
        for refused in ("file:///etc/passwd", "ftp://example.org/a.mp3", "concat:a|b", "no such file"):
            with self.assertRaises(PlayerError, msg=refused):
                source_arguments(refused)
        self.assertIn("https://example.org/radio", source_arguments("https://example.org/radio"))

    async def test_ffmpeg_makes_20_ms_packets_of_stereo_opus(self):
        with tempfile.TemporaryDirectory() as folder:
            path = tone(Path(folder) / "tone.wav", 1)
            process = await asyncio.create_subprocess_exec(
                ffmpeg_program(), "-loglevel", "error", "-i", str(path), "-c:a", "libopus", "-ac", "2",
                "-frame_duration", "20", "-f", "ogg", "pipe:1", stdout=asyncio.subprocess.PIPE)
            packets = [p async for p in ogg_packets(process.stdout)]
            await process.wait()
        self.assertIn(len(packets), (50, 51))
        # Configuration 31 is CELT fullband 20 ms, and the stereo bit is set.
        self.assertTrue(all(p[0] >> 3 == 31 and p[0] & 4 for p in packets), packets[0][:2])


def free_port() -> int:
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class Person:
    """Somebody in a voice client, as far as text goes."""

    def __init__(self, connection, session_id: int, fingerprint: str):
        self.connection = connection
        self.session_id = session_id
        self.fingerprint = fingerprint

    @classmethod
    async def join(cls, port: int, nickname: str) -> "Person":
        connection = await connect(f"ws://127.0.0.1:{port}/ws")
        challenge = json.loads(await connection.recv())
        assert challenge["type"] == "challenge", challenge
        seed = hashlib.sha256(f"test profile {nickname}".encode()).digest()
        login = f"openspeak login v1\n{challenge['data']['nonce']}\n{challenge['data']['server_id']}"
        identity = {
            "public_key": base64.b64encode(ed25519.public_key(seed)).decode(),
            "signature": base64.b64encode(ed25519.sign(seed, login.encode())).decode(),
        }
        hello = {"nickname": nickname, "identity": identity}
        await connection.send(json.dumps({"v": 2, "type": "hello", "data": hello}))
        welcome = json.loads(await connection.recv())
        assert welcome["type"] == "welcome", welcome
        digest = hashlib.sha256(ed25519.public_key(seed)).hexdigest().upper()
        fingerprint = "-".join(digest[at:at + 4] for at in range(0, 16, 4))
        return cls(connection, welcome["data"]["session_id"], fingerprint)

    async def say(self, channel_id: int, text: str) -> None:
        data = {"channel_id": channel_id, "text": text}
        await self.connection.send(json.dumps({"v": 2, "type": "send_channel_message", "data": data}))

    async def whisper(self, session_id: int, text: str) -> None:
        data = {"session_id": session_id, "text": text}
        await self.connection.send(json.dumps({"v": 2, "type": "send_private_message", "data": data}))

    async def heard(self, kind: str, matches=lambda data: True) -> dict:
        async def wait():
            while True:
                message = json.loads(await self.connection.recv())
                if message["type"] == kind and matches(message["data"]):
                    return message["data"]

        return await asyncio.wait_for(wait(), 10)


class Listening:
    """Stands in for a bot, and notes when each packet of sound came."""

    def __init__(self):
        self.connected = True
        self.times = []

    async def _send_sound(self, packet):
        self.times.append(time.monotonic())


class Songs(http.server.BaseHTTPRequestHandler):
    """Serves a song. /slow.wav begins late, and /radio.wav says nothing about its length."""

    song = b""

    def do_GET(self):
        if self.path == "/slow.wav":
            time.sleep(1.5)
        self.send_response(200)
        if self.path != "/radio.wav":
            self.send_header("Content-Length", str(len(self.song)))
        self.end_headers()
        try:
            self.wfile.write(self.song)
        except OSError:
            pass  # ffmpeg has heard enough.

    def log_message(self, *_):
        pass


@unittest.skipUnless(FFMPEG, "ffmpeg is not installed")
class LinkTest(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        with tempfile.TemporaryDirectory() as folder:
            Songs.song = tone(Path(folder) / "song.wav", 3).read_bytes()
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Songs)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.address = f"http://127.0.0.1:{self.server.server_port}"

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()

    async def test_songs_behind_links_go_on_where_they_were(self):
        listener = Listening()
        player = Player(listener)
        playing = player.play(f"{self.address}/song.wav")
        while player.position < 1:
            await asyncio.sleep(0.02)
        player.volume = 0.5
        await asyncio.wait_for(playing, 15)
        # Three seconds, and not one of them twice.
        self.assertAlmostEqual(len(listener.times) * 0.02, 3, delta=0.3)

    async def test_what_begins_late_is_not_sent_in_a_burst(self):
        listener = Listening()
        await asyncio.wait_for(Player(listener).play(f"{self.address}/slow.wav"), 15)
        early = [t for t in listener.times if t - listener.times[0] < 0.4]
        self.assertLess(len(early), 40, "at most 0.2 s ahead")


def resolves_to(*addresses: str):
    """Every name has these addresses, without asking anybody."""
    found = [(socket.AF_INET6 if ":" in a else socket.AF_INET, socket.SOCK_STREAM, 0, "", (a, 0))
             for a in addresses]
    return mock.patch.object(socket, "getaddrinfo", return_value=found)


class ForeignLinkTest(unittest.IsolatedAsyncioTestCase):
    """Links that people write in the chat. Needs neither a server nor ffmpeg."""

    def music(self, **environment: str):
        environment = {"OPENSPEAK_ADDRESS": "127.0.0.1:1", "OPENSPEAK_BOT_KEY": "key", "OPENSPEAK_TLS": "0",
                       "OPENSPEAK_MUSIC_HOSTS": "", **environment}
        with mock.patch.dict(os.environ, environment):
            return importlib.reload(importlib.import_module("music"))

    async def test_links_into_the_own_network_are_refused(self):
        # Addresses are not looked up anywhere.
        for refused in ("http://127.0.0.1/", "http://127.0.0.1:9870/a.mp3", "http://10.0.0.1/",
                        "http://172.16.0.1/", "https://192.168.1.1/", "http://169.254.169.254/",
                        "http://100.64.0.1/", "http://0.0.0.0/", "http://224.0.0.1/", "http://[::1]/",
                        "http://[::ffff:192.168.1.1]/", "http://[fd00::1]/", "http://user@127.0.0.1/",
                        "http://example.org@127.0.0.1/", "http://127.0.0.1#@example.org/"):
            with self.assertRaises(PlayerError, msg=refused):
                await check_link(refused)
        await check_link("http://1.1.1.1/radio")
        await check_link("https://[2606:4700:4700::1111]:8443/radio")

    async def test_every_address_of_a_name_counts(self):
        with resolves_to("1.1.1.1", "2606:4700:4700::1111"):
            await check_link("https://radio.example.org/stream")
        for inside in ("192.168.1.1", "::1", "fe80::1"):
            with resolves_to("1.1.1.1", inside), self.assertRaises(PlayerError, msg=inside):
                await check_link("https://radio.example.org/stream")
        with mock.patch.object(socket, "getaddrinfo", side_effect=socket.gaierror("no such name")):
            with self.assertRaises(PlayerError):
                await check_link("https://radio.example.org/stream")

    async def test_what_is_no_web_link_is_refused(self):
        with resolves_to("1.1.1.1"):
            for refused in ("", "music.mp3", "file:///etc/passwd", "ftp://example.org/a.mp3", "http://",
                            "http:///a", "http://[::1", "http://example.org:port/", "http://example.org/a b",
                            "http://exam\nple.org/"):
                with self.assertRaises(PlayerError, msg=refused):
                    await check_link(refused)

    async def test_with_a_list_only_its_hosts_are_allowed(self):
        with mock.patch.object(socket, "getaddrinfo", side_effect=AssertionError("asked for no reason")):
            hosts = ["Radio.example.org", "192.168.1.20"]
            await check_link("https://radio.EXAMPLE.org:8000/stream", hosts)
            await check_link("http://192.168.1.20/", hosts)
            for refused in ("http://example.org/", "http://radio.example.org.example.net/", "http://192.168.1.2/"):
                with self.assertRaises(PlayerError, msg=refused):
                    await check_link(refused, hosts)
            with self.assertRaises(PlayerError):
                await check_link("https://radio.example.org/", [])

    async def test_the_music_bot_checks_links(self):
        music = self.music(OPENSPEAK_MUSIC_LINKS="1")
        message = mock.Mock(author_name="Anna", reply=mock.AsyncMock())
        with mock.patch.object(music, "start_queue"):
            with self.assertLogs("music", "WARNING") as log:
                await music.play(message, "http://192.168.1.1:22/")
            message.reply.assert_awaited_once_with("This link cannot be played here.")
            self.assertIn("192.168.1.1", log.output[0])
            self.assertEqual(music.queue, [])
            with resolves_to("1.1.1.1"):
                await music.play(message, "https://radio.example.org/stream")
            message.reply.assert_awaited_with("Playing: https://radio.example.org/stream")
            self.assertEqual(len(music.queue), 1)

    async def test_the_music_bot_can_be_limited_to_some_hosts(self):
        music = self.music(OPENSPEAK_MUSIC_LINKS="1", OPENSPEAK_MUSIC_HOSTS="radio.example.org, 192.168.1.20")
        message = mock.Mock(author_name="Anna", reply=mock.AsyncMock())
        with mock.patch.object(music, "start_queue"), self.assertLogs("music", "WARNING"):
            await music.play(message, "http://192.168.1.20/stream")
            await music.play(message, "https://example.org/stream")
        self.assertEqual([source for source, _ in music.queue], ["http://192.168.1.20/stream"])


class ConnectionTest(unittest.IsolatedAsyncioTestCase):
    """With a server made up here."""

    async def test_addresses_have_the_port_of_the_client(self):
        for address, url in {
            "voice.example.org": "wss://voice.example.org:9870/ws",
            "voice.example.org:443": "wss://voice.example.org:443/ws",
            "openspeak://voice.example.org#key": "wss://voice.example.org:9870/ws",
            "openspeak://[2001:db8::1]:9000": "wss://[2001:db8::1]:9000/ws",
            "[2001:db8::1]": "wss://[2001:db8::1]:9870/ws",
            "wss://voice.example.org": "wss://voice.example.org/ws",
        }.items():
            self.assertEqual(Bot(address, "key").url, url)

    async def test_refuses_to_send_the_key_without_encryption(self):
        for address in ["WS://example.org:9870", "ws://example.org", "openspeak://example.org?tls=0", "http://localhost"]:
            with self.subTest(address), self.assertRaises(ValueError):
                Bot(address, "key")
        self.assertTrue(Bot("WS://localhost:9870", "key").url.lower().startswith("ws://localhost"))

    async def test_stops_while_it_waits_for_the_server(self):
        bot = Bot(f"127.0.0.1:{free_port()}", "key", tls=False)
        running = asyncio.create_task(bot.start())
        await asyncio.sleep(3)  # Waiting before another try by now.
        self.assertFalse(running.done())
        await bot.stop()
        await asyncio.wait_for(running, 1)

    async def test_goes_on_after_a_proxy_without_server_and_takes_long_messages(self):
        tries = 0

        def starting(connection, request):
            nonlocal tries
            tries += 1
            return connection.respond(502, "the server is starting") if tries == 1 else None

        async def session(connection):
            await connection.recv()
            channels = [{"id": n, "name": f"Channel {n} " + "x" * 20, "temporary": False,
                         "parent_id": None} for n in range(1, 3001)]
            data = {"session_id": 1, "server_name": "Large", "channels": channels, "users": []}
            await connection.send(json.dumps({"v": 2, "type": "welcome", "data": data}))
            await connection.wait_closed()

        async with serve(session, "127.0.0.1", 0, process_request=starting) as server:
            port = server.sockets[0].getsockname()[1]
            bot = Bot(f"127.0.0.1:{port}", "key", tls=False)
            ready = asyncio.Event()

            @bot.on_ready
            async def _():
                ready.set()

            running = asyncio.create_task(bot.start())
            await asyncio.wait_for(ready.wait(), 10)
            self.assertEqual((tries, len(bot.channels)), (2, 3000))
            await bot.stop()
            await asyncio.wait_for(running, 10)


    async def test_goes_on_listening_while_a_handler_waits(self):
        written = []

        async def session(connection):
            await connection.recv()
            anna = {"session_id": 2, "nickname": "Anna", "channel_id": 1}
            data = {"session_id": 1, "server_name": "S", "users": [anna],
                    "channels": [{"id": 1, "name": "Lobby", "temporary": False, "parent_id": None}]}
            await connection.send(json.dumps({"v": 2, "type": "welcome", "data": data}))
            for text in ("!wait", "!say"):
                message = {"from": 2, "channel_id": 1, "text": text}
                await connection.send(json.dumps({"v": 2, "type": "channel_message", "data": message}))
            async for raw in connection:
                written.append(json.loads(raw)["data"]["text"])

        async with serve(session, "127.0.0.1", 0) as server:
            bot = Bot(f"127.0.0.1:{server.sockets[0].getsockname()[1]}", "key", tls=False)

            @bot.command("wait")
            async def wait(message, arguments):
                await asyncio.Event().wait()

            @bot.command("say")
            async def say(message, arguments):
                # All at once: ten go out, the others one after the other.
                await asyncio.gather(*(message.reply(str(n)) for n in range(12)))

            running = asyncio.create_task(bot.start())
            began = time.monotonic()
            while len(written) < 12 and time.monotonic() - began < 10:
                await asyncio.sleep(0.05)
            self.assertEqual(written, [str(n) for n in range(12)])
            self.assertGreater(time.monotonic() - began, 1.9)
            await bot.stop()
            await asyncio.wait_for(running, 10)

    async def test_commands_can_be_limited_to_some_people(self):
        written = []
        people = [
            {"session_id": 2, "nickname": "Anna", "account_id": 7, "fingerprint": "7F3A-91C2-4B5D-0E11"},
            {"session_id": 3, "nickname": "Admin", "account_id": 1, "fingerprint": None},
            {"session_id": 4, "nickname": "Otto", "account_id": 8, "fingerprint": "0000-1111-2222-3333"},
            {"session_id": 5, "nickname": "Other", "account_id": 2, "fingerprint": None},
        ]

        async def session(connection):
            await connection.recv()
            data = {"session_id": 1, "server_name": "S", "users": [{**p, "channel_id": 1} for p in people],
                    "channels": [{"id": 1, "name": "Lobby", "temporary": False, "parent_id": None}]}
            await connection.send(json.dumps({"v": 2, "type": "welcome", "data": data}))
            for text in ("!some", "!nobody", "!all"):
                for person in people:
                    message = {"from": person["session_id"], "channel_id": 1, "text": text}
                    await connection.send(json.dumps({"v": 2, "type": "channel_message", "data": message}))
            async for raw in connection:
                written.append(json.loads(raw)["data"]["text"])

        async with serve(session, "127.0.0.1", 0) as server:
            bot = Bot(f"127.0.0.1:{server.sockets[0].getsockname()[1]}", "key", tls=False)

            @bot.command("some", allowed=["7f3a-91c2-4b5d-0e11", 1])
            async def some(message, arguments):
                await message.reply(f"some {message.author.nickname}")

            @bot.command("nobody", allowed=[])
            async def nobody(message, arguments):
                await message.reply(f"nobody {message.author.nickname}")

            @bot.command("all")
            async def everybody(message, arguments):
                await message.reply(f"all {message.author.nickname}")

            running = asyncio.create_task(bot.start())
            began = time.monotonic()
            while len(written) < 6 and time.monotonic() - began < 10:
                await asyncio.sleep(0.05)
            self.assertEqual(written, ["some Anna", "some Admin", "all Anna", "all Admin", "all Otto", "all Other"])
            await bot.stop()
            await asyncio.wait_for(running, 10)

        # What is no list of people, such as a setting that is missing, must not let anybody in.
        for wrong in ("7F3A-91C2-4B5D-0E11", [None]):
            with self.assertRaises(TypeError):
                bot.command("some", allowed=wrong)

    async def test_the_music_bot_ends_with_songs_waiting(self):
        environment = {"OPENSPEAK_ADDRESS": "127.0.0.1:1", "OPENSPEAK_BOT_KEY": "key", "OPENSPEAK_TLS": "0"}
        with mock.patch.dict(os.environ, environment), mock.patch.object(sys, "path", [*sys.path]):
            sys.path.append(str(ROOT / "bots/python/examples"))
            music = importlib.reload(importlib.import_module("music"))
        started = []

        def play(source):
            started.append(source)
            return asyncio.create_task(asyncio.sleep(60))

        with mock.patch.object(music.bot, "play", play):
            music.queue += [("a", "A"), ("b", "B"), ("c", "C")]
            playing = asyncio.create_task(music.play_queue())
            await asyncio.sleep(0.05)
            # Skipped: the next one plays.
            next(t for t in asyncio.all_tasks() if "sleep" in repr(t.get_coro())).cancel()
            await asyncio.sleep(0.05)
            self.assertEqual(started, ["a", "b"])
            playing.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await asyncio.wait_for(playing, 2)
            self.assertEqual(started, ["a", "b"])


class BotTest(unittest.IsolatedAsyncioTestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.mkdtemp(prefix="openspeak-bots-")
        cls.database_url = "sqlite://" + Path(cls.folder, "test.db").as_posix()
        cls.keys = {name: cls.server_command("account", "bot", name).strip().splitlines()[-1]
                    for name in ("Dice", "Greeter", "Radio", "Music")}
        cls.keys["Guard"] = cls.server_command(
            "account", "bot", "Guard", "--group", "Moderator").strip().splitlines()[-1]
        cls.server_command("account", "add", "Boss", "--group", "Admin", answer="correct horse\n")
        cls.port = free_port()
        cls.server = None

    @classmethod
    def tearDownClass(cls):
        cls.stop_server()
        shutil.rmtree(cls.folder, ignore_errors=True)

    @classmethod
    def server_command(cls, *arguments: str, answer: str = "") -> str:
        return subprocess.run([PROGRAM, "--database-url", cls.database_url, *arguments],
                              check=True, capture_output=True, text=True, input=answer).stdout

    @classmethod
    def start_server(cls):
        arguments = ["--database-url", cls.database_url, "--listen", f"127.0.0.1:{cls.port}",
                     "--media-port", "0", "--relay-ports", "none"]
        cls.log = tempfile.NamedTemporaryFile(prefix="openspeak-server-", suffix=".log", delete=False)
        cls.server = subprocess.Popen([PROGRAM, *arguments], stdout=cls.log, stderr=subprocess.STDOUT)

    @classmethod
    def server_key(cls) -> str:
        """The key of the certificate the server made for itself, as it logs it."""
        for _ in range(100):
            with open(cls.log.name, encoding="utf-8", errors="replace") as log:
                found = re.search(r"certificate key ([A-Za-z0-9_-]{43})", log.read())
            if found:
                return found.group(1)
            time.sleep(0.1)
        raise AssertionError("the server did not log the key of its certificate")

    @classmethod
    def stop_server(cls):
        if cls.server:
            cls.server.kill()
            cls.server.wait()
            cls.server = None
            cls.log.close()
            os.unlink(cls.log.name)

    async def asyncSetUp(self):
        self.start_server()
        for _ in range(100):
            try:
                _, writer = await asyncio.open_connection("127.0.0.1", self.port)
                writer.close()
                break
            except OSError:
                await asyncio.sleep(0.1)
        self.running = []

    async def asyncTearDown(self):
        for bot, task in self.running:
            await bot.stop()
            task.cancel()
        self.stop_server()

    def example(self, name: str, key: str) -> Bot:
        os.environ.update(OPENSPEAK_ADDRESS=f"127.0.0.1:{self.port}", OPENSPEAK_BOT_KEY=key,
                          OPENSPEAK_TLS="0")
        module = importlib.reload(importlib.import_module(name))
        return module.bot

    async def started(self, bot: Bot) -> Bot:
        ready = asyncio.Event()

        @bot.on_ready
        async def signal():
            ready.set()

        self.running.append((bot, asyncio.create_task(bot.start())))
        await asyncio.wait_for(ready.wait(), 10)
        return bot

    async def test_examples_answer_people(self):
        dice = await self.started(self.example("dice", self.keys["Dice"]))
        greeter = await self.started(self.example("greeter", self.keys["Greeter"]))
        lobby = dice.me.channel_id
        self.assertTrue(dice.me.bot)

        anna = await Person.join(self.port, "Anna")
        greeting = await anna.heard("channel_message", lambda d: d["from"] == greeter.session_id)
        self.assertEqual(greeting["text"], "Welcome, Anna!")
        self.assertIn(anna.session_id, dice.users)
        self.assertEqual(dice.users[anna.session_id].fingerprint, anna.fingerprint)
        self.assertIsNone(dice.me.fingerprint)

        await anna.say(lobby, "!roll 3d6")
        answer = await anna.heard("channel_message", lambda d: d["from"] == dice.session_id)
        self.assertRegex(answer["text"], r"^Anna rolls \d \+ \d \+ \d = \d+$")

        await anna.whisper(dice.session_id, "!roll lots")
        answer = await anna.heard("private_message", lambda d: d["from"] == dice.session_id)
        self.assertEqual(answer["text"], "Write it like !roll 2d6.")

        # Bots ignore each other's commands, and their own.
        await greeter.send(lobby, "!roll")
        await anna.say(lobby, "!roll d2")
        answer = await anna.heard("channel_message", lambda d: d["from"] == dice.session_id)
        self.assertTrue(answer["text"].startswith("Anna rolls"), answer)

    async def test_kicks_with_and_without_a_reason(self):
        guard = await self.started(Bot(f"ws://127.0.0.1:{self.port}/ws", self.keys["Guard"]))
        for reason in (None, "Too loud"):
            anna = await Person.join(self.port, "Anna")
            await guard.kick(anna.session_id, *([reason] if reason else []))
            error = await anna.heard("error")
            self.assertEqual(error["code"], "kicked")
            if reason:
                self.assertIn(reason, error["message"])

    async def test_enters_channels_with_their_password(self):
        login = self.api("POST", "/login", {"name": "Boss", "password": "correct horse"})
        channel = self.api("POST", "/channels", {"name": "Clan"}, login["token"])["id"]
        self.api("PUT", f"/channels/{channel}/access",
                 {"access": "restricted", "password": "sesame"}, login["token"])

        bot = await self.started(self.example("dice", self.keys["Dice"]))
        self.assertTrue(bot.channels[channel].password)
        lobby = bot.me.channel_id
        self.assertFalse(bot.channels[lobby].password)
        moved = asyncio.Queue()

        @bot.on_move
        async def follow(user, _old):
            await moved.put(user.channel_id)

        with self.assertLogs("openspeak_bot", "WARNING") as told:
            await bot.join(channel)
            await bot.join(channel, "sesame")
            self.assertEqual(await asyncio.wait_for(moved.get(), 10), channel)
        self.assertIn("channel_password", " ".join(told.output))
        # Once is enough.
        for place in (lobby, channel):
            await bot.join(place)
            self.assertEqual(await asyncio.wait_for(moved.get(), 10), place)

    def api(self, method: str, path: str, body: dict, token: str = "") -> dict:
        request = urllib.request.Request(
            f"http://127.0.0.1:{self.port}/api/v1{path}", json.dumps(body).encode(),
            {"Content-Type": "application/json", "Authorization": f"Bearer {token}"}, method=method)
        with urllib.request.urlopen(request, timeout=10) as answer:
            return json.loads(answer.read() or b"{}")

    async def test_connects_again_and_paces_messages(self):
        connections = []
        bot = self.example("dice", self.keys["Dice"])

        @bot.on_ready
        async def count():
            connections.append(bot.session_id)

        await self.started(bot)
        self.stop_server()
        self.start_server()
        for _ in range(100):
            if len(connections) == 2:
                break
            await asyncio.sleep(0.1)
        self.assertEqual(len(connections), 2, "the bot must come back by itself")

        anna = await Person.join(self.port, "Anna")
        for number in range(13):
            await bot.send(bot.me.channel_id, str(number))
        for number in range(13):
            message = await anna.heard("channel_message", lambda d: d["from"] == bot.session_id)
            self.assertEqual(message["text"], str(number), "none may be refused")

    @unittest.skipUnless(FFMPEG and Path(LISTENER).exists(), "needs ffmpeg and the client built")
    async def test_a_real_client_hears_the_bot_in_stereo(self):
        # As the web interface shows it when it is opened without encryption on this computer.
        link = f"openspeak://127.0.0.1:{self.port}?tls=0#" + "A" * 43
        bot = await self.started(Bot(link, key=self.keys["Radio"]))
        listener = await asyncio.create_subprocess_exec(
            LISTENER, "--listen", f"ws://127.0.0.1:{self.port}/ws", "8", stdout=asyncio.subprocess.PIPE)
        try:
            first = await asyncio.wait_for(listener.stdout.readline(), 15)
            self.assertTrue(first.startswith(b"connected"), first)
            with tempfile.TemporaryDirectory() as folder:
                started = time.monotonic()
                await bot.play(tone(Path(folder) / "left.wav", 2, left_only=True))
                took = time.monotonic() - started
            # Played at its pace, not faster.
            self.assertGreater(took, 1.6)
            heard = []
            while len(heard) < 30:
                line = (await asyncio.wait_for(listener.stdout.readline(), 5)).decode().split()
                if not line:
                    break
                speakers, left, right = line[1], float(line[3]), float(line[5])
                if str(bot.session_id) in speakers.split(","):
                    heard.append((left, right))
                elif heard:
                    break
        finally:
            listener.kill()
            await listener.wait()
        loud = [(left, right) for left, right in heard if left > -30]
        self.assertGreater(len(loud), 12, heard)
        self.assertTrue(all(right < left - 20 for left, right in loud), loud)

    @unittest.skipUnless(FFMPEG, "ffmpeg is not installed")
    async def test_music_bot_plays_from_its_folder(self):
        with tempfile.TemporaryDirectory() as folder:
            tone(Path(folder) / "Alpha.wav", 3)
            tone(Path(folder) / "Beta.wav", 3)
            os.environ["OPENSPEAK_MUSIC"] = folder
            music = await self.started(self.example("music", self.keys["Music"]))
            anna = await Person.join(self.port, "Anna")
            lobby = music.me.channel_id

            async def ask(text):
                await anna.say(lobby, text)
                return (await anna.heard("channel_message", lambda d: d["from"] == music.session_id))["text"]

            self.assertEqual(await ask("!play alp"), "Playing: Alpha")
            self.assertEqual(await ask("!play beta"), "Queued: Beta")
            self.assertEqual(await ask("!queue"), "Now: Alpha\n1. Beta")
            self.assertTrue(music.player.playing)
            self.assertEqual(await ask("!volume 50"), "Volume 50%")
            self.assertEqual(await ask("!play ../../Windows"), "Nothing called '../../Windows' in the music folder.")
            # Links only if whoever runs the bot allows them, and never to files.
            self.assertEqual(await ask("!play http://192.168.1.1/"),
                             "Links are turned off here, only files from the music folder.")
            with mock.patch.object(sys.modules["music"], "LINKS", True):
                self.assertEqual(await ask("!play file:///etc/passwd"), "Only http and https links.")
            await anna.say(lobby, "!pause")
            self.assertEqual(await ask("!queue"), "Now: Alpha (paused)\n1. Beta")
            await anna.say(lobby, "!resume")
            # Ten messages may follow each other, then one per second.
            await asyncio.sleep(1.1)
            await anna.say(lobby, "!skip")
            await asyncio.sleep(1.1)
            self.assertEqual(await ask("!queue"), "Now: Beta")
            await asyncio.sleep(1.1)
            await anna.say(lobby, "!stop")
            await asyncio.sleep(1.1)
            self.assertEqual(await ask("!queue"), "Nothing is playing.")
            self.assertFalse(music.player.playing)

    async def test_wrong_key_stops_the_bot(self):
        bot = Bot(f"127.0.0.1:{self.port}", key="osbot_" + "0" * 64, tls=False)
        with self.assertRaises(BotError) as refused:
            await asyncio.wait_for(bot.start(), 10)
        self.assertEqual(refused.exception.code, "authentication_failed")

    async def test_bots_trust_the_key_of_the_certificate(self):
        key = self.server_key()
        # The certificate the server made for itself, trusted by its key: from a link, too.
        bot = await self.started(Bot(f"openspeak://127.0.0.1:{self.port}#{key}", key=self.keys["Dice"]))
        self.assertTrue(bot.url.startswith("wss://"))
        self.assertEqual(bot.me.nickname, "Dice")
        # Another key, or none, and no authority signed it: no connection.
        other = Bot(f"127.0.0.1:{self.port}", key=self.keys["Greeter"], fingerprint="A" * 43)
        with self.assertRaises(BotError) as refused:
            await asyncio.wait_for(other.start(), 10)
        self.assertEqual(refused.exception.code, "certificate_changed")
        unknown = Bot(f"127.0.0.1:{self.port}", key=self.keys["Greeter"])
        with self.assertRaises(ssl.SSLError):
            await asyncio.wait_for(unknown._session(), 10)
        # Only this computer without encryption.
        with self.assertRaises(ValueError):
            Bot("voice.example.org:9870", key=self.keys["Greeter"], tls=False)


if __name__ == "__main__":
    unittest.main()

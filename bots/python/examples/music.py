"""Plays music in its channel, from a folder and, if allowed, from web streams such as radio.

    OPENSPEAK_ADDRESS=voice.example.org:9870 OPENSPEAK_BOT_KEY=osbot_… \\
    OPENSPEAK_MUSIC=/home/me/Music python music.py

    !play <part of a file name>   adds to the queue
    !queue   !skip   !pause   !resume   !stop   !volume 50

Needs ffmpeg, and the permissions to speak and write in its channel; OPENSPEAK_CHANNEL names
the channel to wait in. Only files in the music folder can be played, so that nobody can make
the bot read anything else. OPENSPEAK_MUSIC_LINKS=1 also allows !play https://…, such as radio.
Then everybody on the server can make this computer open addresses on the internet. Links to this
computer or into a private network are refused, but a website can still lead ffmpeg there. Better
name the hosts that may be played, also some in your own network:

    OPENSPEAK_MUSIC_HOSTS=radio.example.org,192.168.1.20

Play only what you are allowed to play to others.
"""

import asyncio
import logging
import os
from pathlib import Path

from websockets.exceptions import ConnectionClosed

from openspeak_bot import Bot, BotError, PlayerError, check_link

logging.basicConfig(level=logging.INFO)
log = logging.getLogger("music")
bot = Bot(os.environ["OPENSPEAK_ADDRESS"], key=os.environ["OPENSPEAK_BOT_KEY"],
          fingerprint=os.environ.get("OPENSPEAK_FINGERPRINT") or None,
          tls=os.environ.get("OPENSPEAK_TLS", "1") != "0")
FOLDER = Path(os.environ.get("OPENSPEAK_MUSIC", "music")).resolve()
SOUNDS = {".mp3", ".ogg", ".opus", ".flac", ".wav", ".m4a", ".aac", ".wma"}
MAX_QUEUE = 50
LINKS = os.environ.get("OPENSPEAK_MUSIC_LINKS") == "1"
# Without any, every host on the internet.
HOSTS = {h.strip() for h in os.environ.get("OPENSPEAK_MUSIC_HOSTS", "").split(",") if h.strip()} or None

queue: list[tuple[str, str]] = []  # (what to play, how to call it)
now_playing: str | None = None
queue_task: asyncio.Task | None = None


def find(wanted: str) -> Path | None:
    """The first sound file in the folder whose name contains `wanted`."""
    wanted = wanted.lower()
    for path in sorted(FOLDER.rglob("*")):
        if path.suffix.lower() in SOUNDS and wanted in path.stem.lower():
            # Links could point out of the folder.
            if path.resolve().is_relative_to(FOLDER):
                return path.resolve()
    return None


async def play_queue():
    global now_playing
    try:
        while queue:
            source, name = queue.pop(0)
            now_playing = name
            try:
                playing = bot.play(source)
                # Unlike `await playing`, this only ends with an error if the bot itself is ending.
                # When somebody skips, it goes on with the next one.
                await asyncio.wait({playing})
                if not playing.cancelled():
                    playing.result()
            except PlayerError as problem:
                # The reason names the folder on this computer, which is nobody's business.
                log.warning("cannot play %s: %s", name, problem)
                await tell(f"Cannot play {name}.")
            except Exception:
                log.exception("cannot play %s", name)
    finally:
        now_playing = None


async def tell(text: str):
    """Writes in the bot's channel, if it is connected just now."""
    try:
        if bot.me:
            await bot.send(bot.me.channel_id, text)
    except (BotError, ConnectionClosed) as problem:
        log.warning("cannot say %r: %s", text, problem)


def start_queue():
    global queue_task
    if queue_task is None or queue_task.done():
        queue_task = asyncio.create_task(play_queue())


@bot.on_ready
async def go_to_channel():
    wanted = os.environ.get("OPENSPEAK_CHANNEL")
    channel = bot.channel_named(wanted) if wanted else None
    if channel and bot.me and bot.me.channel_id != channel.id:
        await bot.join(channel.id)


@bot.command("play")
async def play(message, arguments):
    if not arguments:
        links = " or !play https://…" if LINKS else ""
        await message.reply(f"What? !play <part of a file name>{links}")
        return
    if len(queue) >= MAX_QUEUE:
        await message.reply("The queue is full.")
        return
    if "://" in arguments:
        if not LINKS:
            await message.reply("Links are turned off here, only files from the music folder.")
            return
        if not arguments.lower().startswith(("http://", "https://")):
            await message.reply("Only http and https links.")
            return
        try:
            await check_link(arguments, HOSTS)
        except PlayerError as problem:
            log.warning("refused the link %r of %s: %s", arguments, message.author_name, problem)
            await message.reply("This link cannot be played here.")
            return
        queue.append((arguments, arguments))
    else:
        path = await asyncio.to_thread(find, arguments)  # A large folder takes a while.
        if path is None:
            await message.reply(f"Nothing called {arguments!r} in the music folder.")
            return
        queue.append((str(path), path.stem))
    busy = queue_task is not None and not queue_task.done()
    await message.reply(f"Queued: {queue[-1][1]}" if busy else f"Playing: {queue[-1][1]}")
    start_queue()


@bot.command("queue")
async def show_queue(message, arguments):
    if not now_playing:
        await message.reply("Nothing is playing.")
        return
    lines = [f"Now: {now_playing}" + (" (paused)" if bot.player.paused else "")]
    lines += [f"{n}. {name}" for n, (_, name) in enumerate(queue[:10], start=1)]
    if len(queue) > 10:
        lines.append(f"… and {len(queue) - 10} more")
    await message.reply("\n".join(lines))


@bot.command("skip")
async def skip(message, arguments):
    bot.player.stop()  # The queue goes on with the next one.


@bot.command("pause")
async def pause(message, arguments):
    bot.player.pause()


@bot.command("resume")
async def resume(message, arguments):
    bot.player.resume()


@bot.command("stop")
async def stop(message, arguments):
    queue.clear()
    bot.player.stop()


@bot.command("volume")
async def volume(message, arguments):
    try:
        percent = int(arguments.strip().rstrip("%"))
    except ValueError:
        await message.reply(f"Volume {round(bot.player.volume * 100)}%. Change it with !volume 50")
        return
    bot.player.volume = percent / 100
    await message.reply(f"Volume {round(bot.player.volume * 100)}%")


if __name__ == "__main__":
    bot.run()

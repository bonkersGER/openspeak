# Bots

A bot is a program that is on the server like a person: it is in a channel, reads and writes
messages, and can move or kick people if it may. Others see it with a robot icon and "(bot)"
behind its name. Bots need a database.

Bots can play music and other sound in their channel, see [Sound](#sound).

## Creating a bot

On the "Bots" page of the web interface, choose "New bot", give it a name and, if it needs more
than everybody may do, groups. The page then shows the bot's **key** once. Or on the server:

```sh
openspeak-server account bot Helper --group Moderator   # prints the key
openspeak-server account bot-key Helper                 # a new key, the old one stops working
```

The key is the bot's password: keep it out of source code and repositories, for example in an
environment variable. The server stores only a fingerprint of it. If it leaks, make a new one;
the old one stops working at once, and a bot connected with it is disconnected. Disabling a bot
keeps it out until it is enabled again.

Give a bot only the permissions it needs. A bot that kicks people needs `kick`, one that writes
needs `write` in the channel. See [permissions.md](permissions.md). The library only sends sound, but
the server also lets a bot listen: whoever has the key can hear what is said in the bot's channel.

## In Python

The library in [bots/python](../bots/python) needs Python 3.10 or newer:

```sh
pip install ./bots/python
```

```python
import os
from openspeak_bot import Bot

bot = Bot("voice.example.org:9870", key=os.environ["OPENSPEAK_BOT_KEY"])

@bot.on_join
async def welcome(user):
    if user.channel_id == bot.me.channel_id:
        await bot.send(user.channel_id, f"Welcome, {user.nickname}!")

@bot.command("ping")
async def ping(message, arguments):
    await message.reply("pong")

bot.run()
```

- **Address**: `host:port`, or the server's link `openspeak://host:port#<key>`; the port is 9870 if
  it is missing. Servers encrypt
  with a certificate they made for themselves: give the key they show in their log and web
  interface as `fingerprint="<key>"`, or use the link. Servers with a certificate of an
  authority need none. Only on the same computer, `tls=False` goes without encryption.
- **Events**: `on_ready()` after every connection, `on_message(message)`, `on_join(user)`,
  `on_leave(user)` and `on_move(user, old_channel_id)`. Handlers are `async def`.
- **Commands**: `@bot.command("name")` answers messages like `!name arguments`, in the channel
  and privately. Commands from other bots are ignored, so that bots cannot answer each other
  forever. Another prefix: `Bot(..., prefix="?")`.
- **Who may give a command**: everybody who can write to the bot, unless `allowed` names some
  people, see [below](#who-may-give-a-command).
- **Messages**: `message.text`, `message.author` (a `User`, or None for a bot that wrote through
  HTTP), `message.author_name`, `message.channel_id`, `message.private`, and `message.reply()`.
- **What the bot knows**: `bot.users` and `bot.channels`, kept up to date, `bot.me`,
  `bot.channel_named()`, `bot.user_named()` and `bot.users_in()`.
- **What it can do**: `send()`, `send_private()`, `join()`, `move()` and `kick()`. The library
  paces messages so that the server does not refuse them.
- **Channels with a password**: `bot.join(channel_id, "the password")`. `channel.password` tells
  whether one leads in. Better, give the bot a group that may join, as it then needs none.
- **Connection**: when it is lost, the bot connects again by itself, waiting longer each time up
  to a minute. It stops with `BotError` if its key is refused, or if it is kicked or banned.

Complete bots are in [bots/python/examples](../bots/python/examples): one that greets people
in its channel, one that rolls dice (`!roll 2d6`), and a music bot, see below.

### Who may give a command

A bot acts with its own permissions, whoever asks it to. If it may do more than the people on the
server, say who may tell it to:

```python
@bot.command("kick", allowed=["7F3A-91C2-4B5D-0E11", 1])
async def kick(message, arguments):
    user = bot.user_named(arguments)
    if user:
        await bot.kick(user.session_id)
```

`allowed` holds fingerprints of profiles, as the web interface shows them under "Accounts", and
account ids, as `GET /accounts` in the [API](api.md) and `message.author.account_id` tell them.
Commands from others are ignored, and the log of the bot says so. Accounts with a password have no
fingerprint, only an id. An id stays the same when the account is handed over to a new profile, the
fingerprint does not.

Other handlers can look at `message.author.fingerprint`, `message.author.account_id` and
`message.author.admin` themselves. Do not go by the nickname: names of profiles without a group are
not protected, so somebody else can come with the same one.

## Sound

A bot plays files and web streams, such as web radio, in its channel. It needs
[ffmpeg](https://ffmpeg.org) on its computer, and the permission `speak` in the channel:

```python
@bot.command("radio")
async def radio(message, arguments):
    bot.play("https://example.org/stream.mp3")  # starts it and goes on

await bot.play("jingle.ogg")  # elsewhere: waits until it has ended
```

- `bot.play()` stops whatever plays and starts the new source. Links must be http or https,
  anything else is a file. ffmpeg would read many more kinds of addresses, some of which read
  other files, so the library refuses them.
- Links that come from other people should go through `await check_link(link)` first. It raises
  `PlayerError` for those that lead to the bot's own computer or into a private network. With
  `check_link(link, hosts)` only the hosts in the list are allowed, wherever they are.
- What a `PlayerError` says is for the log of the bot, not for the chat: it names the full path of
  a file and what ffmpeg found.
- `bot.player` pauses (`pause()`, `resume()`), stops (`stop()`) and sets the `volume` (1 is
  unchanged, 0 silent, 2 the most). `playing`, `paused` and `position` tell what it does.
- Music is sent in stereo at 128 kbit/s, to everybody in the channel. Everybody can still set
  their own volume for the bot in the client, as for people.
- Only play what you are allowed to play to others. The library comes with no way to play from
  YouTube, Spotify or similar services: their terms forbid it.

[examples/music.py](../bots/python/examples/music.py) is a music bot with a queue: `!play` with
part of a file name from its music folder, `!queue`, `!skip`, `!pause`, `!resume`,
`!stop` and `!volume 50`. It only plays files from its folder, so that nobody can make it read
anything else. `OPENSPEAK_MUSIC_LINKS=1` also allows links, such as radio. Everybody on the server can
then make the bot's computer open addresses on the internet, as commands work in private messages,
too.

- Links to the bot's own computer or into a private network are refused. `check_link` only looks at
  the link itself, though: ffmpeg asks for the address of the name once more, and follows redirects
  and playlists wherever they lead. Devices with a public address, as is usual with IPv6, look like
  any other on the internet.
- `OPENSPEAK_MUSIC_HOSTS=radio.example.org,192.168.1.20` therefore names the hosts that may be
  played, and no others. A radio in the own network needs it.
- If people you do not know can write to the bot and you want to allow any link, run it where it
  does not reach your network, such as in a container or behind a firewall rule.

## In other languages

Bots use the same WebSocket protocol as the voice clients; [protocol.md](protocol.md) describes
it. Send `hello` with `bot_key`, and leave out `media_offer`: bots need no media connection, they
send sound as Opus packets in binary messages.

## Messages from scripts

A script that only wants to write something, such as a build server, does not have to stay
connected:

```sh
curl -H 'Authorization: Bot osbot_…' -H 'Content-Type: application/json' \
    -d '{"channel_id": 1, "text": "Deployed"}' https://voice.example.org:9870/api/v1/messages
```

The message appears under the bot's name. See [api.md](api.md#messages-from-scripts),
also for how `curl` trusts a server with a certificate of its own.

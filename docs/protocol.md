# Protocol, version 2

Signaling uses a WebSocket at `/ws`, always over TLS except on the server's own computer. Every
message is a JSON text frame:

```json
{"v": 2, "type": "join", "data": {"channel_id": 2}}
```

`v` is increased with every incompatible change, and a server refuses other versions. Clients
must ignore message types they do not know. Messages to the server are limited to 64 KiB; those
from it can be longer, such as `welcome` with many channels and people.

## Connecting

Servers encrypt with a certificate they made for themselves, unless they were given one of an
authority. Clients trust a server by the SHA-256 of the public key in its certificate (the
DER-encoded SubjectPublicKeyInfo, in Base64 for URLs without padding, 43 characters), which the
server logs and shows in its web interface and in links: `openspeak://host:port#<key>`. Without
such a key, clients ask the user once; afterwards they refuse another key, a certificate of
the server's own where an authority had signed one before, and one of an authority with another key
than the one they trusted, unless the user confirms it.

The challenge below names the server by an id. As the server it comes from could have got it from
another one, to log in there with the answer, clients remember at which addresses and with which
keys they met an id. They do not answer for a known id from another address with another key, unless
the user confirms that it is the same server. They answer only the first challenge of a connection,
and take no `welcome` before it.

Clients before 0.1.6 that connect without TLS from another computer get only `error` with
`unsupported_version` and `client` set to `0.1.6`, and the connection closes.

A server on which joining in the browser is turned off answers requests with an `Origin` header, which every
browser sends, with status 403. Other clients should leave that header out.

1. The server sends `challenge` with `nonce` and `server_id`, and `bound` if clients should say which
   server they see, see [Profiles](#profiles).
2. The client sends `hello` within 10 seconds. Anything else first is an error.
3. The server answers `welcome`, or `error` and closes the connection.
4. The client sends `media_offer`, the server answers `media_answer`.

The server sends WebSocket pings every 15 seconds and drops clients that are silent for 40.
Losing the media connection ends the session as well.

## Finding servers

Clients can ask the local network for servers. This does not use the WebSocket and has no version; both sides
ignore fields they do not know. A client sends a JSON object as a UDP datagram to port 9870 of the broadcast
address of each of its networks:

```json
{"openspeak": "find", "id": "5f0c…", "reply_to": "192.168.1.20:50123", "padding": "xxx…"}
```

`id` is random, at most 64 letters and digits. `reply_to` is the address and port the client sends from: Docker
hides them from a server in a container, and loses what that answers to a broadcast. `padding` makes the
datagram at least 512 bytes long: servers ignore shorter ones, and never answer with more than they got, so
that nobody can use them to flood somebody else. Every server sends its answer to where the question came from,
or to `reply_to` if that names another address, and only to private ones:

```json
{"openspeak": "here", "id": "5f0c…", "name": "LAN party", "port": 9870, "key": "…", "people": 3}
```

The address of the server is where the answer comes from, together with `port`. `key` is the key of its
certificate as in links, and `people` tells how many are connected, without bots. Anybody in the network can
answer whatever they like. So clients must not trust `key`, but ask the user as for an address typed in; ours
only uses it to show a server on the same computer once. Servers that do not use a certificate of their own
do not answer: clients could not check the certificate of an authority by the address.

## Client to server

| Type | Data | Meaning |
|---|---|---|
| `hello` | `nickname`, `password`, and `identity` or `account_password` or `bot_key`; `h264` if the client can show screens in H.264 | Log in with a profile, an account or as a bot, see [Profiles](#profiles) and [Bots](#bots) |
| `join` | `channel_id`, optional `password` | Switch channel, see [Channels with a password](#channels-with-a-password) |
| `set_state` | `muted`, `deafened`, `away` (optional) | Deafened implies not speaking. See [Away](#away) |
| `media_offer` | `sdp`, optional `screen_sound_slots` | Once per connection. `screen_sound_slots` tells how many of the audio sections it receives in are for the sound of screens, see [Media](#media) |
| `ping` | `id` | Answered at once with `pong`. Only for servers that say `ping` in `welcome` |
| `set_whisper` | `id`, `session_ids`, `channel_ids` | Who hears packets marked with `id`, see [Whispering](#whispering) |
| `set_sharing` | `sharing` | Offer the own screen to the channel, see [Screens](#screens) |
| `set_camera` | `camera` | Turn the own webcam on or off, see [Webcams](#webcams) |
| `watch` | `session_ids` (at most `max_watched` screens and `max_views` in all; webcams with the highest bit set), or from older clients `session_id` (null for nobody); `sound` (whether to hear them too) | Whose screens to receive |
| `offer_file` | `channel_id` or `session_id`, `name`, `size`, `token`, optional `folder` | See [Files](#files) |
| `accept_file` | `offer_id` | Asks the server to connect to the sender |
| `cancel_file` | `offer_id` | Takes back an own offer |
| `file_signal` | `offer_id`, `session_id`, `signal` | For the other side of an accepted offer |
| `send_channel_message` | `channel_id`, `text` | Only to the channel one is in |
| `send_private_message` | `session_id`, `text` | |
| `create_channel` | `name`, `temporary`, `parent_id` (optional), `password` (optional, only for temporary channels) | The creator of a temporary channel joins it. For the password see [Channels with a password](#channels-with-a-password) |
| `delete_channel` | `channel_id` | Includes its subchannels |
| `move_user` | `session_id`, `channel_id` | |
| `kick` | `session_id`, `reason` (optional) | |
| `ban` | `session_id`, `reason`, `minutes` (both optional) | Forever without `minutes`, otherwise at least 1 |
| `mute_user` | `session_id`, `muted` | Keeps somebody from being heard, also after they connect again, or lets them be heard again |
| `get_channel_icons` | `icons`: [`icon` of a Channel or badge] | Each is answered with `channel_icon`, once per connection; unknown ones are not |

`password` is the server password, if the server has one. `account_password` logs in to the
account called `nickname` and makes the server password unnecessary. See
[permissions.md](permissions.md) for who may do what.

### Profiles

People are recognized by a profile, not by a password. The client keeps a secret of 32 random
bytes and derives a separate Ed25519 key for every server from it:
`seed = HMAC-SHA256(secret, "openspeak identity v1\n" + server_id)`. Servers therefore cannot
tell that two keys belong to the same person.

`identity` holds the Base64 of the 32-byte `public_key` and of the `signature` of
`"openspeak login v1\n" + nonce + "\n" + server_id` with that key.

A server that somebody visits could pass on the challenge of another one and log in there with the
answer. So if the `challenge` has `bound`, and the connection is encrypted, `identity` also holds
`server`: `key`, the fingerprint of the key in the certificate that the client sees, as in links, and
`host`, the name it connected to in lower case, without the port. `host` is only set if an authority
signed the certificate for that name, and empty otherwise. The signature is then of
`"openspeak login v2\n" + nonce + "\n" + server_id + "\n" + key + "\n" + host`. The server compares
`key` with its own certificate, or `host` with the names given with `--public-host`, and refuses
anything else with `wrong_server`. Behind a proxy without `--public-host` it cannot compare, and does not
send `bound`.

Clients before 0.1.31 do not send `server` and are let in, unless the server runs with
`--refuse-old-logins`, or the profile has sent it before: then the login may come from somebody in
between who left out `bound`. The answer is `unsupported_version`, with `client` set to `0.1.31`.

The server stores only the
public key. A profile it does not know yet gets an account with the profile's nickname, which
admins can then put into groups; until then it has the rights that everybody has. The
fingerprint shown to people and admins is the first 8 bytes of SHA-256 of the public key, as
hexadecimal in groups of four, like `7F3A-91C2-4B5D-0E11`.

Without a database, any valid profile is let in, and nothing is stored.

Nicknames have 1 to 32 characters, without control or invisible formatting characters. They are
unique regardless of case and of how their characters are put together (Unicode NFKC). Other
spaces become ordinary ones, so the nickname in `welcome` may differ from the one in `hello`.

## Server to client

| Type | Data |
|---|---|
| `welcome` | `session_id`, `server_name`, `channels` [Channel], `users` [User], `max_screen_kbps` (the receiver's own limit for its screen; 0 if screens cannot be shared), `files` (whether files can be sent), `max_watched` (how many screens one may watch at once), `screen_sound` (whether screens can be heard), `max_views` (how many screens and webcams one may watch at once; 0 without webcams), `screen_sound_slots` (how many audio sections the client may offer for the sound of screens), `ping` (whether the server answers `ping`), `temporary_passwords` (whether `create_channel` takes a `password`) |
| `pong` | `id`: that of the ping |
| `media_answer` | `sdp` |
| `user_joined` | `user`: User |
| `user_left` | `session_id` |
| `user_moved` | `session_id`, `channel_id` |
| `user_state` | `session_id`, `muted`, `deafened`, `away` |
| `user_silenced` | `session_id`, `silenced`: muted by a moderator |
| `user_badges` | `session_id`, `admin`, `badges`: as in User, after either has changed |
| `user_sharing` | `session_id`, `sharing` |
| `user_camera` | `session_id`, `camera` |
| `server_renamed` | `name`: what the server is called from now on, after an administrator renamed it |
| `screen_limit` | `max_screen_kbps`: the new limit for the receiver's own shared screen, never 0; it may differ between people. Whether screens can be shared at all stays as `welcome` said |
| `watchers` | `session_ids`: who is watching the screen of the receiver, after every change; `h264`: whether all of them can show H.264 (true while nobody watches); `camera_ids`: who is watching the webcam of the receiver |
| `file_offered` | `offer_id`, `from`, `channel_id` or `to`, `name`, `size`, `folder`; `token` only for the sender |
| `file_cancelled` | `offer_id`: it can no longer be accepted |
| `file_peer` | `offer_id`, `session_id` of the other side, `sending`, `ice` [{`address`, `username`, `credential`}] |
| `file_signal` | `offer_id`, `from`, `signal` |
| `channel_message` | `from`: session id, `channel_id`, `text`, `bot_name` (see [Bots](#bots)), `announcement`: true if it went to everybody, wherever they are; `from` is 0 then and `bot_name` the name of the server |
| `private_message` | `from`, `to`: session ids, `text`, `bot_name` |
| `channel_created`, `channel_changed` | `channel`: Channel |
| `channel_removed` | `channel_id` |
| `channel_icon` | `icon`, `png`: 64 x 64 pixels, in Base64 |
| `permissions` | `server` [name], `channels` [{`channel_id`, `permissions` [name]}] |
| `error` | `code`, `message` |

Channel: `id`, `name`, `temporary`, `parent_id` (the channel it is in, null on the top level; that
one may come later in the list or disappear first), `afk` (where people who are away are moved
to; true for at most one), `icon` (SHA-256 of its picture in hexadecimal; missing without one),
`password` (true if a password leads into it, see [below](#channels-with-a-password); otherwise missing).
Before a channel is removed, everybody in it is moved.

`permissions` says what the receiver may do. It follows `welcome` and is repeated after changes.
`channels` lists only those where the permissions are not the ones in `server`. Clients use it to
show what is possible; the server checks every request anyway.

User: `session_id`, `nickname`, `account_id` (null without a database), `fingerprint` (of a profile, else null), `channel_id`, `muted`, `deafened`, `sharing`, `camera`, `away`, `bot`, `silenced` (muted by a moderator), `admin` (has `manage_permissions` server-wide), `badges` [{`name`, `icon`, `admin`}] (their groups that have a picture, which `icon` names as for channels; `admin` if the group allows `manage_permissions`; missing without any). Clients mark administrators with a symbol of their own unless one of the badges has `admin`. The `users` in `welcome`
include the receiver. Changes are sent to everyone, including whoever caused them.

Error codes: `unsupported_version`, `bad_message`, `not_authenticated`, `authentication_failed`,
`invalid_nickname`, `nickname_in_use`, `server_full`, `unknown_channel`, `media_failed`,
`account_required` (the nickname belongs to an account, a bot, a profile with groups or the server),
`profile_required` (`hello` without `identity`, `account_password` or `bot_key`), `too_many_attempts`, `wrong_server` (the profile signed that it sees another server), `too_many_messages` (this text was not delivered), `flooding` (far too much of anything; the server closes the connection), `too_many_channel_changes` (`join` came too often;
the user stays where they are), `channel_password` (only after `join`: the channel needs a password,
and there was none or a wrong one), `kicked`, `banned`,
`permission_denied`, `invalid_request`, `name_taken`, `not_found`, `unavailable` (no database).
After `kicked` and `banned` the server closes the connection, and clients must not reconnect on
their own. Their `message` is the reason given by the moderator and may be empty.

`server_full` also comes when only the last quarter of the places is free, which is for addresses with
fewer than 5 connections, bots, and accounts with a password.

Whoever logs in while still connected, with the same account (without a database: the same profile)
and the same nickname, replaces the older connection: the server may not have noticed yet that the line
broke. With another nickname, both stay, up to 5 times unless the server is set otherwise. One more
gets `server_full`.
The older one gets `kicked`, so that two computers with one profile do not replace each other for
ever. Bots are refused with `nickname_in_use` instead, as they connect again by themselves.

With `unsupported_version` and `profile_required`, `error` also carries `client`: the oldest
OpenSpeak client that speaks this server's protocol, like `"0.1.1"`. A client reads it even when
`v` is not its own, so it can say "this server needs OpenSpeak 0.1.1 or newer" and offer an update,
or, if it is newer than that, that the server is the old one.

## Channels with a password

A channel with `password` lets in those who may join it anyway, such as members of its groups, and
everybody else with its password. The password may belong to the channel around it: a channel that is
not restricted itself is opened together with that.

Clients ask for the password if `password` is true and `join` is missing in the `permissions` for the
channel, and send it with `join`. If it is right, `permissions` follow, now with `join` and, for those
who may move people, `move_users`; then comes the `user_moved`. From then on the connection needs
the password no more, neither for this channel nor for those it opens, until it changes. Whoever is
inside then stays, and needs the new one the next time. After connecting again, a client has to send
the password again.

A temporary channel can have a password of its own: 4 to 128 characters, no spaces around them, sent
with `create_channel`. It cannot be changed and is gone with the channel. Whoever creates the channel
has entered it already, and administrators need none. All others need it in addition to being allowed
to join the channel around it. If that has a password they have not entered yet, that one comes first:
as long as `join` is missing for the channel around it, `join` takes the password of that one, and
then answers `channel_password` once more, now for the channel's own. Send `password` only if
`welcome` has `temporary_passwords`: other servers ignore it and let everybody in.

Whoever may not join even with the password, because of a rule that denies it, gets
`permission_denied`. After 10 wrong passwords within a minute, an address gets `too_many_attempts`
until the minute is over; trying without one does not count.

## Text messages

Senders receive their own messages as well, which confirms the delivery. The text is plain: clients
must not interpret it as HTML or anything else. It has 1 to 2000 characters and may contain line
breaks; the server removes other control characters and those that change the writing direction.

`channel_id` protects against surprises: whoever is moved while writing gets `unknown_channel`,
instead of telling it to the wrong people.

Unless the server is set otherwise, ten messages may follow each other directly, then one per second.
Whatever is above that is not delivered and answered with `too_many_messages`. The server neither stores messages nor logs them.

## Bots

A bot logs in with `bot_key` instead of a password: the key an administrator got when creating
it. The nickname is ignored, the bot gets the name of its account. Bots are marked with
`"bot": true` in User, and have the permissions of their groups like everybody else. They are
never away, and cannot share screens or send and receive files. Bots need a database.

A bot that is not connected can still write through the HTTP API (see [api.md](api.md)). Its
message has `from` 0 and the bot's name in `bot_name`; otherwise `bot_name` is missing.
[bots.md](bots.md) explains how to write a bot.

### Sound from bots

Bots need no media connection, and the Python library opens none. The server does not refuse one,
though: a bot with a media connection hears its channel like everybody else there.

Bots send their sound over the WebSocket instead: every binary
message is one Opus packet (48 kHz, mono or stereo, up to 120 ms, usually 20 ms). The server
passes it on like voice, to everybody in the bot's channel who hears, and only with `speak`
there. It plays packets at the pace of their length, so a bot may send ahead by up to a second;
more is dropped. Clients play stereo packets in stereo. Binary messages from others are answered
with `bad_message`.

## Whispering

Clients choose beforehand who hears them with `set_whisper`: single people, and everyone who is in
one of the channels at the time of speaking; at most 64 entries. A packet is whispered if it has a
CSRC, which must be the `id` of the last `set_whisper`. Such packets only go to those chosen;
packets with another `id` are dropped. They never go to the channel of the speaker instead.

The mark is in the packets because a message over the WebSocket can arrive later than the voice.
Clients should therefore use a new `id` whenever they choose other people.

`set_whisper` replaces the previous choice, also when it is refused, and is not confirmed. With
empty lists it only ends the previous one. Somebody who is not connected any more is ignored.

## Speaking with priority

A packet with the CSRC `4294967295` (`0xffffffff`) in place of a whisper id is spoken with
priority. It goes to the channel like any other. If the speaker has `priority_speaker` there, the
server gives it a slot even when all are busy, taking the one of somebody without priority that
has been silent longest, and marks it with a second CSRC of 3. While clients hear such packets,
they turn down everything else by 18 dB, except whispers and others with priority. Without the
permission it is heard as usual. `set_whisper` refuses this id. Clients send the mark only where
they have the permission: older servers take it for an unknown whisper and drop the packet.

## Screens

Whoever has `share_screen` in their channel offers their screen with `set_sharing`, and everybody sees
that in `user_sharing`. Nothing is sent to anybody yet: those who want to see it ask with `watch`,
which only works for somebody in the same channel who is sharing. A client may watch up to
`max_watched` screens at once, as `welcome` tells; servers without it allow one. Those in the list that
cannot be watched are left out, and the request is refused. The sharer learns in `watchers` who
is watching, and should send video only while that is not empty. While `h264` in `watchers` is true
it may send H.264 instead of VP9, for example from the graphics card; otherwise it must send VP9.

Sharing ends when the sharer changes the channel, is moved, or loses the permission. Watching ends
when the sharing does, or when the watcher goes elsewhere. The server announces the end of sharing but does
not confirm the end of watching, as it follows from `user_sharing`, `user_moved` and `user_left`.

## Webcams

Whoever has `webcam` in their channel turns their camera on and off with `set_camera`; everybody
sees it in `user_camera` and in `camera` of the user. Bots cannot. A webcam is watched like a screen:
its id in `watch` is the session id with the highest bit set (`0x80000000`), and its packets carry
that id as CSRC. Screens and webcams together may not be more than `max_views` (from `welcome`),
screens alone not more than `max_watched`. Clients that support webcams offer a second video send
section for the camera after the one for the screen, and `max_views` receive sections. The camera
owner learns in `camera_ids` of `watchers` who watches the camera. A camera is limited to the
screen limit of its owner, at most 2.5 Mbit/s. It is turned off when its owner changes the channel,
is moved, or loses the permission.

## Away

Only the client knows whether somebody uses the computer. It sends `away` with `set_state` when
nobody has used keyboard or mouse for a while, or when the user says so, and false again when they
are back; a missing `away` counts as false. Everybody sees it in `user_state`.

Whoever becomes away is moved to the channel marked `afk`, if there is one, and back to the previous
channel when they return. They stay where they are if they changed the channel in between, or if the
previous channel is gone or they may not join it any more. Nobody is moved while sharing the screen,
or out of the AFK channel if they were there already.

## Files

Files go directly from one client to another, over a WebRTC data channel that is encrypted between
the two (DTLS). The server only introduces the two sides and never stores anything.

1. The sender announces the file with `offer_file`: to its own channel with `channel_id`, or to one
   person with `session_id`. It needs `send_files` in the channel, or server-wide for a person.
   Everybody it goes to gets `file_offered`, and so does the sender, with the `token` it chose so
   that it knows which of its files the `offer_id` stands for. With `folder` true it is a folder,
   and `size` is everything in it together. Empty files are refused. Names lose
   invisible characters and leading dots, `/` and `\` become `_`, and 1 to 255 characters must
   remain. Offers end with `cancel_file`, when the sender leaves, and after the 64th newer one;
   those it went to then get `file_cancelled`.
2. A recipient who wants the file sends `accept_file`. Both sides get `file_peer`, the sender with
   `sending` true. `ice` lists the STUN and TURN service of the server, with credentials that are
   valid for 6 hours. The same person can accept the same file 5 times in 20 seconds.
3. The receiver waits for the data channel that the sender opens. The two exchange the session
   description (`{"type", "sdp"}`) and candidates (`{"candidate", "mid"}`) in `file_signal`, which
   the server passes on without looking inside: `signal` is a string, which contains the JSON. It refuses signals of more than 16 KiB or 32 values.
4. On a data channel with the protocol `openspeak-file/2`, the sender first sends the text
   `manifest {"files": [{"path", "size"}]}`. A lone file has one entry with an empty `path`; the
   files of a folder each have a `path` inside it, with `/` between folders. A list that is too long
   for one message comes in pieces: all but the last as `manifest-part <text>`, the last after
   `manifest `, together one JSON text of at most 64 MiB, 100,000 files and 8 levels. The sizes add up to `size`. Then come the files one after the other in binary messages, and at the end the text
   `sha256 <hex>` over all of them. The receiver answers `done` if it is the same, and `damaged`
   otherwise. A side that gives up sends `failed <reason>` and closes the channel.

   On a channel without that protocol, from older clients, the bare file comes in binary messages,
   and the receiver answers `done` once `size` bytes have arrived.
5. A sender that already sends as many files as it is set to may answer in `file_signal` with
   `{"waiting": true}` and open the channel later. The receiver then shows the file as waiting.
   Whoever cancels before the two are connected says so with `{"cancelled": true}`.

The two clients try to reach each other directly first, which works in the same network and through
most routers. If that fails, the data goes through the TURN relay of the server, still encrypted, so
that the relay cannot read it. The two learn each other's keys through the server, though, as with every
connection that a server arranges: like for voice, that protects against others on the way, not
against whoever runs the server. A connection to the relay can only reach other relay addresses of
the server, so both clients need one; nothing is sent on to the internet or its own network.
Relays end about ten minutes after their owner has left the server, unless they are back by then.

Accepting again starts a new attempt. Every recipient of a channel offer gets a connection of its
own, so the sender uploads the file once for each of them.

## Media

The client offers one `sendonly` audio section for the microphone and up to 32 `recvonly` ones
(slots). The server is ICE-lite with a single UDP address and bundles everything on it.

- Opus with payload type **111**, 48 kHz, 10 or 20 ms per packet
- At most 120 packets per second and 1275 bytes of payload; more is discarded
- The first CSRC of packets to clients is the `session_id` of the speaker. When it changes, the
  slot has been given to somebody else and decoder state must be reset
- A second CSRC of 1 means that the packet was whispered, one of 2 that it is the sound of the
  screen the first CSRC shares, see below, and one of 3 that it is spoken with priority
- The marker bit starts a talkspurt
- Clients announce their SSRC in the offer, the server those of all slots in the answer

For screens, the client adds one `sendonly` video section for its own and one `recvonly` section for
each screen it can watch at once, up to `max_watched`, if `max_screen_kbps` is not 0. Clients with
webcams add a second `sendonly` section for the camera and `max_views` `recvonly` sections instead. Each watched
screen goes to a section of its own and stays there while it is watched; the first CSRC tells whose it
is:

- VP9 profile 0 with payload type **98**, repairs (RFC 4588) with **99**, payload descriptor of
  RFC 9628 without layers, picture ids or flexible mode
- Or H.264 with payload type **102**, repairs with **103**, High profile up to level 5.1
  (`profile-level-id=640033`), packetization mode 1 (RFC 6184: single NAL units and FU-A). A keyframe
  begins with its sequence parameter set in a packet of its own, followed by the picture parameter
  set and the IDR picture; the marker bit ends each frame
- At most 1300 bytes of payload per packet, and no more than `max_screen_kbps` on average. The server
  tolerates half as much again for repairs and large frames, and discards what is above that
- The first CSRC of packets to clients is the `session_id` of the sharer. Each begins with a keyframe
- Lost packets are requested with NACK and keyframes with PLI. The server asks the sharer for at most
  one keyframe per second, on behalf of everybody who needs one

The sound of a shared screen needs a server whose `welcome` says `screen_sound`. The client then
offers a second `sendonly` audio section after the microphone, Opus in stereo, for music. The server
passes it on only while its sender shares the screen and is not silenced, to those who watch that
screen and asked for its sound with `sound` in `watch`. It is marked with a second CSRC of 2 and counts
toward `max_screen_kbps`. So that it takes no place of a voice, a client can offer up to
`screen_sound_slots` of `welcome` further `recvonly` audio sections for it, before those for voices,
and say how many in `media_offer`. Otherwise it arrives in the slots like voice.

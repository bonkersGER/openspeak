# Architecture

## Overview

```
 client (C++)                                  server (Rust, one process)
 ┌──────────────────────────┐                  ┌──────────────────────────────┐
 │ Qt 6 app / cli           │                  │ control plane (server crate) │
 │ Session ── signaling ────┼── WebSocket ─────┼─ session ── hub              │
 │    │                     │                  │               │ routes       │
 │ AudioEngine ── Opus/RTP ─┼── SRTP over UDP ─┼─ media plane (media crate)   │
 │    │                     │                  └──────────────────────────────┘
 │ AudioDevices             │
 └──────────────────────────┘
```

Control and media plane are separate modules in **one process**. The components of the
original concept (channel manager, permission engine, ...) become crates or modules, not
network services: a server for a group of friends should be one binary, and voice should not
take extra hops.

## Control plane

`hub` owns the list of users and channels. Each change is applied, sent to all clients and
passed to the media plane under one lock, so everyone sees the same order of events. Clients
that stop reading are disconnected instead of slowing down the rest.

**Database.** An SQLite file, or nothing with `--no-database`. PostgreSQL is put aside for now:
its code stays behind the Cargo feature `postgres`, off by default. The same queries serve both
(`store/queries.rs`, included once for each); the few that differ, such as times, are constants
next to them. `store` is the only module that writes to the database, and
every change goes through one function: it takes a lock, checks whether the change is allowed, makes it,
writes the audit log and commits. The result is loaded into memory as a whole (`access`), where
all questions about permissions are answered. This works because such data is small and changes
are rare, and it has two advantages: voice never waits for the database, and while the database is
down, conversations go on. Logins and changes fail then.

Other processes, such as `openspeak-server account`, change the same file. The running server
asks it twice a second whether somebody else wrote to it (`PRAGMA data_version`) and then loads
the changes, also a new key for its certificate. With PostgreSQL, they are announced with `NOTIFY` instead. Two servers must not share a database: each would have its own
users and temporary channels.

Passwords are hashed with Argon2id, at most two at a time so that logins cannot take the
processor away from voice. After 10 failed logins within a minute an address has to wait. This
counts separately for the server password, accounts in the voice client, the web interface and the
keys of bots. Wrong passwords also count per account, see [permissions.md](permissions.md#protection-against-taking-over).

The specification planned a separate login over HTTPS. The voice client logs in over its
WebSocket instead, which uses the same TLS connection and saves a step; the HTTP API has its own
login.

## Web interface

`web` is a React application that uses the HTTP API and nothing else, so it cannot do more than
its user. The server build embeds the finished files (`build.rs`), which keeps the server a
single program; Node.js is needed for building only. A content security policy allows no scripts
but these files, and no other site can embed the page. The login is kept in the browser tab and
is gone when it closes.

Whether something is allowed, and which rule decides, is always computed by the server. The page
does not repeat that logic.

## Web client

The same project has a second page, `web/src/talk`, for joining in the browser. The server embeds it as well
and serves it under `/talk/`. It shares no code of the administration but the styles and the language, and is
an ordinary client of the [protocol](protocol.md): the server does not treat it differently, except that it
can be turned off. The browser keeps a key of its own as the profile, so the server recognizes who comes back.

The microphone goes through an AudioWorklet that measures how loud it is, and a worker that drops the encoded
packets while nobody speaks (`RTCRtpScriptTransform`). The sound runs 25 ms behind the measurement, so that the
start of a word is not missing. Turning the track or its encoding off instead would either send silence, which
counts as speaking, or cut off that start.

## Media plane

One task reads the single UDP socket and hands the packets to *shards*, one per processor core, which
own the WebRTC sessions (using [str0m](https://github.com/algesten/str0m), which does no I/O of its
own). The shard of a sender decides who may hear a packet, once, and every shard sends it to its own
listeners. The control plane
sets a `Route` per session: its channel, whether it may speak and whether it may hear. Without
a route nothing is forwarded, so mistakes fail towards silence.

**Slots.** Clients negotiate one sending stream and a fixed number of receiving streams
("slots", 12 by default). The server gives a slot to whoever is talking and takes it back after
they stop. Nobody joining, leaving or switching channels causes a renegotiation, and bandwidth
depends on the number of *simultaneous speakers*, not of users. If all slots are busy, further
speakers are not delivered to that listener (`openspeak_voice_packets_no_slot_total`).

**Who is speaking** is sent in the packet itself, as the RTP CSRC. A message over the WebSocket
could arrive after the audio and play it at another person's volume.

**Whispering** uses the same idea in the other direction: every packet says whether it is for the
channel or for those the speaker has chosen, and the server knows them before the key is pressed.
Nothing depends on a message arriving before the voice. The client ends what is running with
silence before others hear it, and stays silent for 200 ms after whispering, because the last word
may still be on its way from the microphone.

Sequence numbers are rewritten so that a slot looks like one continuous stream. Real packet
loss stays visible as a gap; packets withheld by the server do not.

**Screens** are H.264 or VP9 and forwarded like voice: never decoded, only to those who asked for them, and only
within the channel. Every client has streams for its own screen and webcam, and one for each it can watch
at once, so starting, stopping and changing needs no renegotiation either. A new watcher gets nothing until
the next keyframe, which the server requests. Every watcher receives the same quality, and the server
sends it once per watcher: with the default limit of 12 Mbit/s, ten watchers need up to 120 Mbit/s.

## Audio path in the client

1. The sound card delivers 10 ms blocks into a lock-free queue.
2. The encoder thread removes echo and noise and evens out the volume (`VoiceProcessor`),
   applies the voice gate, encodes with Opus and sends.
3. Incoming packets go to the jitter buffer of their slot.
4. The sound card asks for 10 ms; the engine decodes, mixes and limits. The result is also
   given to the echo canceller as the sound to remove from the microphone.

**Jitter buffer.** Delays are measured against the fastest packet seen recently. The buffer
aims to play each packet with the delay of the slowest recent one, plus 5 ms, plus one frame if
packets get lost, because the repair data for a packet is in its successor. If playback lags
behind that, frames are shortened by whole periods of the voice (`time_stretch`), which keeps
the pitch; only a large backlog is dropped.

`tests/network_test.cpp` plays 30 seconds of a speech-like signal through a simulated network.
Added delay is compared to a perfect connection:

| Network | Missing audio | Added delay |
|---|---|---|
| 5 % loss | 0 % | 30 ms |
| 20 % loss | 0 % | 40 ms |
| 40 ms jitter, reordering | 0 % | 40 ms |
| One stall of 400 ms | only the stall | back to 30 ms |

"Missing" means silence. Extrapolated sound counts as present, so this says nothing about how
good it sounds; that needs listening tests with real voices.

**Voice processing** uses webrtc-audio-processing. With synthetic signals it reduces echo by
about 49 dB and constant noise by 17 dB while changing the voice by less than 1 dB. It is
built by an overlay port in `client/vcpkg-overlay`, as vcpkg does not have it.

## Screens in the client

`ScreenEngine` turns pictures into packets and back. It knows neither Qt nor where the pictures come
from, and encodes nothing while nobody is watching. Pictures are shrunk to what the
sharer has chosen, 1080p, 1440p or up to 4K, and sent at 15, 30 or 60 per second. A picture that does not change is repeated five times per second, which sharpens it and
makes lost packets visible. Packets of a large frame are spread over time, because voice shares the line.

Lost packets are requested again on both legs, and the sharer sends them twice, as the server only
remembers about the last 100 packets. If more than 10 % get lost between sharer and server, counting
those that only arrived when sent again, the bitrate is reduced, and slowly raised again later. In simulated networks this is good with 2 % loss per
leg, usable with 5 % and poor with 10 %.

`ScreenCapture` takes the pictures. On Windows it uses Windows.Graphics.Capture directly, which
includes the pointer, finds a graphics card by itself and needs no further libraries. On Linux it asks the X
server, or with Wayland the desktop (portal ScreenCast), whose pictures PipeWire delivers.

H.264 comes from the graphics card: with Media Foundation on Windows, with NVENC or VA-API on Linux, through
the FFmpeg that Qt brings along. Whatever goes wrong there leads back to VP9 on the processor.

## Desktop client

`client/app` contains windows and settings only; everything about voice stays in
`openspeak_core`, which does not know Qt. `Connection` moves events from network threads to the
window thread, reconnects after 1, 2, 5, 10 and then every 30 seconds, and restores channel,
mute state and volumes. It gives up if the server refuses the client, for example because of
a wrong password. `Audio` opens the microphone only while something needs it: a connection or
the level meter in the settings.

Passwords of servers are kept only if the user wants that. On Windows they are encrypted for the
account, like the secret of the profile. On Linux their key is in the keyring (Secret Service), and without one
they are not kept; the secret of the profile lies in the settings, which only their owner can read, like a key
for SSH. Closing the
main window emits `quitRequested()` or, if set, hides it and leaves `Tray`; a second start of the
program then shows the first one again.

`tests/app_test.cpp` operates the real windows against a real server without showing them.

**What differs between systems** is in files that end in `_windows`, `_linux`, `_x11` and `_pipewire`, behind
a common header. Desktops for Linux offer the same thing in several ways, so there is often more than one:

| | X11 | Wayland |
|---|---|---|
| Keys in every program | raw events of XInput 2 | portal GlobalShortcuts |
| Whether somebody is away | X server | `ext-idle-notify-v1`, or the service of GNOME |
| Pictures | X server, also of covered windows | portal ScreenCast and PipeWire |
| Sound of a window | from the programs it belongs to | none: nobody tells whose it is |

Sound is recorded from PulseAudio or PipeWire, program by program, so that the voices are never part of it.
`tests/linux_test.cpp` plays the part of a desktop: an X server without a screen, real PipeWire and PulseAudio,
and services made up for it.

**The AppImage** brings Qt and small libraries along, and leaves to the system what belongs to its drivers
and desktop. `scripts/build-appimage.py` knows each library by name, and fails with one it does not know. It
is built on Debian 12, as a program needs a C library that is not older than the one it was built with. To
update itself, it replaces its own file and starts it again.

## Latency

`scripts/e2e.ps1` measures from the microphone side of one engine to the speaker side of
another, through a real server on the same machine, with 20 ms frames: **50 ms median**, or 40 ms
with voice processing turned off. That excludes sound card buffers and the network. The server takes well under 1 ms per packet.
The target of 100 ms including sound cards and network has **not been measured yet**.

## Patched dependency

libdatachannel skips TLS certificate verification on Windows and only logs a warning.
`client/vcpkg-overlay` contains patches that verify against the Windows certificate store, and
that hand every certificate to the client with whether an authority vouches for it, so that the
client can trust a server by the key of its own certificate. For IP addresses, the name check
compares the address and no SNI is sent. `scripts/e2e.ps1` checks that a missing or wrong key is
refused; keep that test when updating the library.

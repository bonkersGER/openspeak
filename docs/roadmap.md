# Roadmap

The order puts technical risk first. Each step should leave something usable.

1. **Voice slice** (done): server, protocol, client core, command line client.
2. **Audio quality** (mostly done): echo cancellation, noise suppression, automatic volume,
   time stretching, tests with simulated networks. Still open: listening tests with real
   voices and rooms, and latency measured including sound cards.
3. **Desktop client** (done for Windows): Qt 6 on top of `openspeak_core`, settings,
   reconnecting, German translation, automatic builds for Windows and Linux, installer for
   Windows that the client updates by itself. Still open: signing the installer.
4. **Identity and permissions** (done): PostgreSQL, accounts, groups, permissions where deny
   wins, audit log, bans, permanent and temporary channels, HTTP API.
5. **Administration** (done): web interface (React) on top of the HTTP API with the load of the
   last hour, Docker image, Prometheus metrics with a Grafana dashboard and example alerts.
   In 0.1.21: processor, memory and network of the server and its machine, in the web interface
   and in Grafana; the dashboard shows every metric (done).
6. **Features**:
   - text messages in channels and between two people (done)
   - subchannels, which take over the permissions of the channel around them (done)
   - whispering to chosen people and channels (done)
   - speaking with priority, which turns the others down, with a key of its own (done, 0.1.22)
   - volumes of other people kept across connections, and muting somebody for oneself (done, 0.1.23)
   - a backup of the server every day, and the findings of a review of the whole program (done, 0.1.24)
   - an icon in the notification area, logins remembered for every server, notifications and a
     microphone test (done, 0.1.25)
   - messages with several lines, pasted pictures, changing the shared screen, announcements and the
     server password in the web interface (done, 0.1.26)
   - the smaller findings of the review (done, 0.1.27)
   - small repairs for safety, file transfers and administration (done, 0.1.28)
   - newer libraries for the client, with a weekly check of their age (done, 0.1.29)
   - picture, sound and connections that cope better with trouble (done, 0.1.30)
   - logins that are only good for the server the client sees (done, 0.1.31)
   - limits for connections, and many smaller corrections (done, 0.1.32)
   - a plugin for the Stream Deck (done, 0.1.32)
   - more protection for clients, logins, servers and releases (done, 0.1.33)
   - looks that are alike, menus for the devices, channels for some groups or with a password (done, 0.1.34)
   - updates that leave nothing of the old version behind (done, 0.1.35)
   - the keys of the Stream Deck share only the window in front (done, 0.1.36)
   - nothing flashes up when the settings open (done, 0.1.37)
   - windows that open without a white flash, keys of the Stream Deck that answer in color (done, 0.1.38)
   - buttons at the bottom that look alike, with texts or only symbols (done, 0.1.39)
   - managing the server from certain computers only, backups that ask for the password again (done, 0.1.42)
   - servers in the local network that clients find by themselves (done, 0.1.44)
   - moving several people at once, and changing several accounts in the web interface (done, 0.1.44)
   - screen sharing with people in the same channel (done)
   - AFK detection: shown to others, moves to an AFK channel and back (done)
   - file transfer directly between clients, with the server as encrypted relay (done)
   - bot API: bots log in with a key, a Python library, messages from scripts (done)
   - bots that play sound, such as music, heard in stereo (done)
7. **Finishing the Windows client** (next): looking for bugs and fixing them, signing the
   installer. From the first test on real machines: voice activation that tells a voice from
   the room, moving people by dragging them, sharing screens at 60 frames per second and up to
   1440p, and files with speed, time left, a checksum, whole folders and a limit of transfers at
   once (all done). Requested after that, for version 0.1.1:
   - a server list with favorites
   - scaling the window and choosing the text size
   - sounds when connecting and disconnecting, when people join, leave or change the channel,
     and for messages
   - watching several shared screens at once, each in a window of its own or side by side in one
   - keys for muting the microphone and the sound that work in every program

   All of these are done in 0.1.1.
   In 0.1.2: sharing the sound of a screen, with a volume for each screen while watching (done).

   In 0.1.16: icons for channels, found in the web interface without an account (done).
   In 0.1.17: a symbol for administrators, and icons for groups next to their members (done).
   In 0.1.18: screens of others decoded and drawn by the graphics card, the original size by
   default, still pictures that become sharp (done).
   In 0.1.19: sharing with Intel graphics works on the graphics card (done).
   In 0.1.20: 12 people heard at once (8, 12 or 16 to choose), the sound of shared screens on places
   of its own, voice forwarded on several cores (done).

   In 0.1.3: encoding screens in H.264 on the graphics card (NVIDIA, AMD, Intel) through Media
   Foundation, with VP9 on the processor when that is not possible or somebody watching cannot
   show H.264 (done, not yet tried on real graphics cards). Then: handing pictures to the graphics
   card without copying them through memory.
8. **Web client** (done in 0.1.37, not yet tried with real microphones): talking, listening and writing in
   the browser, without installing anything; the server brings the page along. Maybe later: a volume for
   each person, watching shared screens, phones. See [webclient-plan.md](webclient-plan.md).
9. **Webcams** (done in 0.1.9, not yet tried with real cameras): showing one's webcam in a
   channel, in two ways.
   - Meeting: the webcams of all who turn theirs on, side by side or one large, as in Teams,
     also in full screen.
   - Picture in picture: while somebody shares a screen, their webcam on top of it. Whoever
     watches chooses one of two sizes and one of the four corners for it.
10. **Linux client** (done, 0.1.43, to be tried with real devices): an AppImage that updates itself, global keys for
    push-to-talk and whispering, away detection on the whole desktop, passwords in the keyring, sharing screens
    with their sound, H.264 on the graphics card. See [linux-plan.md](linux-plan.md) and the checklist in
    [testing-linux.md](testing-linux.md).
11. **PostgreSQL again** (put aside for now): for now the server keeps everything in SQLite.
    The code for PostgreSQL stays behind the Cargo feature `postgres`, which is off by default.
    When everything else is done, it comes back into the default build, the tests, CI and Docker.

## Known limits of the current state

- Only IPv4 has been tested, and the server advertises a single address.
- Failed logins, logins and new profiles per address and signaling messages are limited. One
  address can take three quarters of the places, but not the rest.
- Without a database, channels are fixed at startup, and nothing is stored.
- Text messages are gone when the program is closed, and there is no way to hide those of somebody.
- Files can only be sent while sender and receiver are both connected. In a channel, the sender
  uploads the file once for everyone who accepts it. The relay of the server has no limit of its
  own for bandwidth.
- The sound of a shared screen needs Windows 10 2004 or later, or Linux. Everybody gets the same quality: a
  watcher with a slow connection sees a picture that stalls, and the server does not adapt it.
- A shared screen needs a lot of bandwidth at the server, see `--max-screen-kbps`. There is a limit
  per screen, but none for all of them together.
- Updates come from the releases on GitHub. Until the installer is signed, only GitHub's checksum
  vouches for a download.
- People cannot register themselves. They change their password in the web interface.
- The Linux client passes the automatic tests, but nobody has used it with a real desktop, sound card and
  graphics card yet. With Wayland, a single window is shared without its sound, as the desktop does not tell
  which program it belongs to, and keys in every program need GNOME 48, KDE Plasma or Hyprland.
  It cannot be controlled with a Stream Deck and writes no crash reports of its own.

<div align="center">

<img src="client/app/icons/openspeak.svg" width="88" alt="">

# OpenSpeak

**Voice chat on your own server: an open-source alternative to TeamSpeak**<br>
with screen sharing, webcams, files and bots

[![Release](https://img.shields.io/github/v/release/bonkersGER/openspeak)](https://github.com/bonkersGER/openspeak/releases/latest)
[![Server](https://github.com/bonkersGER/openspeak/actions/workflows/server.yml/badge.svg?branch=main)](https://github.com/bonkersGER/openspeak/actions/workflows/server.yml)
[![Client](https://github.com/bonkersGER/openspeak/actions/workflows/client.yml/badge.svg?branch=main)](https://github.com/bonkersGER/openspeak/actions/workflows/client.yml)
[![License: AGPL-3.0](https://img.shields.io/badge/license-AGPL--3.0-1f6f78)](LICENSE)

[**Download for Windows and Linux**](https://github.com/bonkersGER/openspeak/releases/latest) ·
[Run a server](#run-a-server) ·
[Documentation](#documentation) ·
[Roadmap](docs/roadmap.md)

<img src="docs/images/client.png" width="860" alt="The desktop client: channels as bars with icons, below each the people in it, and the chat of the channel on the right">

</div>

> **Status: early development.** Voice, screens, webcams, files and administration work, with a
> desktop client for Windows. Others can talk along in the browser. The client for Linux is new: it passes the
> automatic tests, but has hardly been used with real devices yet.

## Features

| Feature | What it does |
|---|---|
| 🎙️ **Voice** | Opus over WebRTC, echo cancellation, noise suppression, automatic volume, voice activation or push-to-talk, a volume for each person |
| 🌐 **In&nbsp;the&nbsp;browser** | Guests talk, listen and write without installing anything |
| 🤫 **Whispering** | To chosen people or channels while a key is held, without your own channel hearing it |
| 🖥️ **Screen&nbsp;sharing** | Screens or single windows with their sound, up to 1440p at 60 frames per second |
| 📷 **Webcams** | As a meeting, or over a shared screen |
| 💬 **Chat** | In channels and between two people; the server keeps none of it |
| 📁 **Files&nbsp;and&nbsp;folders** | Directly between clients, encrypted on the way, never stored on the server |
| 🗂️ **Channels** | Permanent or temporary, inside each other, private, for some groups only or with a password, with icons of their own |
| 🛡️ **Rights** | Groups, permissions per server and channel, bans and an audit log |
| 🤖 **Bots** | A Python library, music in stereo, and an HTTP request for simple scripts |
| 🔒 **Encryption** | Every connection to the server, with a certificate it makes for itself |

### Share your screen

Whole screens or single windows, for those in the channel who want to watch. You can switch to
another one while they keep watching. Their sound can come along (Windows 10 2004 and later, and Linux), with a volume of its own for each viewer. If you have your
webcam on, it appears in a corner, which every viewer chooses.

<img src="docs/images/screen.png" alt="A shared game with the webcam of the person sharing it in the corner">

Watch up to four screens at once, side by side or in windows of their own:

<img src="docs/images/two-screens.png" alt="Two shared screens side by side, each with a webcam and a volume">

The client encodes in H.264 on the graphics card when it can, which leaves the processor free for
games, and in VP9 on the processor otherwise.

### Meet with webcams

Whoever speaks is shown large, the others below. A click keeps somebody large.

<img src="docs/images/webcams.png" alt="The webcam window: one person large, three others small below">

### Join in the browser

For a LAN party, or anyone who only drops in: type the address of the server into the browser, enter a
name and talk. [What works there](#join-without-installing-anything) and what does not.

<img src="docs/images/web-join.png" alt="The web client: channels and the people in them on the left, the chat of the channel on the right">

### Make it yours

Four color themes, or the colors of your system, light and dark. The buttons at the bottom show symbols
with text or, as in the last picture, only symbols. English and German, and a size of your choice for the
window and its text.

<img src="docs/images/themes.png" alt="The client in black, dark teal, light teal and the colors of the system, there with only symbols on the buttons">

And also:

- no password needed: the client creates a key at its first start, and admins give it rights by its
  fingerprint
- a list of recent and favorite servers, and links like `openspeak://voice.example.org#<key>` that
  join a server with one click
- name, channel and, if you like, the password remembered for every server, and connecting to the
  last one at the start
- messages with several lines, and screenshots and files pasted into the chat
- a microphone test in the settings that plays back how the others hear you
- an icon in the notification area; the settings decide whether closing the window quits OpenSpeak
  or leaves it running there
- a notification for private messages and when somebody mentions your name, which you can turn off
- keys for muting the microphone and the sound in every program, and sounds for coming, going and
  messages
- whoever leaves the computer alone for a while is shown as away, moved to the AFK channel, and back
  on their return
- ping, packet loss and more in the connection status, and automatic reconnecting
- a small menu next to the buttons for microphone, sound and camera, to change the device or the
  volume in the middle of a call
- updates that the client downloads and checks by itself

### Manage the server in the browser

The web interface comes with the server, in English and German. It shows who is where, moves, mutes
and bans people, and sets limits against flooding. Administrators can protect their login with an
authenticator app.

<img src="docs/images/web-server.png" alt="The server page of the web interface with channels and the people in them">

For every permission it shows the result, and which rule decides:

<img src="docs/images/web-permissions.png" alt="The permissions page of the web interface">

There is also an [HTTP API](docs/api.md), and [metrics for Prometheus](docs/monitoring.md) with a
Grafana dashboard.

<sub>The pictures show the real programs with made-up people; their webcams and the game are
drawings.</sub>

## Get the client

**Windows:** Download `OpenSpeak-Setup-<version>.exe` from the
[latest release](https://github.com/bonkersGER/openspeak/releases/latest) and start it. It installs
for all users, so Windows asks for administrator rights, for updates, too. Without them, choose to
install only for you. The installer is not signed yet, so Windows warns about an unknown publisher.
[Where a release comes from](#where-a-release-comes-from) shows how to check it.

**Linux:** Download `OpenSpeak-x86_64.AppImage` from the same page into a folder of your own, allow it to
run (in its properties, or with `chmod +x`) and start it. It needs no installation, offers to add itself to
the menu of programs, and replaces itself with new versions. It runs on Debian 12, Ubuntu 24.04, Linux
Mint 22, Fedora, Arch and others that are not older, with X11 and Wayland. If it says that it needs FUSE,
install the package `fuse3`. With Wayland, keys in every program need GNOME 48, KDE Plasma or Hyprland.

Then choose a server that OpenSpeak has found in your local network, enter its address, or click on its
`openspeak://` link.

### Join without installing anything

1. Type the address of the server with its port into the browser, such as `192.0.2.10:9870`.
2. Unless the server has a certificate of an authority, the browser warns that the connection is not
   private: the server made its certificate itself. Choose "Advanced" and go on to the page.
3. Enter your name, join, and allow the microphone. Without one you can still listen and write.

This is made for Edge, Chrome and Firefox on a computer. Other browsers and phones may work, but have not
been tried. The page lets you talk, change the channel, also with a password, and write to the channel or to
one person. Screens, webcams, files, whispering and moderation need the program itself. So does push-to-talk
in a game: a browser only notices keys while its page is in front. The page therefore sends whenever you
speak; the settings decide how loud that has to be.

### Control it with a Stream Deck

<img src="docs/images/streamdeck-keys-en.svg" width="600" alt="The keys for microphone, headphones, camera, sharing a window and changing it, in each state">

Five keys for Elgato's Stream Deck: turn microphone, sound and camera on and off, share the window in
front, and change to another window while those watching stay. Download
`OpenSpeak-StreamDeck-<version>.streamDeckPlugin` from the
[latest release](https://github.com/bonkersGER/openspeak/releases/latest), open it with a double click
and drag the keys onto your Stream Deck. OpenSpeak asks once whether it may be controlled. This needs
Stream Deck 7.1 or newer on Windows.

## Run a server

The server is a single program written in Rust, and keeps everything in one SQLite file. With Docker:

```sh
docker run -d --name openspeak --restart unless-stopped \
    -p 9870:9870 -p 9870-9872:9870-9872/udp -p 9880-9979:9880-9979/udp \
    -v openspeak:/data \
    ghcr.io/bonkersger/openspeak:<version> --advertise-ip <address clients reach this machine at>

docker logs openspeak   # shows the password of the account "admin"
```

`<version>` is that of the [latest release](https://github.com/bonkersGER/openspeak/releases/latest)
without the `v`, such as `0.1.44`. There is also `latest`, but then the server changes whenever Docker
happens to fetch the image again. To update, remove the container with `docker rm -f openspeak` and
start it with the new version: everything the server keeps is in the volume.

The web interface is then at `https://<address>:9870/admin/`; the browser warns once about the certificate
the server made for itself. Its overview shows the links to send to others: one for OpenSpeak, and
`https://<address>:9870/` to [join in the browser](#join-without-installing-anything). Anyone who reaches the
server can join as a guest, unless you [set a password](#server-options). Log in as `admin` and
change the password from the log: it stays valid until then, and Docker keeps the log.

[compose.yaml](compose.yaml) does the same with Docker Compose. [Server options](#server-options)
has the details on ports, certificates and limits.

## Server options

A server started without Docker listens only on its own machine. For others, listen on all interfaces:

```sh
openspeak-server --listen 0.0.0.0:9870
```

Anyone who reaches the server can then join as a guest. To make it private, set a password in the
environment variable `OPENSPEAK_PASSWORD`, or put it into a file that only the server can read and
add `--password-file <file>`. Guests then need it, accounts do not. `--password <secret>` works too,
but others on the same machine may see it in the list of processes, and the shell keeps it in its
history. It can be changed in the web interface, too; from then on only that one counts.

- Open TCP 9870 (signaling) and UDP 9871 (voice) in the firewall, and for files UDP 9872 (STUN
  and TURN) and UDP 9880-9979 (relay). `--file-port` and `--relay-ports` change them,
  `--relay-ports none` allows only direct transfers and `--no-files` turns files off.
- Clients in the same network find the server by themselves if UDP 9870 is open as well; that port is always the
  same, whatever `--listen` says. They ask with a broadcast, which does not get past routers, into other VLANs or
  through a wireless network that separates its devices. The server answers only private addresses, with its name,
  the key of its certificate and how many people are connected, also if it has a password. `--no-discovery` turns
  that off. A server with `--tls-cert` or `--no-tls` never answers, as clients have to use its name.
- Behind NAT or in a container, pass the public address with `--advertise-ip`.
- In some setups Docker hides the addresses of clients: with Docker Desktop, without root rights,
  and for IPv6 clients of a container that only has IPv4. The log then shows the same address of
  Docker's network for everybody, and all share the limits for logins and new profiles. On Linux,
  `--network host` or IPv6 in Docker's network helps.
  The log warns when five or more people are connected and all seem to come from one private address.
- **Everything is encrypted.** At its first start the server makes a certificate for itself,
  valid for ten years and renewed with the same key, kept in the database and in backups. It
  prints the key of the certificate and a link with it, `openspeak://<address>:9870#<key>`,
  which the overview of the web interface shows as well. Clients that come by that link trust the
  server right away; others are asked once and shown the key to compare, and from then on
  refuse a server whose key changed. Browsers warn once about the certificate, and plain `http`
  goes on to `https`, except for the [API](docs/api.md), which refuses it.
- With a certificate of an authority, such as Let's Encrypt, use `--tls-cert cert.pem --tls-key
  key.pem`: clients then trust it without asking. The server notices within a minute when the files
  are renewed. With `--hsts` browsers that were there once only use `https` for that name from then
  on (`Strict-Transport-Security`), also for other services on the same name.
- Behind a reverse proxy that encrypts, use `--no-tls` together with `--trusted-proxy <address of the
  proxy>`: without it, everybody seems to come from the proxy, and all share the limits for logins and
  new profiles. Several proxies in a row are given separated by commas. The proxy has to pass on the address
  of the client in `X-Forwarded-For`. Let nobody but the proxy reach the port of the server, as it
  cannot tell whether others come without encryption. Also name the address that people connect to with
  `--public-host voice.example.org`: the server then refuses logins that another server passes on.
  Clients only connect without encryption on the same computer, and clients older
  than 0.1.6 are told to update.
- **Manage the server from its own machine** where strangers share the network, such as at a LAN party: at
  `https://127.0.0.1:9870/admin/`, or from another computer through `ssh -L 9870:127.0.0.1:9870 <server>`.
  Elsewhere, whoever clicks the browser's warning away cannot tell whether somebody in between answers, who
  would then get the password. `--admin-from 127.0.0.1` refuses the web interface and the
  [API](docs/api.md) to all other computers, also with the right password.
  `--admin-from 10.0.0.5,10.0.1.0/24` lets these addresses in as well. That keeps out guests who found out a
  password, but not somebody in between, who can take on such an address. Joining, also in the browser, and
  bots work from everywhere as before, and accounts can still log in to OpenSpeak itself and moderate there.
  In a Docker container without `--network host`, the machine itself has an address of Docker's network. The
  page that refuses you names it, so that you can add it, unless Docker hides everybody behind it.
- A shared screen uses up to 12 Mbit/s, enough for 1440p at 60 frames per second, and the
  server sends that to every watcher. The "Server" page of the web interface changes the limit
  while people are connected; `--max-screen-kbps` sets it at the first start, or without a
  database, and 0 turns screen sharing off. With a database, groups and single people can get
  a limit of their own on the "Groups" and "Accounts" pages.
- Guests can join in the browser at the address of the server itself. The "Server" page of the web
  interface turns that off and on. `--no-web-client` turns it off for good, and so does
  `--refuse-old-logins`, as a page cannot tell which server it sees. The address then leads to the web
  interface. Whoever joins in the browser needs the password of the server like everybody else.
- People who are away are moved to the channel called AFK. `--afk-channel` chooses another one,
  and `--afk-channel ""` none. With a database it is chosen in the web interface instead.
- Whoever looks for the icon of a channel or group in the web interface can search for pictures.
  The server then sends the words to Iconify, Steam and Wikimedia Commons on the internet, and only
  when somebody searches. `--no-icon-search` turns that off, icons from files still work.
- The server can hear and see everything it forwards; there is no end-to-end encryption.
- `/healthz` is reachable without a password. `/metrics` answers only on the server's own
  machine, and not through a proxy, unless a token lets Prometheus in from elsewhere. With
  a proxy on the same machine the token is always needed; see
  [docs/monitoring.md](docs/monitoring.md).
- The desktop client writes what it does into `%LOCALAPPDATA%\OpenSpeak\logs`, without chat
  text or passwords, and a report there when it crashes. Settings → "Open log folder" shows it;
  nothing is sent anywhere. The log does name the servers you connect to, what they answer, such as
  the reason for a kick, and your microphones, speakers and cameras. Uninstalling removes the folder
  if you choose to delete your settings as well. A crash report only holds where in the program each
  thread was; do not give anybody one of a version before 0.1.28, which can contain
  the secret of your profile. The symbols for reading a report of a release are attached to it as
  `OpenSpeak-<version>-symbols.zip`.

## Accounts

The server keeps accounts, permissions, bans and permanent channels in `openspeak.db`, an SQLite
file in the folder it is started from. It creates the file at the first start, together with the
account `admin` and a random password, which it shows once, in the console:

```
================================================================
 First start: created the account "admin" in the group Admin
 Password: dGkJ5-R2fXM-WPbjw-Qqmnn
 Log in at https://127.0.0.1:9870/admin/ and change it there.
 The browser warns once about the certificate the server made for itself.
 This password is shown only now, but it stays valid, also where a log keeps this.
 A new one: openspeak-server account password admin
================================================================
```

Change this password after the first login: a log that keeps the output, such as the one of Docker,
keeps the password as well.

Accounts, groups and permissions are managed at that address in the browser. People in the desktop client need no account: the client creates a profile at its first
start, and the server lists it under "Accounts" on the first visit, ready to be put into
groups. Right-clicking channels and people in the client manages them. Several people, selected with Ctrl
or Shift and a click, are moved together, by dragging one of them or with a right click. [docs/permissions.md](docs/permissions.md) explains how
permissions work.

- `--admin-name` chooses another name for the first account.
- `--name` and `--max-users` count only at the first start; afterwards the "Server" page of the web
  interface changes them. That page also shows the channels with everybody in them, to move,
  mute, kick and ban people, also several at once, and to arrange channels by dragging them.
- `--max-per-person` says how often one person may be connected at once with different names, 5
  without it. `--max-per-address` limits how many may come from one address. There is no such limit
  without it, as many people may share the address of a router. In a LAN where every computer has an
  address of its own, a small number keeps one of them from taking the places of others.
- `openspeak-server account password admin` sets a new password, also while the server runs.
  `openspeak-server account add Alice --group Admin` creates another account. Further
  administrators can also be created on the "Accounts" page: a new account in the group Admin.
- Under "My account" every account with a password can add an authenticator app, so that logging
  in also needs a code from the phone. `openspeak-server account reset-two-factor admin` turns it
  off again for somebody who lost their phone.
- `--database-url sqlite://path/file.db` puts the file elsewhere. One file belongs to one server.
- `--no-database` keeps nothing: any profile is let in and may talk, write, share and create temporary
  channels, but nobody can moderate, and the channels come from `--channel` at every start. For trying things out.

### Backups

The "Server" page downloads a backup: one JSON file with accounts, groups, permissions,
channels, bans, bots and the audit log, but not who is connected. It holds the password hashes,
the keys of authenticator apps and the key of the certificate, so keep it where only you can read it.
Downloading and restoring ask for your password again, and for a code if you use an authenticator app.
Restoring a file replaces all of that in one step:

- The state before is saved first, as `openspeak-before-restore-<time>.json` next to the
  SQLite file.
- Everybody is disconnected for a moment and connects again; web logins end.
- The file also moves a server to another machine.

The server also makes one by itself every day, as `openspeak-auto-<date>.json` in the folder
`backups` next to the SQLite file, and keeps the last 7. They only help against mistakes, not
when the disk breaks: copy them elsewhere now and then, or put them on another one with
`--backup-folder <folder>`. `--backup-keep <number>` keeps more or fewer, 0 turns them off.
`openspeak-server backup <file>` writes one at any time, also while the server runs.

Only the user the server runs as can read these files and the database, on Windows also administrators and
the system. If a server on Windows is to run as another user from now on, stop it and give that user rights to
the files that are there: `icacls openspeak* /grant <user>:F`, and the same for `backups\*`.

### A new key for the certificate

Whoever gets hold of a backup or the database has the key of the server's certificate, and can pretend
to be this server to everybody who trusts it. Then give it a new one, also while the server runs:

```sh
openspeak-server new-certificate-key         # only says what would happen
openspeak-server new-certificate-key --yes
```

It prints the new key and the link with it, which the overview of the web interface shows as well. This
affects everybody:

- Whoever is connected stays connected. The next time, their client refuses the server and warns that its
  certificate has changed and that somebody may be trying to listen in. It asks for a new link.
- Send everybody the new link, by another way than this server. The client then asks once more whether to
  trust the new key.
- Until somebody has done that, their client still trusts the old key, and so whoever has it.
- Bots that were given the old key need the new one, and old links do not work any more. Browsers warn
  about the certificate again.
- Accounts, profiles and rights stay as they are.
- Backups from before hold the old key. Restoring one brings it back, so make a new key again afterwards.

The backup held more than that: password hashes and the keys of authenticator apps. Change those passwords
and set up the apps again. With `--tls-cert`, the key is in your own file and this command does not help.

With Docker, [compose.yaml](compose.yaml) runs the server with its file in a volume. The comment at its top says which settings it needs; `docker compose logs server`
shows the first password.

Bots are created on the "Bots" page, or with `openspeak-server account bot Helper`, which prints
the bot's key once. [docs/bots.md](docs/bots.md) shows how to write one.

`openspeak-server --help` lists all server options, `/help` the command line client's commands.

## Build it yourself

**Web interface** (optional, before the server, which then contains it). On Windows, this
downloads Node.js into `.tools`:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-web.ps1
```

Elsewhere, run `npm ci --ignore-scripts && npm run build` in `web/` with Node.js 22.12 or newer.

**Server** (Rust 1.94 or newer):

```sh
cd server
cargo build --release
```

**Client on Windows** (Visual Studio 2022 Build Tools with C++, CMake, Ninja, Git, Python).
The first run downloads Qt, builds all other dependencies and takes a while:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-client.ps1
```

**Installer for Windows**, after the client. It downloads Inno Setup into `.tools` and writes
`client\build\installer\OpenSpeak-Setup-<version>.exe`. It installs for all users by default, into
`Program Files` and with a firewall rule, which needs administrator rights, for updates, too. "Only
for me" needs none. Updates keep the choice of the first installation. `/VERYSILENT` installs without
questions, with `/CURRENTUSER` or `/ALLUSERS`. The client asks GitHub once a day for a newer
release, downloads it in the background after checking the SHA-256 checksum that GitHub gives for
it, and offers to install it now or when OpenSpeak is closed. A server that needs a newer client
says so, and the client offers the update right away. `/NOUPDATECHECK` turns all that off for the
computer, for companies that bring updates themselves.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-installer.ps1
```

The version is set in `client/CMakeLists.txt` and `server/Cargo.toml`. A tag `v<version>` makes GitHub Actions publish
a release with the installer and the AppImage; its notes are the version's part of [CHANGELOG.md](CHANGELOG.md),
which the client shows under "What is new?". The installer is not signed yet, so Windows warns about an unknown
publisher; with a certificate, `OPENSPEAK_SIGN` signs it, see the script.

**Client on Linux** (Debian 12 or newer, Ubuntu 24.04 or newer). The first run downloads Qt and builds
all other dependencies, too:

```sh
sudo apt install build-essential cmake nasm ninja-build pkg-config git curl zip unzip python3-venv \
    libgl-dev libegl-dev libwayland-dev libx11-dev libxext-dev libxi-dev libxkbcommon-dev \
    libxtst-dev wayland-protocols libpipewire-0.3-dev libpulse-dev libxcb-composite0-dev libxcb-shm0-dev \
    libxcb-xfixes0-dev \
    libxkbcommon-x11-0 libfontconfig1 libdbus-1-3 libpulse0 libdrm2 libva2 libva-drm2 libxext6 \
    libxrandr2 dbus xvfb xauth
scripts/build-client.sh
```

**AppImage for Linux**, after the client. It has to be built on Debian 12, as a program does not start on
systems with an older C library than the one it was built with. It is written to
`client/build/appimage/OpenSpeak-x86_64.AppImage`:

```sh
sudo apt install patchelf binutils squashfs-tools
python3 scripts/build-appimage.py
```

### Where a release comes from

GitHub Actions builds the installer, the AppImage and the Docker image from a commit on `main`, and signs which
commit and which run that was. With the [command line of GitHub](https://cli.github.com), anybody can
check that a file or an image is the one that was built there. Releases from before this was added
have no such signature.

```sh
gh attestation verify OpenSpeak-Setup-<version>.exe --repo bonkersGER/openspeak
gh attestation verify OpenSpeak-x86_64.AppImage --repo bonkersGER/openspeak
gh attestation verify oci://ghcr.io/bonkersger/openspeak:<version> --repo bonkersGER/openspeak
```

### Try it

On one machine, after building both:

```sh
server/target/release/openspeak-server
client/build/Release/openspeak
```

Connect to `127.0.0.1`. The first time, the client asks whether to trust the server's
certificate and shows its key, which the server prints when it starts. For a second person,
start the program again or use the command line client, which may go without encryption on the
same computer:

```sh
client/build/Release/openspeak-cli ws://127.0.0.1:9870/ws --name Bob
```

Two clients on one machine share a microphone and hear each other, so use headphones for
this test. Mute one of them if it gets confusing.

## Test

```sh
cd server && cargo test                 # includes real WebRTC sessions
```

[GitHub Actions](.github/workflows) runs these tests as well: server, web interface, bots and the
Docker image on Linux, and the client on Windows and Linux, where its installer and its AppImage are made as
well. The AppImage is started on Debian, Ubuntu, Fedora and Arch.

Tests with a database use SQLite files of their own, see
`server/crates/server/tests/database.rs`.

PostgreSQL is put aside for now and comes back later. Its code is still there, behind the Cargo
feature `postgres`, which is off by default: `cargo build --features openspeak-server/postgres`
builds a server that takes `postgres://` URLs again, and `OPENSPEAK_TEST_DATABASE_URL` then runs the
database tests against it as well. Neither CI nor Docker builds it.

```powershell
scripts\test-server.ps1                 # server tests, including those with a database
scripts\build-web.ps1 -Test             # web interface in a real browser (Edge)
scripts\build-streamdeck.ps1            # Stream Deck plugin; also packs it into streamdeck\dist
scripts\build-client.ps1                # also runs the client's tests; the windows need a server build
scripts\e2e.ps1                         # C++ clients against the server, with and without encryption (Linux: e2e.sh)
scripts\test-installer.ps1              # installs, updates (also from an old version) and uninstalls silently
```

## Translate

After changing texts in `client/app`, run `cmake --build --preset windows --target
update_translations` in `client/` and translate the new entries in `client/app/i18n`.

## Documentation

- [Architecture](docs/architecture.md)
- [Protocol](docs/protocol.md)
- [Accounts and permissions](docs/permissions.md)
- [HTTP API](docs/api.md)
- [Bots](docs/bots.md)
- [Monitoring](docs/monitoring.md)
- [Testing the Windows client by hand](docs/testing-windows.md) (German)
- [Testing the Linux client by hand](docs/testing-linux.md) (German)
- [Roadmap](docs/roadmap.md)
- [Reporting a security hole](SECURITY.md)

## License

[AGPL-3.0](LICENSE). If you run a modified server for others, you must offer them its source.

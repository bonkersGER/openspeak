# What is new in OpenSpeak

Every version has a few lines here, in English, for everybody who uses OpenSpeak. The client
shows the part about its new version under “What is new?”.

## 0.1.44

- **Servers in the local network:** Nobody has to type an address at a LAN party any more. As long as you are
  not connected, OpenSpeak looks for servers in your network and shows them under “Found in the local network”,
  with how many people are there. One click takes the address. The first connection still asks whether you trust
  the server, as anybody in the network could claim to be one. The server needs this version, too, and UDP port
  9870 open in its firewall. Networks behind a router or with separated devices do not let the search through.
- **Server:** `--no-discovery` turns the answers off. A server with `--tls-cert` or `--no-tls` never answers.
- **Docker:** To be found, the container needs UDP port 9870 as well: `compose.yaml` publishes it now, and with
  `docker run` add `-p 9870:9870/udp`.
- **Moving several people at once:** Whoever may move people can now select several of them, with Ctrl and a
  click for each or with Shift and a click for all in between. Drag one of them onto a channel and all come along,
  or right-click and choose “Move 3 people to”. This also works with servers that are not updated yet.
- **Several people in the web interface:** The page “Server” has boxes to tick next to people and channels, to
  move, mute, remove or ban everybody who is ticked. On the page “Accounts” you can change the groups and the
  screen limit of several accounts, and disable, enable, ban or delete them. If the server refuses it for some of
  them, it says for whom, and does it for the others. The server needs this version for it.

## 0.1.43

OpenSpeak now runs on Linux as well. Old and new versions still work together, and on Windows little changes.

- **OpenSpeak for Linux:** One file, `OpenSpeak-x86_64.AppImage`, that needs no installation: allow it to run,
  and start it. It runs on Debian 12, Ubuntu 24.04, Linux Mint 22, Fedora, Arch and others that are not older,
  with X11 and with Wayland. It can do what OpenSpeak for Windows can: keys in every program, sharing screens
  and windows with their sound, webcams, files, remembered passwords, and updates that it installs itself.
- **What is different on Linux:** With Wayland, the desktop asks which screen you want to share, a single window
  is shared without its sound, and keys in every program need GNOME 48, KDE Plasma or Hyprland. Stream Decks only
  work on Windows.
- **It is new:** It passes the same automatic tests as OpenSpeak for Windows, but has hardly been used with real
  sound and graphics cards yet. Please
  [tell us](https://github.com/bonkersGER/openspeak/issues) what does not work.
- **Watching together:** Somebody who watches on Linux no longer makes the one who shares encode with the
  processor instead of the graphics card.
- **Server:** Small messages are sent at once instead of being held back for a moment.

## 0.1.42

More protection for those who run a server. The client itself has not changed, and old and new versions still
work together. If your OpenSpeak says “TLS initialization failed” when it looks for updates, please download
the installer from the release page once and start it, as described under 0.1.35.

- **Managing the server from certain computers only:** `--admin-from` says which addresses may use the web
  interface and the HTTP API, for example `--admin-from 127.0.0.1` for only the server's own machine. Guests
  notice nothing of it, also those who join in the browser. Without the option, everything stays as it was.
- **Backups:** Downloading and restoring one asks for your password again, and for a code if you use an
  authenticator app. Scripts that do this with the HTTP API need a small change, see
  [docs/api.md](https://github.com/bonkersGER/openspeak/blob/main/docs/api.md).
- **Servers on Windows:** The database and the backups can only be read by the user the server runs as, by
  administrators and by the system, as it has been on Linux before.
- **Docker:** `.env.example` explains all settings that `compose.yaml` reads. Copy it to `.env` to start.

## 0.1.41

Only came out as a Docker image, as building the installer failed. The server in it is the same as in 0.1.42.

## 0.1.40

Only came out as a Docker image, too, with the same server.

## 0.1.39

Buttons that look alike, with or without texts, and an installer that is for all users by default. Old and
new versions still work together, and servers that run 0.1.37 or newer need no update. If your OpenSpeak says
“TLS initialization failed” when it looks for updates, please download the installer from the release page
once and start it, as described under 0.1.35.

- **Buttons at the bottom:** All of them look alike now, each with a frame, a symbol and a short text. The new
  setting “Buttons” under “Look” leaves only the symbols. A narrow window has no room for the texts and always
  shows the symbols alone.
- **Installer:** New installations are for all users by default again, in `Program Files`. Windows therefore
  asks for administrator rights when installing and updating. Installing only for you, without these rights,
  is still possible. An OpenSpeak that is already installed stays where it is, and updates as before.

## 0.1.38

Windows that open without a flash, and keys of the Stream Deck that answer in color. Old and new versions
still work together, and servers that run 0.1.37 need no update. If your OpenSpeak says “TLS initialization
failed” when it looks for updates, please download the installer from the release page once and start it, as
described under 0.1.35.

- **Stream Deck:** The key that changes the shared window turns green with a small tick for a moment when it
  worked. It turns red with a small cross when it did not, and so do the keys for sharing and the camera.
  Needs the new plugin. Thanks to davidh2k.
- **Windows and menus:** In a dark look, the settings and every other window flashed up white for a moment
  when they opened. They now appear only once their content is there.

## 0.1.37

Guests can join in the browser, without installing anything. Old and new versions still work together, but
joining in the browser needs the new server. The address of the server now leads there instead of to the web
interface, so please read the part for administrators before you update a server. If your OpenSpeak says
“TLS initialization failed” when it looks for updates, please download the installer from the release page
once and start it, as described under 0.1.35.

- **Joining in the browser:** Guests can talk, listen and write without installing anything. They type the
  address of the server into Edge, Chrome or Firefox, such as `192.0.2.10:9870`, accept the warning
  about the certificate once and enter a name. Screens, webcams, files, whispering and push-to-talk in a game
  still need OpenSpeak for Windows. This needs the new server.
- **For administrators:** The web interface is now only at `/admin/`; the address without it leads guests to
  the page for joining. Without a password for the server, anyone who reaches it can join that way, as with
  OpenSpeak itself. The “Server” page turns joining in the browser off, and so does `--no-web-client`.
- **Settings:** Nothing flashes up any more when the settings open. Two small windows appeared for a moment
  before, and another one when OpenSpeak started.

## 0.1.36

A change for the Stream Deck. Old and new versions still work together, and servers need no update. If your
OpenSpeak says “TLS initialization failed” when it looks for updates, please download the installer from
the release page once and start it, as described under 0.1.35.

- **Stream Deck:** The keys share only the window in front, never one behind it. OpenSpeak and the Stream
  Deck software can be shared, too: if OpenSpeak is in front, others see your chats. If the window is
  shared already, the key shows an orange eye for a moment, which needs the new plugin. Thanks to
  davidh2k.

## 0.1.35

Repairs the search for updates. If yours says “TLS initialization failed”, it cannot find this version
either: please download the installer from the release page once and start it. Settings, servers and your
profile stay, and later updates come by themselves again.

- **Updates:** Whoever updated from 0.1.28 or older no longer found new versions, because a library of
  the old version stayed behind and got in the way. The installer now removes what a new version no
  longer brings. Talking, chatting and the connection to servers were not affected.

## 0.1.34

Channels can be kept for some groups or closed with a password, all looks are arranged alike, and other
devices are chosen without opening the settings. Old and new versions still work together.

- **Channels:** Every channel is a bar now, with the people below it, and tells how many are in it, also
  while it is folded.
- **Notification area:** The icon gets a green frame while others hear you, and a violet one while you
  whisper, also when the window is closed. Windows 11 hides new icons behind the arrow: drag OpenSpeak
  onto the task bar once.
- **Microphone, sound and camera:** The arrow next to each of these buttons, or a right click on the
  button, opens a menu to choose another device in the middle of a conversation. The menus of
  microphone and sound also have the volume, and the one of the microphone shows whether it hears you.
- **Looks:** All looks are arranged alike and differ only in their colors. “Native” is called “Like the
  system” now: it takes the colors of Windows, light or dark, and follows when they change. That is
  the default, so OpenSpeak looks different for most people after this update.
- **Corrected in the new looks:** In the window for sharing a screen, the entries no longer cover each
  other, and more of them fit. Empty check boxes can be seen, and so can the entry under the mouse in
  lists that fold out.
- **Stream Deck:** The key that changes the shared window shows a tick when it worked, and the warning
  sign when that window is already shared. Thanks to davidh2k. The tick needs the new plugin.
- **Channels for some people only:** In the web interface, “Access” under “Channels” takes the place of
  “Make private”. A channel can be restricted to some groups now, with a single tick for each; inside,
  everything else is allowed as elsewhere. It can also have a password for everybody else, which
  OpenSpeak asks for after a double click on the channel. It knows the password until it is quit, or for
  longer with “Remember password”. Bots can enter such a channel as well. This needs the new server, and
  older ones refuse a backup with restricted channels.
- **Temporary channels with a password:** Whoever creates a temporary channel can give it a password
  right away, and tell it to those who should come. It is gone together with the channel. This needs
  the new server as well.
- **Private channels:** Whoever may move people can move them into every channel they may enter
  themselves, private ones included. Administrators now get into every channel. Both need the new
  server.

## 0.1.33

Safer everywhere, mostly thanks to Nigcra, who sent more than thirty changes. Old and new versions
still work together, and everybody should update, servers as well.

- **Notification area:** The icon shows when your screen or camera is shared, and its menu ends both.
- **Muting:** Somebody muted by a moderator stays muted when they connect again, until a moderator
  lifts it.
- **Moving people:** Moderators can no longer move people who rank higher, or themselves into channels
  they may not join. The audit log shows who moved whom.
- **Names:** Names that only look the same count as the same, and nobody can call themselves like an
  announcement or the console of the server.
- **Joining a server:** The question about a new server shows its key also when you come by a link, and
  the Enter key alone no longer trusts one. A server that announces endless channels or people no
  longer freezes OpenSpeak.
- **Files:** A made-up list of files no longer fills the memory of the receiver.
- **Voice:** Somebody in the same network can no longer throw you out of a conversation by repeating
  your packets.
- **Updates:** The settings say when the last check for updates worked.
- **Log:** The log of the client names only the server of a link, no longer the whole link.
- **Passwords:** A new password or authenticator app also ends voice connections that were made with
  the old password. After many wrong passwords for one account each address has far fewer attempts,
  without locking the account. Wrong server passwords no longer keep others at the same address out
  of the web interface.
- **Bots:** In Python, a command can be limited to some people with `allowed`. The example music bot
  refuses links into its own network, and `OPENSPEAK_MUSIC_HOSTS` names the hosts it may play.
- **For those who run a server, please read:**
  - The API no longer accepts `http` from other computers. With a proxy on the same machine, or with
    `--no-tls` and no `--trusted-proxy`, `/metrics` always needs a token.
  - One person can be connected 5 times at once, and limits against flooding count for the person;
    see `--max-per-person` and `--max-per-address`.
  - The logs name the addresses of those who connect or fail to log in, and the audit log those of
    logins to the web interface.
  - `compose.yaml` gives the container only the rights it needs, and 1 GB of memory at most;
    `OPENSPEAK_MEMORY_LIMIT` changes it.
  - New: `openspeak-server new-certificate-key` for when somebody else may have the old key,
    `--password-file` and `--metrics-token-file`, `--hsts`, and `--no-icon-search`. The search for icons
    says which services on the internet it asks.
- **Releases:** You can check that the installer and the Docker image were built from the public source,
  see "Where a release comes from" in the README. `SECURITY.md` says how to report a security hole.

## 0.1.32

Many smaller corrections everywhere. Old and new versions still work together, and everybody should
update, servers as well.

- **Stream Deck:** There is a plugin for Elgato's Stream Deck now. Its keys turn microphone, sound and
  camera on and off, share the window in front, and change to another window while those watching stay.
  Get `OpenSpeak-StreamDeck-….streamDeckPlugin` from the page of this version and open it with a double
  click. OpenSpeak asks once whether the Stream Deck may control it.
- **Chat:** A message that the server refuses, because you wrote too many at once, comes back into
  the input, so that you need not type it again.
- **Channels:** What you folded stays folded when people come and go, and the list no longer jumps.
- **Files:** Files deep inside folders, with very long paths, can be sent and received. A shortcut
  sends the file it leads to. Why a transfer failed is told in your language.
- **Microphone:** After a short interruption, others hear you again without gaps.
- **Webcam:** Choosing another camera takes effect at once. One that is not plugged in stays chosen.
- **Shared screens:** Sharing takes less from a game while nobody is watching. The sound of apps from
  the Microsoft Store can be shared, too.
- **First start:** OpenSpeak no longer asks a second time for your name.
- **Uninstalling:** Logs and downloaded installers are removed as well.
- **Bots:** The Python library stops reliably, also while it is connecting. The music bot no longer
  writes the paths of its files into the channel.
- **For those who run a server:** There are limits now for open connections and for what somebody
  can send without a login, and pages of other sites can no longer connect through the browser of a
  visitor. Several proxies can be given with `--trusted-proxy`. Downloads of backups are in the audit
  log. In the web interface you can no longer disable your own account by mistake.

## 0.1.31

Safer logins. Old and new versions still work together, but only with both client and server up to
date are you protected. Everybody should update, servers first of all.

- **Logins:** Your profile now also signs which server it sees. Until now, somebody who runs a server
  that you visit could have logged in to another server as you, with your rights there.
- **Several computers:** Once you have logged in to a server with this version, it no longer accepts
  your profile from an older one. If you use the same profile on several computers, update all of them.
- **For those who run a server:** Older clients still get in otherwise; `--refuse-old-logins` turns them
  all away. Behind a proxy that encrypts, name the address that people connect to with
  `--public-host voice.example.org`, or the server cannot check logins. The database gets a new column:
  going back to an older version needs a backup from before the update.

## 0.1.30

Picture, sound and connections cope better with trouble. Old and new versions still work together.
Please update the server as well: coming back after a lost connection needs it.

- **Coming back:** After your line broke, your old connection no longer keeps your name or your place
  on a full server. Whoever connects on a second computer with the same profile and the same name
  takes over from the first; with different names, both stay. A connection that breaks while the
  encryption is being set up is tried again.
- **Microphone and speaker:** If the chosen one does not open or keeps stopping, OpenSpeak uses the
  system default and says so. It goes on trying the other one by itself.
- **Shared screens:** The picture adapts sooner when your line is full, and stays smooth on Windows 11
  while a game covers OpenSpeak. If the window you share has closed, its sound can no longer turn
  into the voices of the others.
- **Webcam:** A camera that delivers no picture is switched off after twelve seconds, with a message.
- **Volumes:** What you set for somebody belongs to their profile, no longer to anybody with the same
  name. Volumes of shared screens start again at 100 % once.
- **Certificates:** Servers with a certificate of an authority are recognized even if Windows has not
  met that authority before. The key in a link is remembered only once it got you in.
- **Away:** Also noticed if your microphone is always on.

## 0.1.29

New libraries inside the client, which bring many corrections. The server has not changed. Old and
new versions still work together, and everybody should update.

- **Connections:** Servers can be reached at an IPv6 address, also with the link that the server
  shows. A rare crash while a connection ended is gone.
- **Files:** The part that carries files between two computers is up to date again, after almost six
  years. It takes nothing but files from the other side.
- **Under the hood:** Qt 6.12 and OpenSSL 3.5, which still get corrections. From now on a weekly
  check tells the developers when a library is out of date.

## 0.1.28

Repairs for safety and for sending files. Old and new versions still work together, and everybody
should update.

- **Crash reports:** They no longer contain anything private, only where in the program it happened.
  **Please do not give anybody a report (`.dmp` file) of an older version:** it can contain the
  secret of your profile. OpenSpeak deletes those in its log folder at the first start.
- **Links:** An `openspeak://` link can no longer pass anything else to the program.
- **Files:** A transfer ends when nobody connects within a minute, or when the other side leaves,
  instead of keeping its place forever. A file that has changed since it was offered is no longer
  sent cut off: offer it again. A list of files made to do harm no longer crashes OpenSpeak.
- **Updates:** They are not installed while Windows shuts down, but the next time.
- **Server:** On Windows, a single network error no longer stops file transfers until the server is
  started again. Manipulated clients cannot silence others with odd packets any more. Disabling an
  account ends its logins to the web interface for good.
- **Web interface:** Handing over a profile starts without one chosen, so that nobody gets the wrong
  one by a click too many.
- **Bots:** They take the link that the web interface shows on the same computer.

## 0.1.27

Many small repairs, in the client, the server, the web interface and the bots. Old and new versions
still work together.

- **Files:** Downloads no longer hang at “connecting…”, and can be cancelled then. A file counts as
  sent only once it has arrived. Large folders are read in the background, and hidden files in them
  such as `.gitignore` keep their names.
- **Channels:** After a lost connection you come back to the channel you were in, also if you were
  away or had been refused another one.
- **Priority:** Somebody you have muted for yourself no longer turns the others down.
- **Your profile:** OpenSpeak says so if it cannot save your profile, and keeps one that it cannot
  read instead of replacing it.
- **Screens and webcams:** The volume slider stays while you move it. The large webcam changes only
  after a short break, and a double click no longer pins it. If the sound of your screen stops, you
  are told.
- **Updates:** When a newer version appears during a download, that one is fetched instead.
- **Server:** Renewed certificate files are used within a minute, without a restart. A code from
  the authenticator app works only once, also the one that set it up. A profile that is handed over
  is disconnected at once, and deleting a banned account also needs the right to ban.
- **Web interface:** Banning asks for the reason and how long, more messages are in German, and those
  who may manage a single channel now see the page for it.
- **Bots:** Music from the web goes on where it was after a pause, web radio starts cleanly, and
  bots keep listening while a command runs. They also end cleanly with songs waiting.

## 0.1.26

Announcements and the server password need the new server. Everything else is in the client. Old and
new versions still work together.

- **Messages with several lines:** Shift+Enter begins a new line, and pasted text keeps its lines.
  The box grows with what you write.
- **Paste pictures and files:** Ctrl+V in the chat sends a screenshot, or files copied in the
  Explorer. OpenSpeak asks before anything is sent.
- **Change what you share:** “Change…” next to “Stop sharing” switches to another screen or window,
  or changes the quality or the sound. Whoever watches keeps watching.
- **Announcements:** Those who may change the settings of the server can write to everybody at once,
  whatever channel they are in, on the page “Server” of the web interface. Clients from before
  this version show the name of the server as the sender.
- **Change the server password:** The page “Server” can now set, change and remove the password that
  guests need, without a restart. From then on, `--password` and `OPENSPEAK_PASSWORD` do not count
  any more. Whoever is connected stays.
- **Nothing cut off:** Buttons, tabs and hints now fit in narrow windows and with large text.

## 0.1.25

Only the client changes; servers stay as they are.

- **Next to the clock:** OpenSpeak now has an icon in the notification area. It turns red while your
  microphone or the sound is off; right-click it to turn them on and off or to quit. Closing the
  window still quits OpenSpeak, unless you choose in Settings → “Window” that it keeps running
  there. Starting OpenSpeak again then brings the window back.
- **Servers remember you:** Your name and the channel you went to last are kept for every server,
  and the password if you tick “Remember password”. It is encrypted for your Windows account. If
  you like, OpenSpeak connects to the last server when it starts (Settings → “Window”).
- **Messages for you:** Windows shows a notification when somebody writes to you alone, offers you a
  file or mentions your name in the channel, while the window is not in front. A click opens the
  right chat. Nothing is shown while you share a whole screen. Settings → “Keys and sounds”
  chooses between the message, only who wrote, and nothing. Names of one or two letters need an
  “@” before them.
- **Hear yourself:** “Test microphone” in Settings → “Voice” records you for five seconds and plays
  it back. Meanwhile, the others hear nothing of you.
- **Closing really closes:** OpenSpeak no longer goes on without its main window when the window of
  a screen or the webcams was still open.

## 0.1.24

Please update servers and clients: this version fixes many bugs that a review of the whole program
found, some of them about security. Old and new versions still work together.

- **A backup every day:** The server now saves everything once a day into the folder `backups` next
  to its database, and keeps the last 7 days. `openspeak-server backup <file>` writes one at any
  time. The files hold all secrets of the server and are on the same disk, so copy them to a safe
  place now and then.
- **“Your microphone is off”:** If you talk while your microphone is off, the client now tells you.
- **Push-to-talk keeps the last syllable:** It goes on for a moment after you release the key.
- **Watching counts as being there:** Whoever watches a screen or a webcam is no longer moved to
  the AFK channel.
- **Invite others:** Right-click a channel or the free space below and choose “Copy invitation
  link”. In the web interface, there is a button next to the link. That link now always has the
  right port.
- **A quieter chat:** It only tells who comes to and leaves your own channel. Your own
  fingerprint is now shown in the settings while you are connected.
- **More careful about who the server is:** The client asks before it logs in to a server that
  claims to be one you know from another address, and before another kind of certificate replaces
  the one you trust. Updates are checked again right before they are installed.
- **Files:** Two downloads with the same name no longer get in each other's way, a full disk is
  noticed, and folders with thousands of files arrive. For those, both sides need 0.1.24.
- **Screens and webcams:** Sharing goes on after the graphics card was reset, for example by a new
  driver, and errors of a webcam no longer bring the client down.
- **Moderation:** Moving, muting, removing and banning always meet the person you chose, also if
  the server was restarted in the meantime. Whoever is removed also loses running file transfers
  through the server.
- **Restoring old backups:** Newer permissions, such as for webcams, are no longer missing
  afterwards.
- **Bots:** They connect again after errors of a proxy. An address without a port now means 9870,
  as in the client; bots that go through a proxy on port 443 need `:443` in their address.

## 0.1.23

- **Volumes stay:** How loud you set somebody else is now remembered, also after the connection
  was lost or the client was restarted.
- **Mute for me:** Right-click somebody and choose “Mute for me”, and you no longer hear them;
  everybody else still does. A crossed-out speaker shows next to their name, and this is
  remembered as well. Only the client changes; servers stay as they are.

## 0.1.22

- **Speak with priority:** Whoever may speak with priority holds the new megaphone button at the
  bottom, or a key of their own chosen in Settings → “Keys that work in every program”. While they
  do, everyone in the channel hears them, and all other voices and the sound of shared screens are
  turned down. Whispers stay as loud as they were. Even when everybody talks at once, the
  announcement gets through. In the web interface, the new permission “Speak with priority” can be
  given per channel; the groups Admin and Moderator have it from the update on. Server and client
  both need 0.1.22.

## 0.1.21

- **Processor, memory and network in the web interface:** The overview of the web interface now
  also shows, for the last hour, how busy the processor is (the server and the whole machine), how
  much memory the server holds, and how much goes through the network. Memory of the machine is
  shown above the charts. Only the server changes; clients stay as they are.
- **Grafana shows everything:** The Grafana dashboard that comes with the server now has panels for
  processor, memory and network, and shows every number the server measures, also those about
  shared screens.

## 0.1.20

- **Hear more people at once:** You now hear up to 12 people talking at the same time instead of 8.
  Settings → Voice → “Hearing others” lets you choose 8, 12 or 16. A change takes effect when you
  connect the next time.
- **The sound of a shared screen no longer pushes out a voice:** While you watch a screen with
  sound, it used to take the place of one person talking. It now has places of its own, up to 4
  screens at once. This needs the server and your client to be on 0.1.20.
- **Big channels on the server:** The server now forwards voice on several processor cores. On the
  test server, 100 people in one channel with 12 talking at once lose nothing.

## 0.1.19

- **Sharing with Intel graphics:** Sharing a screen with Intel graphics failed at once and fell back
  to the processor. Now Intel's encoder does the work, and the picture stays on the graphics card,
  as with NVIDIA.

## 0.1.18

- **Watching screens with the graphics card:** The screens of others are now unpacked and drawn by
  the graphics card. On a laptop with Intel graphics, watching took 1.5 to 3 % of the processor
  instead of 12 to 18 %, and the picture was smoother and sharper. Text also stays sharper when a
  screen is shown larger or smaller than it was sent. It follows the setting “Graphics card, if it
  can”; with “Processor only”, everything works as before.
- **Sharper screens:** When sharing, “Original size (up to 4K)” is now chosen at first, as making a
  screen smaller costs the most sharpness. Whoever chose a size before keeps it. Without a suitable
  graphics card, the processor may manage fewer pictures per second at that size.
- **Still pictures become sharp:** A screen that does not change, such as a page of text, now
  becomes clearly sharper within about a second when the processor encodes it.
- **Clearer errors:** If the graphics card fails to encode a screen, the log now says why.

## 0.1.17

- **Recognize admins:** Administrators now have a small golden shield next to their name, in the
  channel tree and in the web interface. Server and client both need the new version for this.
- **Icons for groups:** Groups can have a picture of their own, shown next to the names of their
  members. Click “Icon” under “Groups” in the web interface; searching, uploading and pasting work
  as for channels. If the admin group has its own picture, it replaces the shield.
- **Security:** After five wrong codes from the authenticator app, logging in to the account is
  blocked for 15 minutes, wherever the attempts come from. The audit log shows it.
- **Backups:** Downloading and restoring them now also needs the right to manage permissions,
  because the file contains all the secrets of the server.
- **Full servers:** One person alone can no longer take every place. The last quarter is for
  addresses with fewer than five connections, bots and accounts with a password. In return, more
  new people can join at once through the same router.
- **Files through the server:** The relay now only passes data between the clients, no longer to
  the internet.
- **Reverse proxy:** The server warns at the start if `--trusted-proxy` is missing.
- **Music bot:** The example only plays links if you allow it with `OPENSPEAK_MUSIC_LINKS=1`.
- **Firewall rule:** When installing for all users, the installer now only opens UDP.

## 0.1.16

- **Icons for channels:** Channels can now have a picture of their own, which everybody sees in the
  channel tree. Whoever may manage channels clicks “Icon” under “Channels” in the web interface and
  searches there for symbols, games and pictures, without an account. Your own pictures work too: as
  a file, or copied, for example from Google Images, and pasted with Ctrl+V. Server and client both
  need the new version for this.

## 0.1.15

- **Sharing the screen hardly slows anything down:** With a suitable graphics card, your picture now
  stays on it all the way from capturing to encoding. That takes load off the processor, especially
  next to a game, and gives more pictures per second. If your computer cannot do this, it works as
  before.
- **Smooth watching at 1440p:** Whoever watches a screen with 1440p and 60 FPS now gets to see almost
  every picture. Until now many computers could not keep up, and the picture stuttered every few
  seconds. The people watching need the new version for this.

## 0.1.14

- **Smoother screen sharing:** Whoever shares a screen with 1440p or 4K now sends far more pictures
  per second, especially next to a game. Until now the processor could not keep up with shrinking
  them to 1080p. Only the person sharing needs the new version for this.
- **Pictures per second in the connection status:** While you are sharing, it shows next to the
  bitrate how many pictures you are really sending.

## 0.1.12

- **Bitrate for screen sharing:** When sharing, you choose yourself how many Mbit/s are used to send
  your picture. More gives a sharper picture, less leaves more of your connection for games and
  voice. You cannot go higher than the server allows you.
- **Same text in every color scheme:** Black, night blue and teal now show text as large and as sharp
  as the normal look. You still set the text size in the settings.

## 0.1.11

- **Several admins:** You add more administrators under “Accounts” in the web interface: a new
  account with the group Admin. Everybody then has their own login.
- **Login with a code:** Under “My account” you can set up an authenticator app such as Aegis,
  Google Authenticator or Microsoft Authenticator. Logging in to the web interface then needs the
  code from your phone as well, after the password. If somebody loses their phone, another admin
  turns the app off for them under “Accounts”, or on the server with
  `openspeak-server account reset-two-factor <name>`.
- **Connection status:** The signal symbol at the bottom, next to the settings, shows in green,
  yellow or red how good the connection is. A click on it shows packet loss in both directions, the
  ping to the server and how much it varies, idle time, file transfers and, while they are running,
  screen and camera in kbit/s with the encoder in use, each with the course of the last minute. Only
  servers from this version on answer the ping.
- **Your own camera:** In the camera window you now see your picture the way the others see it, so
  it is also the right way round with “Mirror”.
- **Security (server):** Whoever floods the server with messages is disconnected. Logins and new
  profiles from the same address are limited. Only those who may manage the server can restore a
  backup.

## 0.1.10

- **New look:** The settings now offer black, night blue and teal (dark or light) under “Window”,
  with larger text, rounded buttons and a more spacious chat. The default is still “Native”, the
  look so far.
- **Wide window:** If you make the window wide, the chat is next to the channels instead of below.
- **Who is speaking** can be told by the bars from the logo.
- **Turn and mirror the webcam:** A right click on the camera button turns your picture to the right
  or left or mirrors it, even while the camera is on. Everybody sees it the way you set it. The same
  is in the settings; OpenSpeak remembers it.
- **For admins:** A server without a password is now allowed; guests can then always come in.
- **Security:** OpenSpeak shows the names of files and people as plain text everywhere. The server
  password only goes to the server you entered it for. If a link for a known server brings a
  different key, OpenSpeak now asks instead of simply accepting it. File names with hidden control
  characters, which can make an EXE look like a PDF, for example, are cleaned up when saving.

## 0.1.9

- **Webcams:** The button with the camera next to “Share screen” shows your webcam to the others in
  the channel. You choose which camera in the settings. Whoever has their camera on has a camera
  symbol next to their name; a click on it opens the window with the cameras.
- **Like in a meeting:** Whoever spoke last is shown large, the others small below, as many as fit. A
  click on a small camera keeps it large until you click it again or press Esc. Cameras that do not
  fit are not received at all.
- **Picture in picture:** If somebody with a camera shares their screen, the camera is in a corner of
  their screen. With a right click you choose the corner, “Large” or “Hide webcams”.
- **For admins:** The new permission “Show the webcam” starts with the same rules as “Share the
  screen”. Server and clients both need 0.1.9 for webcams.
- **Resolution and FPS:** Whoever is watching sees in the bar below the picture how large the
  pictures arrive and how many per second, for example “2560 × 1440 · 60 FPS”.
- **Fixed:** With a second stream, the bar with the volume and the mute button disappeared.

## 0.1.8

- **Back button:** The view with one large stream has “← Show all” at the top left. The button
  appears when you move the mouse and fades out again after two seconds.
- **What you are sharing:** Below the chat you now see which screen or window you are sharing, for
  example “You are sharing the window “Game”. Watching: Anna”.
- **Graphics card or processor** can be switched in the settings while sharing and takes effect at
  once. If the graphics card has failed, OpenSpeak tries it again after switching, instead of only
  after a restart.
- **Stutter with the graphics card:** Pictures that the graphics card finished late were sent
  together with the next one, and the viewers only saw one of them. Now every picture goes out by
  itself and with its own time.

## 0.1.7

- **Server names in the list:** The servers you used last are now in the list as “Name (address)”,
  even if you connected by IP. OpenSpeak takes the name from the server and keeps it up to date when
  the server is renamed. A name that you give to a favorite yourself still comes first.
- **Several screens:** A click on a stream shows it large, with the others small at the bottom in the
  middle. A click on a preview switches to it, Esc or the right-click menu shows all of them at the
  same size again. A double click on the large stream switches to full screen.

## 0.1.6

- **Always encrypted:** Everything between OpenSpeak and the server is now encrypted, without any
  settings. For this, the server issues itself a certificate when it starts for the first time.
- **Trust once:** When you connect for the first time, OpenSpeak asks whether you trust the server
  and shows its key. With a link from the web interface there is no question. If the key changes
  later, OpenSpeak warns you and does not connect.
- The settings “Encrypted connection” and “Choose certificate…” are gone.
- **Server:** The certificate is valid for ten years, renews itself and is part of the backup. Older
  clients are asked to update to 0.1.6.

## 0.1.5

- **Easier updates:** New versions arrive in the background. You install them right away, or with
  “Install when closing” when you close OpenSpeak. If you like, the settings make this happen always,
  without asking.
- **Without admin rights:** New installations are only for you by default, so Windows no longer asks
  when updating. Installing for all users is still possible.
- **Client too old:** If a server needs a newer version, OpenSpeak says so and offers the update
  right there.
- **“What is new?”** shows this list directly in OpenSpeak.
- The channel tree is indented less.

## 0.1.4

- **Join with a link:** A link such as `openspeak://chat.example.org` opens OpenSpeak and connects to
  the server. The web interface shows the right link in the overview.
- **Protection against flooding:** Whoever writes too many messages or changes the channel too often
  is slowed down for a moment. Admins set the limits in the web interface.
- **Server name:** Admins can rename the server in the web interface; everybody sees the new name at
  once.
- The installer no longer asks about the desktop shortcut when updating.

## 0.1.3

- **Screen sharing with the graphics card:** H.264 on NVIDIA, AMD or Intel takes load off the
  processor, especially while gaming. Without a suitable graphics card it works with VP9 as before.
- **Bandwidth per group and profile:** Admins decide how much a shared screen may use.

## 0.1.2

- **Sound when sharing the screen:** With “Share sound”, viewers hear the shared program or the whole
  computer, with a volume control for each screen.

## 0.1.1

- **Server list** with favorites on the start page.
- **Sounds** when connecting, disconnecting and when somebody comes or goes.
- **Keys** for microphone and sound that work in every program.
- **Size and text size** can be set.
- **Several screens** can be watched at once, side by side or in windows of their own.

## 0.1.0

- First version: voice, chat, screen sharing, files, profiles and the web interface.

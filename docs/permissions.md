# Accounts and permissions

Accounts are kept in the server's database, an SQLite file (`--database-url`). The
first start creates the account `admin` in the group *Admin* with a random password, shown once in
the console. It stays valid until somebody changes it, also where a log keeps the output. With
`--no-database`, nothing is stored, and everybody may join, speak, whisper, write, send files,
share their screen, turn on their webcam and create temporary channels.

## Who somebody is

- **People** come with a profile that the client creates at its first start: a name and a key,
  without a password. On their first visit the server lists them under *Accounts* with a
  fingerprint like `7F3A-91C2-4B5D-0E11`; the client shows the same in its settings
  while it is connected. Until an
  admin puts the profile into groups, it may do what everybody may do. If the server has a
  password, profiles need it as well.
- **Accounts with a password** are for the web interface, and for those who want to log in to
  it. The first admin is one.
- **Bots** are accounts that log in with a key instead of a password, see [bots.md](bots.md).
  Groups and rules apply to them as to everybody else; give a bot only what it needs.

The names of accounts with a password, of bots and of profiles in a group belong to them: nobody
else can use them, whatever the case, nor one that is only written with other characters that look
the same, like full-width letters or another kind of space. Other profiles may share a name; the
fingerprint tells them apart. Letters of other alphabets that happen to look alike are not noticed.

*Announcement* and *Server console* are what the client and the web interface call the server
itself, so no profile can take these names, in English or German. An account or a bot can be
called *Announcement*, but not *Server console*.

Whoever reinstalls Windows or changes computers without exporting the profile comes back as a
new profile. *Hand over* under *Accounts* gives the new profile the name, groups and bans of the
old one; the old key stops working.

Accounts belong to any number of groups. A new database has the groups *Admin* (everything) and
*Moderator* (manage channels, move, mute, kick, ban, read the audit log, speak with priority).

## What can be allowed

| Permission | Per channel | Allows |
|---|---|---|
| `join` | yes | Enter a channel |
| `speak` | yes | Be heard in the channel one is in |
| `whisper` | yes | Whisper to everyone in a channel. Server-wide it also covers single people |
| `write` | yes | Write to everyone in a channel. Server-wide it also covers private messages |
| `share_screen` | yes | Show the own screen to those in the same channel who want to see it |
| `webcam` | yes | Show the own webcam to those in the same channel who want to see it |
| `send_files` | yes | Offer files to the own channel. Server-wide it also covers single people |
| `priority_speaker` | yes | Speak with priority: while one holds the key for it, the others in the channel are turned down for those who hear it, and one is heard even when many talk at once |
| `manage_channels` | yes | Create, rename and delete channels |
| `move_users` | yes | Move others; needed in both channels, see below for private ones. Whoever moves themselves needs `join` as well |
| `create_temporary_channels` | | Create channels that disappear when empty |
| `kick` | | End somebody's connection |
| `ban` | | Keep somebody out, and lift bans |
| `manage_accounts` | | Create, disable and delete accounts, reset passwords |
| `manage_permissions` | | Groups, memberships, rules. Includes the ability to get any right, and makes an administrator |
| `view_audit_log` | | Read the audit log |
| `mute_users` | | Keep others from being heard, see below |
| `manage_server` | | Change the settings of the server. With `manage_permissions` also make and restore backups |

## How rules are combined

A rule allows or denies one permission. It is **for** everyone, a group or a single account, and
it is either **server-wide** or for one channel and its subchannels. To decide, the server takes
all rules for the person that are server-wide, for the channel in question or for one around it:

1. If any of them denies, the answer is no.
2. Otherwise, if any of them allows, the answer is yes.
3. Otherwise the answer is no.

The web interface shows the result for an account together with the rule that decides.

The order of rules does not matter, and neither does how specific they are: **a deny cannot be
overruled.** This keeps the answer to "why can't they do this?" short: look for a deny, then
for a missing allow.

**Administrators**, those with `manage_permissions`, are the one exception: they may join every
channel, whatever the rules there say. They could change those anyway.

**Restricted channels** are for some groups only. Being allowed to `join` further up is not enough
there: it takes a rule for the channel itself, which also opens what is in it. Everything else counts
as usual. So whoever is inside may speak and write like elsewhere, and one rule for each group is
enough. Whoever may whisper on the whole server may also whisper into the channel, but does not hear
what is said there. The first channel cannot be restricted, as everybody arrives there.

A restricted channel can also have a **password**, which lets in everybody else who knows it. Members
of the groups and administrators do not need it, and a deny for `join` keeps people out even if they
know it. It also opens what is in the channel, unless that is private or restricted itself. The
server remembers who has entered it until they disconnect or it changes. Whoever is inside when it
changes stays and needs the new one the next time. After 10 wrong passwords within a minute, an
address has to wait. Only those with `manage_permissions` can set one: with `manage_channels`,
moderators could let themselves into the channel of a group.

In the web interface, *Access* under *Channels* makes a channel open, restricted or private and
chooses the groups and the password. Single accounts can have a rule of their own under *Permissions*.
For programs it is `PUT /channels/{id}/access`, see [api.md](api.md).

**Private channels** do not need a deny either. Make the channel private under *Access* (in the API,
`inherit` is off then), and server-wide *allow* rules no longer count there; then allow `join`, `speak`,
`whisper`, `write`, `share_screen`, `webcam`, `send_files` and `priority_speaker` to those who should get in.
Denies still count. Two things are different there:

- For administrators, server-wide allow rules count in private channels as well. Without that they
  would get in, but could not speak.
- `move_users` counts for whoever may `join` the private channel, also if it is only allowed
  server-wide. So people who may move others may move them wherever they get in themselves, into the
  channel and out of it. The same goes for restricted channels. One with a password they get into once
  they have entered that; the web interface does not know of it. Whoever is moved needs neither.

**Subchannels** have the permissions of the channel around them, and rules of their own in
addition. Whoever may join a private or restricted channel may therefore join what is in it, and a
deny for a channel counts in all of its subchannels. A subchannel can be private or restricted
itself: then being allowed to join further up does not open it. Temporary channels have no rules of
their own, but whoever creates one may give it a password. Everybody else then needs that as well,
except for administrators, and can only move people there or away after entering it.

- Creating a channel inside another one needs `manage_channels` there, for a temporary one
  `create_temporary_channels` and `join`.
- Deleting a channel deletes its subchannels and needs `manage_channels` in all of them.
- Moving a channel changes who can get in, and therefore needs `manage_permissions`.
- Channels can be 5 levels deep. The first channel, where users arrive, stays on the top level.

Example: members only in a channel, but Bob may not speak anywhere:

| For | Where | Rule |
|---|---|---|
| *(channel with `inherit` off)* | | |
| group Members | the channel | allow `join`, allow `speak`, allow `write` |
| account Bob | server-wide | deny `speak`, deny `whisper` |

`speak` and `whisper` are separate: somebody who may not speak in a channel can still whisper from
there. To silence somebody completely, deny both. When whispering was added, existing rules for
`speak` were copied to `whisper`, and later to `share_screen` in the same way; rules for
`share_screen` were copied to `webcam` when webcams were added. Rules for `write`
were copied to `send_files` when files were added, and rules for `kick` to `priority_speaker` when
speaking with priority was added. Watching a screen or a webcam needs no permission of its own:
whoever is in the channel may.

Changes take effect at once. Losing `join` for the channel somebody is in moves them to the
first channel, losing `speak` silences them in the middle of a sentence, and
losing `share_screen` or `webcam` ends what they are sharing or showing. Users who were
moved somewhere by others may stay without having `join`. That includes the AFK channel, where
the server moves people who are away; it moves them back only if they may still join their
previous channel.

## Protection against taking over

- Kicking, banning, muting, moving, disabling or deleting somebody needs every server-wide
  permission that person has. Resetting a password, giving a bot a new key and handing an account
  over to another profile need their permissions in all channels as well.
- Creating an account in a group needs `manage_permissions`, not only `manage_accounts`.
- Backups need `manage_server` and `manage_permissions`: they hold the secrets of every account,
  and restoring one replaces all permissions. For the same reason, downloading and restoring one asks for
  the password again, and for a code if the account has an authenticator app.
- A change after which nobody could manage permissions any more is refused. Only accounts with a
  password count, as profiles and bots do not get into the web interface.
- An address may fail to log in 10 times a minute. After 20 wrong passwords for one account within
  15 minutes, from whatever addresses, each address has only 3 attempts at that account in that
  time, and a whole network of IPv6 (/48) has 24. Addresses the account has logged in from since the
  server started are exempt, and one that has not tried yet still gets its attempts, so nobody can
  lock the owner out from elsewhere.
- The log of the server names the address of every failed login, and that of whoever connects or
  logs in to the web interface.
- Whoever has access to the server machine can always repair things with
  `openspeak-server account`.

## Muting

`mute_users` keeps somebody from being heard, whatever they do, until they are allowed to speak
again. The server keeps it with the profile or account, so it still holds after they connect again
and after a restart. Everybody sees it in the voice client and on the *Server* page of the web
interface. It can be lifted while the person is connected.

Like a ban, it does not hold somebody who comes back with a new profile.

## Bans

A ban holds the profile or account, whatever name the person uses, and nobody else at the same
address. It does not hold somebody who comes back with a new profile, which anybody can make. On
servers that should not allow that, give the rights to speak and write only to groups, and put
people into them.

Behind a reverse proxy, set `--trusted-proxy`, so that the audit log shows the real addresses and
limits count for each of them.

## Audit log

Every change to accounts, groups, rules, channels and bans is recorded in the same transaction
that makes it, together with who did it: if it cannot be recorded, it does not happen. Kicks,
moving others and logins to the web interface are recorded as well, temporary channels and changing
the channel oneself are not. Entries contain the addresses of banned people, those of logins to the
web interface, and the one wrong codes of an authenticator app came from, but never passwords, bot
keys or their hashes. They are kept until somebody deletes them
from the table `audit_log`.

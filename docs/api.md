# HTTP API, version 1

For administration; the web interface uses nothing else. It is on the same port as the voice
server's signaling, below `/api/v1`, and needs a database. What an account may do is described in
[permissions.md](permissions.md).

Requests and answers are JSON. Log in to get a token, and send it with every other request:

```sh
curl -H 'Content-Type: application/json' -d '{"name": "Alice", "password": "..."}' \
    https://voice.example.org:9870/api/v1/login
curl -H 'Authorization: Bearer <token>' https://voice.example.org:9870/api/v1/me
```

A server with a certificate of its own is not trusted by `curl`. Give it the key instead, which the
server logs as "certificate key", with `-` replaced by `+`, `_` by `/`, and a `=` at the end:

```sh
curl --insecure --pinnedpubkey 'sha256//<key>' https://voice.example.org:9870/api/v1/me
```

`--insecure` alone would send the password to whoever answers.

Tokens are valid for 12 hours, until the password or the authenticator app changes, or the
server restarts. The body of a request has to arrive within 15 seconds, except for `/restore`.

From other computers, the API only takes `https`. A request over `http` gets status 400 and is not
sent on, as the password or token in it was already readable for others on the way.

With `--admin-from`, the API only answers this machine and the addresses given there, others get status 403
and `permission_denied`. `/messages` is open to bots everywhere.

| Request | Body | Permission |
|---|---|---|
| `POST /login` | `name`, `password`, `code` (for accounts with an authenticator app) | |
| `DELETE /login` | | |
| `GET /me` | | |
| `GET /status` | | |
| `GET /stats` | | Logged in |
| `PUT /me/password` | `old_password`, `password` | |
| `POST /me/two-factor` | | |
| `PUT /me/two-factor` | `password`, `secret`, `code` | |
| `DELETE /me/two-factor` | `password`, `code` | |
| `GET /accounts` | | `manage_accounts` or `manage_permissions` |
| `POST /bots` | `name`, `groups` (optional) | `manage_accounts`; with groups also `manage_permissions` |
| `POST /bots/{id}/key` | | `manage_accounts` |
| `POST /messages` | `channel_id` or `session_id`, `text` | A bot's key, see below |
| `POST /accounts` | `name`, `password`, `groups` (optional) | `manage_accounts`; with groups also `manage_permissions` |
| `PATCH /accounts/{id}` | `password` (not of the own account, see `PUT /me/password`) or `disabled` | `manage_accounts` |
| `DELETE /accounts/{id}` | | `manage_accounts`; for a banned account also `ban` |
| `GET /accounts/{id}/permissions?channel_id={id}` | | `manage_permissions` |
| `PUT`, `DELETE /accounts/{id}/groups/{group}` | | `manage_permissions` |
| `POST /accounts/{id}/hand-over` | `profile_id` | `manage_accounts`; if one of them is banned also `ban` |
| `DELETE /accounts/{id}/two-factor` | | `manage_accounts`, and every right the account has |
| `PUT /accounts/{id}/screen-limit` | `screen_kbps` (500 to 50000, or null to remove it) | `manage_server` |
| `GET /server` | | Logged in |
| `PATCH /server` | `name` (1 to 32 characters), `max_users` (1 to 10000), `max_screen_kbps` (500 to 50000), `message_rate` or `channel_rate` (`{"count": 0 to 1000, "seconds": 1 to 3600}`, a count of 0 for no limit), `password` (4 to 128 characters, or empty for none), `web_client` (true or false), one at a time | `manage_server` |
| `POST /announcements` | `text` | `manage_server` |
| `POST /backup` | `password`, `code` (for accounts with an authenticator app) | `manage_server` and `manage_permissions` |
| `POST /restore` | `password`, `code`, `backup` as `POST /backup` gives it | `manage_server` and `manage_permissions` |
| `POST /sessions/{id}/move` | `channel_id` | `move_users` where they are and where they go |
| `POST /sessions/{id}/kick` | `reason` (optional) | `kick` |
| `POST /sessions/{id}/ban` | `reason`, `minutes` (both optional) | `ban` |
| `PUT /sessions/{id}/mute` | `muted` | `mute_users` |
| `GET /groups` | | `manage_accounts` or `manage_permissions` |
| `POST /groups` | `name` | `manage_permissions` |
| `PATCH /groups/{id}` | `name` | `manage_permissions` |
| `DELETE /groups/{id}` | | `manage_permissions` |
| `PUT /groups/{id}/screen-limit` | `screen_kbps` (500 to 50000, or null to remove it) | `manage_server` |
| `PUT /groups/{id}/icon` | `png`, as for channels | `manage_permissions` |
| `DELETE /groups/{id}/icon` | | `manage_permissions` |
| `GET /channels` | | |
| `POST /channels` | `name`, `parent_id` (optional) | `manage_channels`, for a subchannel in the one around it |
| `PATCH /channels/{id}` | `name` | `manage_channels` in the channel |
| `PATCH /channels/{id}` | `inherit`: false for a private channel, true for an open one | `manage_permissions` |
| `PUT /channels/{id}/access` | `access`: `open`, `restricted` or `private`; only for `restricted`: `groups` (ids) and `password` | `manage_permissions` |
| `PATCH /channels/{id}` | `afk`: where people who are away go, instead of the previous channel | `manage_channels` in the channel and in the previous one |
| `PATCH /channels/{id}` | `parent_id`, null for the top level | `manage_permissions` |
| `PUT /channels/{id}/icon` | `png`: 64 x 64 pixels, at most 32 KB, in Base64 | `manage_channels` in the channel |
| `DELETE /channels/{id}/icon` | | `manage_channels` in the channel |
| `GET /icons/{hash}` | | nothing, not even a login: only who was told the hash can ask |
| `GET /icon-search?q=` | | `manage_channels` in any channel, or `manage_permissions` |
| `GET /icon-search/picture?url=` | | `manage_channels` in any channel, or `manage_permissions` |
| `DELETE /channels/{id}` | | `manage_channels` in the channel and all of its subchannels |
| `GET /rules` | | `manage_permissions` |
| `PUT /rules` | `subject`, `channel_id`, `permission`, `allow` | `manage_permissions` |
| `GET /bans` | | `ban` |
| `POST /bans` | `account_id`, `reason`, `minutes` (the last two optional) | `ban` |
| `DELETE /bans/{id}` | | `ban` |
| `GET /audit?before={id}&limit={n}` | | `view_audit_log` |

- `PATCH` changes one field per request.
- A rule's `subject` is `{"kind": "everyone"}`, `{"kind": "group", "id": 1}` or
  `{"kind": "account", "id": 1}`. `channel_id` is null for server-wide rules. `allow` is true,
  false, or null to remove the rule. All fields have to be present.
- `icon` of a channel or group is the SHA-256 of its picture, for `/icons/{hash}`, or null.
- `/icon-search` asks three services that need neither an account nor a key: Iconify for `symbols`
  (`title`, `svg`), the Steam store for `games` and Wikimedia Commons for `pictures` (both `title`,
  `url`). A list is null if its service does not answer. Only what was searched for goes there, from
  the server. `/icon-search/picture` loads a `url` from the results, and nothing from elsewhere.
  With `--no-icon-search` both answer `unavailable`. `GET /server` says with `icon_search` whether
  the search is there.
- `/channels` does not list temporary channels, as they are not stored. `manageable` tells whether
  one has `manage_channels` there.
- `/channels/{id}/access` with `restricted` lets in exactly the `groups` given, administrators, and
  single accounts with a rule of their own. Rules to `join` this channel that everybody or other
  groups have are removed, and those that deny it to one of the `groups`. Without `groups`, only
  administrators and those accounts get in. `/channels` shows it as `restricted`, private channels as
  `inherit` false.
- With a `password` of 4 to 128 characters, all others get into a restricted channel who know it.
  Empty takes it away, and without the field it stays as it is. Any other `access` removes it. The
  server keeps only a hash and never tells it; `/channels` says with `password` whether there is one.
  Whoever is inside when a password is set or changed stays, and needs it the next time.
- `/sessions/{id}/move` does not know which passwords somebody has entered in the voice client. It
  moves people only into channels one gets into without.
- Backups have `openspeak_backup` 2 if a channel is restricted, otherwise 1. Servers before 0.1.34
  refuse 2, as they would open those channels to everybody.
- `/status` tells who is connected and in which channel, including temporary ones, and with
  `web_client` whether people can join in the browser.
- `/stats` tells the load of the server in the last hour: `samples`, oldest first, and the `interval`
  between them in seconds.
- `/accounts` lists people and bots, told apart by `bot`. Bots are deleted, disabled and put into
  groups like other accounts, but have no password. Profiles have a `fingerprint` and
  `last_seen` (seconds since 1970) and no password; both are null for the others.
- `hand-over` gives the profile `profile_id` the account `{id}`, which must be a profile as well:
  its key replaces the old one, and its own account is deleted. Whoever is connected with either is
  disconnected.
- `POST /bots` answers `{"id": 1, "key": "osbot_…"}`, and `/bots/{id}/key` a new `{"key"}`. The
  server keeps only a fingerprint of the key, so it cannot be shown again. A new key ends the old
  one at once, and disconnects the bot.
- `/accounts/{id}/permissions` lists for every permission whether it is `allowed` and the `rule`
  that decides, or null if there is none. Without `channel_id` it is about the whole server.
- `POST /announcements` sends a text to everybody who is connected, whatever channel they are in,
  except bots, and answers `{"people": 3}`: how many got it. The audit log says who sent one, not
  what it said.
- The `password` of the server is what guests need to get in. Set here, it counts instead of
  the one given at the start from then on, also after a restart, and also if it was removed here.
  The server keeps only a hash; `GET /server` says with `password` whether one is needed. Whoever is
  connected stays.
- `web_client` decides whether people can join in the browser, at `/talk/`. If it is false, the server also
  refuses voice clients that are web pages: those whose WebSocket names an `Origin`, as every browser does.
  Whoever is connected stays. `GET /server` says null if that was turned off when the server started; then it
  cannot be changed.
- `GET /server` answers `name`, `max_users` and `max_screen_kbps`, which is 0 if screens were
  turned off when the server started; then it cannot be changed either. `message_rate` limits
  text messages and offered files together, `channel_rate` how often somebody changes the
  channel themselves; moving others is not limited. Both allow `count` at once, then one more
  each time `seconds / count` have passed. Without a setting, 10 in 10 and 5 in 30 seconds.
  Creating a temporary channel counts as changing the channel. Beyond these, fixed limits
  disconnect a client that sends more than 200 messages of any kind in 10 seconds, or tells
  everybody about more than 20 changes (muted, away, sharing, camera) in 10 seconds. Each
  address may log in 30 times a minute and bring 100 new profiles an hour; this computer is not
  limited. The last quarter of the places is only for addresses with fewer than 5 connections,
  bots, and accounts with a password. The limits for messages and changes are for each person,
  however often they are connected, and connecting again does not start them anew. One person
  may be connected 5 times at once with different names (`--max-per-person`), and
  `--max-per-address` sets a limit for each address, which there is none without it.
- `screen-limit` lets the screens of an account or of a group's members use something else than
  `max_screen_kbps`. An account's own limit comes first, then the highest of its groups, then the
  server's. `GET /accounts` and `GET /groups` show it as `screen_kbps`, null if there is none.
  It applies at once, also to screens being shared, and each client is told its own limit.
- `/backup` and `/restore` want the password of the account again, and a code that was not used yet if
  it has an authenticator app: a token alone must not be enough for all secrets. Until 0.1.39, a backup was
  downloaded with `GET /backup`, and `/restore` took the backup itself as its body.
- `/backup` answers with a file to save (`Content-Disposition`), with everything the database
  keeps. `/restore` replaces all of it with the backup, after saving the state before next to the
  database, in a file only the server's user can read, and answers `{"saved_as": "openspeak-before-restore-….json"}`. It refuses a backup
  that is damaged, or has no channel or nobody with every permission, and changes nothing then.
  Afterwards every login, including the one that restored, has ended, and everybody connected
  is disconnected. Permissions that did not exist yet when the backup was made get the rules they
  got when the server was updated.
- Accounts with a password can add a code from an authenticator app (TOTP: SHA-1, 6 digits,
  30 seconds) as a second step. `POST /me/two-factor` answers a new `secret` (Base32), its
  `otpauth://` `uri` and `qr`, the QR code of the URI as rows of booleans (true is dark) without
  the white border. Nothing is stored until `PUT /me/two-factor` confirms it with a code from
  the app and the password. Then `POST /login` without `code` answers 401 with
  `two_factor_required`; each code works once, also the one that confirmed the app. After 5 wrong codes, from whatever addresses,
  the account takes none for 15 minutes (`too_many_attempts`), which the audit log shows. Turning it on or off ends all logins of the
  account, as a new password does, also those to the voice server with the password. `DELETE /accounts/{id}/two-factor` turns it off for somebody who lost their phone,
  not for oneself; on the server machine, `openspeak-server account reset-two-factor <name>`
  does the same. With an app, the account can no longer connect with its password in the
  voice client, which cannot ask for the code; profiles are not affected. `GET /me` and
  `GET /accounts` show `two_factor`. Backups include the secret.
- The audit log comes newest first, at most 200 entries at a time. Pass the last `id` as
  `before` to get older ones. Times are seconds since 1970.

## Messages from scripts

`POST /messages` is for a bot that is not connected, such as a build server reporting a deploy.
It is authorized with the key instead of a token, and needs `write` in the channel:

```sh
curl -H 'Authorization: Bot osbot_…' -H 'Content-Type: application/json' \
    -d '{"channel_id": 1, "text": "Deployed"}' https://voice.example.org:9870/api/v1/messages
```

The message comes from the bot's name, also while it is not connected; see
[protocol.md](protocol.md#bots). It answers 204. The limit is that of messages over the
WebSocket, `message_rate` of the server, and 429 is the answer to more. Wrong keys count as failed logins.

Creating something answers 201 and `{"id": 1}`, other changes 204. Errors look like this, with
the codes of [protocol.md](protocol.md):

```json
{"error": {"code": "permission_denied", "message": "you are not allowed to do this"}}
```

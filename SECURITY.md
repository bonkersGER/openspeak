# Security

## Reporting a security hole

Please do not open a public issue for it, as everybody who runs a server would be at risk before
there is a correction. Report it in private instead: on GitHub, open the "Security" tab of this
repository and choose
["Report a vulnerability"](https://github.com/bonkersGER/openspeak/security/advisories/new). Only
you and the people who look after OpenSpeak can read it. You need an account at GitHub for that.

It helps to know:

- the version, and whether it is about the server, its web interface, the client, the installer or
  the bot library
- what somebody can do with it, and what they need for that: only the address of the server, a
  guest's connection, an account, or rights on it
- the steps to see it happen, as small as possible, on a server of your own
- how the server runs, if that matters: with Docker or without, behind a proxy, with its own
  certificate or one of an authority

Please leave passwords, keys, backups and the names of other people out of the report. Try things
only on servers that are yours, or whose owner agrees.

## Which versions get corrections

Only the newest [release](https://github.com/bonkersGER/openspeak/releases/latest). There are no
corrections for older ones, so please update. Old and new versions of server and client work
together, so they need not be updated at the same moment.

## Known limits

Some things are meant to be the way they are, or are known and written down:

- Anyone who reaches a server can join as a guest, unless it has a password.
- The server can hear and see everything it forwards.
- The installer is not signed yet.

See [Server options](README.md#server-options) and the
[known limits](docs/roadmap.md#known-limits-of-the-current-state) in the roadmap.

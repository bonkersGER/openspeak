// Texts of the server appear in the web interface, which translates them by the English words. A
// text that is changed or new there would otherwise show up in English without anybody noticing.

import { readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { expect, test } from "@playwright/test";

const root = resolve(import.meta.dirname, "../..");
const read = (path: string) => readFileSync(join(root, path), "utf8").replaceAll("\r\n", "\n");
const code = (path: string) => read(`server/crates/server/src/${path}`).split("#[cfg(test)]")[0]!;

// Only for the voice client, which has words of its own for them, or for programs.
const elsewhere = [
  "a file goes either to a channel or to a person",
  "a message goes either to a channel or to a person",
  "change your own password with the old one, at /me/password",
  "empty files are not sent",
  "enter the password of this channel before you move people there or away",
  "file names have 1 to 255 characters",
  "files cannot be sent on this server",
  "invalid secret",
  "nicknames have 1 to 32 printable characters",
  "no random numbers",
  "only restricted channels are opened for groups",
  "only restricted channels have a password",
  "only temporary channels are created with a password",
  "one of name, max_users, max_screen_kbps, message_rate, channel_rate, password and web_client, and only one",
  'send the key as \\"Authorization: Bot <key>\\"',
  "temporary channels cannot have subchannels",
  "the bot's key was renewed",
  "the icon is not Base64",
  "the last places are not for addresses with many connections",
  "the limit for everyone is the server's",
  "the password or the authenticator app of this account has changed",
  "the profile is not valid",
  "you have accepted this file too often, wait a moment",
  "you have connected again, maybe on another computer",
  "the server is full",
  "this channel needs a password",
  "this account needs a code from an authenticator app; connect with a profile instead",
  "this file is not offered any more",
  "this id marks speaking with priority",
  "this login was made for another server; somebody may be in between",
  "this is too many to whisper to",
  "this name belongs to somebody else here, choose another one",
  "this nickname is already in use",
  "this profile was handed over to another computer",
  "this screen is not shared here any more",
  "this signal is too large",
  "too many are connected from your address already",
  "too many changes in a short time, disconnected",
  "too many logins, wait a minute",
  "too many new profiles from this address, try again later",
  "too many screens at once",
  "too many wrong passwords, wait a minute",
  "turn off your own with a code, at /me/two-factor",
  "unknown bot key",
  "wrong password for this channel",
  "wrong server password",
  "you are not in this channel any more",
  "you are changing channels too quickly, wait a moment",
  "you are connected too many times already, with other names",
  "you are writing too quickly, wait a moment",
];

test("every text of the server has a German one", () => {
  const files = ["access", "api", "hub", "icon_search", "password", "refusal", "server", "store", "store/queries",
    "text", "two_factor"];
  const texts = new Set<string>();
  for (const file of files) {
    // Broken lines go on at the first letter.
    const source = code(`${file}.rs`).replace(/\\\n\s*/g, "");
    for (const [, text] of source.matchAll(
      /(?:refuse\(\s*ErrorCode::\w+,\s*|invalid\(\s*|message(?::| =)\s*)"((?:[^"\\]|\\.)+)"/g,
    )) texts.add(text!);
  }
  expect(texts.size).toBeGreaterThan(50);
  const table = read("web/src/i18n.ts");
  const missing = [...texts].filter((t) => !elsewhere.includes(t) && !table.includes(JSON.stringify(t)));
  expect(missing).toEqual([]);
});

test("the audit log names every action", () => {
  const changes = /pub enum Change \{\n(.*?)\n\}/s.exec(code("store.rs"))![1]!;
  const actions = [...changes.matchAll(/^    ([A-Z]\w+)/gm)].map(([, name]) =>
    name!.replace(/(?<=.)[A-Z]/g, (c) => `_${c}`).toLowerCase());
  expect(actions.length).toBeGreaterThan(20);
  const page = read("web/src/pages/audit.tsx");
  expect(actions.filter((a) => !new RegExp(`\\b${a}:`).test(page))).toEqual([]);
});

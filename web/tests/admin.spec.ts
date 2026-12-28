// Operates the web interface of a real server in a real browser. Needs the server built in
// release mode after the web interface; `scripts/build-web.ps1 -Test` takes care of that. The
// server keeps its data in an SQLite file of its own. With OPENSPEAK_SCREENSHOTS=<folder>,
// it also saves pictures.

import { type ChildProcess, execFileSync, spawn } from "node:child_process";
import { createHash, createHmac, generateKeyPairSync, sign } from "node:crypto";
import { mkdtempSync, readdirSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { createServer } from "node:net";
import { join, resolve } from "node:path";
import { type Page, expect, test } from "@playwright/test";

const root = resolve(import.meta.dirname, "../..");
const exe = process.platform === "win32" ? ".exe" : "";
const program =
  process.env.OPENSPEAK_SERVER ?? join(root, `server/target/release/openspeak-server${exe}`);
const password = "correct horse";

let server: ChildProcess;
let address: string;
// Where the server keeps its database, and the state before a restore next to it.
let folder: string;
let databaseUrl: string;

const account = (...args: string[]) =>
  execFileSync(program, ["--database-url", databaseUrl, "account", "add", ...args], {
    input: `${password}\n`,
  });

test.beforeAll(async () => {
  folder = mkdtempSync(join(tmpdir(), "openspeak-web-"));
  databaseUrl = `sqlite://${folder.replaceAll("\\", "/")}/test.db`;
  account("Chef", "--group", "Admin");
  account("Mod", "--group", "Moderator");
  const port = await new Promise<number>((done) => {
    const probe = createServer().listen(0, "127.0.0.1", () => {
      const { port } = probe.address() as { port: number };
      probe.close(() => done(port));
    });
  });
  address = `http://127.0.0.1:${port}/`;
  const args = ["--listen", `127.0.0.1:${port}`, "--media-port", "0", "--file-port", "0", "--name", "Test <b>server</b>",
    "--stats-interval", "0.5"];
  server = spawn(program, ["--database-url", databaseUrl, ...args], { stdio: "ignore", cwd: folder });
  await expect.poll(() => fetch(`${address}healthz`).then((r) => r.ok, () => false)).toBe(true);
});

test.afterAll(async () => {
  if (server && server.exitCode === null) {
    const exited = new Promise((done) => server.once("exit", done));
    server.kill();
    await exited;
  }
  if (folder) rmSync(folder, { recursive: true, force: true, maxRetries: 5 });
});

// Anything the browser complains about is a bug, such as code the security policy refuses.
test.beforeEach(({ page }) => {
  page.on("pageerror", (e) => expect.soft(e.message, "error in the page").toBe(""));
  page.on("console", (m) => {
    // Refused requests are part of the tests.
    if (m.type() === "error" && !m.text().startsWith("Failed to load resource"))
      expect.soft(m.text(), "error in the console").toBe("");
  });
});

async function picture(page: Page, name: string) {
  const folder = process.env.OPENSPEAK_SCREENSHOTS;
  if (folder) await page.screenshot({ path: join(folder, `${name}.png`), fullPage: true });
}

async function login(page: Page, name: string, secret = password) {
  await page.goto(`${address}admin/`);
  await page.getByLabel("Account").fill(name);
  await page.getByLabel("Password").fill(secret);
  await page.getByRole("button", { name: "Log in" }).click();
}

/// Somebody in the voice client, as far as the web interface can tell. Logs in with a profile: a
/// key that signs the server's challenge.
async function person(nickname: string) {
  const socket = new WebSocket(`${address.replace("http", "ws")}ws`);
  const say = (type: string, data: object) => socket.send(JSON.stringify({ v: 2, type, data }));
  const next = () => new Promise<{ type: string; data: Record<string, unknown> }>((done) =>
    socket.addEventListener("message", (e) => done(JSON.parse(String(e.data))), { once: true }));
  const challenge = (await next()).data as { nonce: string; server_id: string };
  const profile = generateKeyPairSync("ed25519");
  const publicKey = profile.publicKey.export({ format: "der", type: "spki" }).subarray(-32);
  const signed = `openspeak login v1\n${challenge.nonce}\n${challenge.server_id}`;
  const identity = {
    public_key: publicKey.toString("base64"),
    signature: sign(null, Buffer.from(signed), profile.privateKey).toString("base64"),
  };
  const fingerprint = createHash("sha256").update(publicKey).digest("hex").slice(0, 16).toUpperCase()
    .match(/.{4}/g)!.join("-");
  say("hello", { nickname, identity });
  const welcome = await next();
  expect(welcome.type).toBe("welcome");
  return { socket, say, fingerprint, next };
}

const row = (page: Page, name: string) =>
  page.getByRole("row").filter({ has: page.getByRole("rowheader", { name, exact: true }) });
const open = (page: Page, name: string) =>
  page.getByRole("navigation").getByRole("link", { name, exact: true }).click();
const heading = (page: Page, name: string) =>
  expect(page.getByRole("heading", { level: 1, name })).toBeVisible();

test("an administrator sets up accounts, channels and permissions", async ({ page }) => {
  await login(page, "Chef", "wrong password");
  await expect(page.getByRole("alert")).toContainText("Wrong account name or password.");
  await picture(page, "1-login");
  await login(page, "Chef");
  // Text of users is never treated as HTML.
  await heading(page, "Test <b>server</b>");
  await expect(page).toHaveTitle("Overview – OpenSpeak");

  await open(page, "Groups");
  await page.getByRole("button", { name: "New group" }).click();
  await page.getByRole("dialog").getByLabel("Name").fill("Friends");
  await page.getByRole("button", { name: "Create" }).click();
  await expect(row(page, "Friends")).toBeVisible();

  await open(page, "Accounts");
  await page.getByRole("button", { name: "New account" }).click();
  const dialog = page.getByRole("dialog");
  await dialog.getByLabel("Name").fill("chef");
  await dialog.getByLabel("Password").fill(password);
  await dialog.getByRole("button", { name: "Create" }).click();
  await expect(dialog.getByRole("alert")).toContainText("This name is already in use.");
  await dialog.getByLabel("Name").fill("<img src=x onerror=alert(1)>");
  await dialog.getByLabel("Friends").check();
  await picture(page, "3-new-account");
  await dialog.getByRole("button", { name: "Create" }).click();
  await expect(row(page, "<img src=x onerror=alert(1)>")).toContainText("Friends");

  await page.getByRole("button", { name: "New account" }).click();
  await dialog.getByLabel("Name").fill("Anna");
  await dialog.getByLabel("Password").fill(password);
  await dialog.getByRole("button", { name: "Create" }).click();
  await row(page, "Anna").getByRole("button", { name: "Change groups" }).click();
  await dialog.getByLabel("Friends").check();
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(row(page, "Anna")).toContainText("Friends");
  await picture(page, "4-accounts");

  // Another administrator makes a group and puts Anna into it. Here, changing her groups does
  // not offer it yet, and so must not take it away either.
  const vip = await page.evaluate(async () => {
    const call = async (method: string, path: string, body?: unknown) => {
      const answer = await fetch(`/api/v1${path}`, {
        method,
        headers: {
          Authorization: `Bearer ${sessionStorage.getItem("openspeak-token")}`,
          "Content-Type": "application/json",
        },
        body: body === undefined ? undefined : JSON.stringify(body),
      });
      const text = await answer.text();
      return text ? JSON.parse(text) : null;
    };
    const { id } = await call("POST", "/groups", { name: "VIP" });
    const anna = (await call("GET", "/accounts")).find((a: { name: string }) => a.name === "Anna");
    await call("PUT", `/accounts/${anna.id}/groups/${id}`);
    return id as number;
  });
  await row(page, "Anna").getByRole("button", { name: "Screen limit" }).click();
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(dialog).toBeHidden();
  await row(page, "Anna").getByRole("button", { name: "Change groups" }).click();
  await expect(dialog.getByLabel("VIP")).toHaveCount(0);
  await dialog.getByLabel("Friends").uncheck();
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(row(page, "Anna")).toContainText("VIP");
  await expect(row(page, "Anna")).not.toContainText("Friends");
  // Now it is known here, and can be taken away.
  await row(page, "Anna").getByRole("button", { name: "Change groups" }).click();
  await dialog.getByLabel("VIP").uncheck();
  await dialog.getByLabel("Friends").check();
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(row(page, "Anna")).not.toContainText("VIP");
  await expect(row(page, "Anna")).toContainText("Friends");
  await page.evaluate(async (id) => {
    await fetch(`/api/v1/groups/${id}`, {
      method: "DELETE",
      headers: { Authorization: `Bearer ${sessionStorage.getItem("openspeak-token")}` },
    });
  }, vip);

  // Shared screens of a person or a group may use more or less than the server allows.
  await expect(row(page, "Anna")).toContainText("Default");
  await row(page, "Anna").getByRole("button", { name: "Screen limit" }).click();
  await dialog.getByLabel("Most a shared screen may use (Mbit/s)").fill("100");
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(dialog).toBeVisible(); // The browser refuses more than 50.
  await dialog.getByLabel("Most a shared screen may use (Mbit/s)").fill("4");
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(row(page, "Anna")).toContainText("4 Mbit/s");
  await open(page, "Groups");
  await row(page, "Friends").getByRole("button", { name: "Screen limit" }).click();
  await dialog.getByLabel("Most a shared screen may use (Mbit/s)").fill("25");
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(row(page, "Friends")).toContainText("25 Mbit/s");
  await open(page, "Accounts");
  await row(page, "Anna").getByRole("button", { name: "Screen limit" }).click();
  await expect(dialog.getByLabel("Most a shared screen may use (Mbit/s)")).toHaveValue("4");
  await dialog.getByLabel("Most a shared screen may use (Mbit/s)").fill("");
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(row(page, "Anna")).toContainText("Default");

  // Nobody locks themselves out.
  await expect(row(page, "Anna").getByRole("button", { name: "Disable" })).toBeVisible();
  await expect(row(page, "Chef").getByRole("button", { name: "Disable" })).toHaveCount(0);

  // Subchannels take over what applies to the channel around them, here a private one that
  // is opened for a group.
  await open(page, "Channels");
  await row(page, "Talk").getByRole("button", { name: "New subchannel" }).click();
  await dialog.getByLabel("Name").fill("Inner");
  await dialog.getByRole("button", { name: "Create" }).click();
  await expect(row(page, "Inner")).toContainText("Permissions of Talk apply");
  await page.getByRole("button", { name: "New channel" }).click();
  await dialog.getByLabel("Name").fill("Loose");
  await dialog.getByRole("button", { name: "Create" }).click();
  await row(page, "Loose").getByRole("button", { name: "Move" }).click();
  await dialog.getByLabel("Into").selectOption({ label: "\u2003Inner" });
  await picture(page, "5-move");
  await dialog.getByRole("button", { name: "Move" }).click();
  await expect(row(page, "Loose")).toContainText("Permissions of Talk / Inner apply");
  await row(page, "Talk").getByRole("button", { name: "Move" }).click();
  await expect(dialog.getByLabel("Into").getByRole("option")).toHaveText(["Top level", "Lobby", "AFK"]);
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await picture(page, "5-channels");
  // People who are away go to one channel, which can be another one.
  const away = page.getByRole("row").filter({ hasText: "People who are away go here" });
  await expect(away.getByRole("rowheader")).toContainText("AFK");
  await row(page, "Loose").getByRole("button", { name: "Use for people who are away" }).click();
  await expect(away.getByRole("rowheader")).toContainText("Loose");
  await expect(away).toHaveCount(1);
  await away.getByRole("button", { name: "Delete" }).click();
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(row(page, "Loose")).toHaveCount(0);
  await row(page, "Talk").getByRole("button", { name: "Access" }).click();
  await expect(dialog.getByLabel("Open:")).toBeChecked();
  await dialog.getByLabel("Private:").check();
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(row(page, "Talk")).toContainText("Private");
  // Administrators still get in and can change it.
  for (const name of ["Talk", "Inner"])
    await expect(row(page, name).getByRole("button", { name: "Rename" })).toBeVisible();
  await row(page, "Talk").getByRole("link", { name: "Permissions" }).click();
  await expect(page.getByLabel("Where")).toHaveValue("2");
  await page.getByLabel("Who").selectOption({ label: "Anna" });
  const join = page.getByRole("table").first().getByRole("row", { name: "Join channels" });
  await expect(join).toContainText("Not allowed");
  await expect(join).toContainText("no rule allows it");
  await page.getByLabel("Who").selectOption({ label: "Friends" });
  await join.getByLabel("Allow", { exact: true }).click();
  await expect(join.getByLabel("Allow", { exact: true })).toBeChecked();
  await page.getByLabel("Who").selectOption({ label: "Anna" });
  await expect(join).toContainText("through Friends, Talk");
  await join.getByLabel("Deny").click();
  await expect(join).toContainText("through Anna, Talk");
  await expect(join).toContainText("Not allowed");
  await picture(page, "6-permissions");

  await open(page, "Accounts");
  await row(page, "Anna").getByRole("button", { name: "Ban" }).click();
  await dialog.getByLabel("Reason").fill("too loud");
  await dialog.getByRole("button", { name: "Ban" }).click();
  await open(page, "Bans");
  await expect(row(page, "Anna")).toContainText("too loud");
  await row(page, "Anna").getByRole("button", { name: "Lift ban" }).click();
  await expect(page.getByText("Nobody is banned.")).toBeVisible();

  await open(page, "Audit log");
  const log = page.getByRole("row");
  await expect(log.nth(1)).toContainText(/Chef.*Ban lifted.*Anna/);
  await expect(log.filter({ hasText: "Permission denied" })).toContainText("Join channels");
  // Two accounts, the name, how many may connect and the screen limit, from the first start.
  await expect(log.filter({ hasText: "server console" })).toHaveCount(5);
  await picture(page, "7-audit");

  await open(page, "Accounts");
  await row(page, "Anna").getByRole("button", { name: "Delete" }).click();
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(row(page, "Anna")).toHaveCount(0);

  await page.getByRole("button", { name: "Log out" }).click();
  await expect(page.getByRole("button", { name: "Log in" })).toBeVisible();
  await page.reload();
  await expect(page.getByRole("button", { name: "Log in" })).toBeVisible();
});

test("an administrator decides who gets into a channel", async ({ page }) => {
  const dialog = page.getByRole("dialog");
  const change = async (name: string) => {
    await open(page, "Channels");
    await row(page, name).getByRole("button", { name: "Access" }).click();
  };
  const save = async () => {
    await dialog.getByRole("button", { name: "Save" }).click();
    await expect(dialog).toHaveCount(0);
  };
  await login(page, "Chef");

  // Everybody arrives in the first channel.
  await open(page, "Channels");
  await page.getByRole("row").filter({ hasText: "Users arrive here" }).getByRole("button", { name: "Access" }).click();
  await expect(dialog.getByLabel("Restricted:")).toBeDisabled();
  await dialog.getByRole("button", { name: "Cancel" }).click();

  // Whoever had a rule for the channel is suggested. Nobody at all is worth a warning.
  await change("Talk");
  await expect(dialog.getByLabel("Private:")).toBeChecked();
  await dialog.getByLabel("Restricted:").check();
  const friends = dialog.getByLabel("Friends", { exact: true });
  await expect(friends).toBeChecked();
  const nobody = dialog.getByText("Like this, only administrators get in.");
  await expect(nobody).toHaveCount(0);
  await friends.uncheck();
  await expect(nobody).toBeVisible();
  await dialog.getByLabel("Password", { exact: true }).fill("sesame");
  await expect(nobody).toHaveCount(0);
  await picture(page, "14-access");
  await save();
  await expect(row(page, "Talk")).toContainText("Restricted: password");
  await expect(row(page, "Inner")).toContainText("Permissions of Talk apply");

  // It lets people in. The web interface does not know who has entered it.
  const zoe = await person("Zoe");
  const answers: { type: string; data: Record<string, unknown> }[] = [];
  zoe.socket.addEventListener("message", (e) => answers.push(JSON.parse(String(e.data))));
  const talk = await page.evaluate(async () => {
    const headers = { Authorization: `Bearer ${sessionStorage.getItem("openspeak-token")}` };
    const channels = await (await fetch("/api/v1/channels", { headers })).json() as { id: number; name: string }[];
    return channels.find((c) => c.name === "Talk")!.id;
  });
  zoe.say("join", { channel_id: talk });
  await expect.poll(() => answers.find((a) => a.type === "error")?.data.code).toBe("channel_password");
  zoe.say("join", { channel_id: talk, password: "sesame" });
  await expect.poll(() => answers.find((a) => a.type === "user_moved")?.data.channel_id).toBe(talk);

  // The password stays when only the groups change, and is never shown.
  await change("Talk");
  const secret = dialog.getByLabel("Password", { exact: true });
  await expect(secret).toHaveValue("");
  await expect(secret).toHaveAttribute("placeholder", "Set. Type another one to change it.");
  await friends.check();
  await picture(page, "14-access-changed");
  await save();
  await expect(row(page, "Talk")).toContainText("Restricted: Friends or password");
  await picture(page, "14-channels-restricted");

  // Other pages say so as well.
  await row(page, "Talk").getByRole("link", { name: "Permissions" }).click();
  await expect(page.getByText("This channel is restricted:")).toBeVisible();
  await page.getByLabel("Who").selectOption({ label: "Mod" });
  const join = page.getByRole("table").first().getByRole("row", { name: "Join channels" });
  await expect(join).toContainText("only with the password");
  await page.getByLabel("Where").selectOption({ label: "\u2003Inner" });
  await expect(join).toContainText("only with the password");
  // Somebody with a rule of their own is named next to the groups.
  await page.getByLabel("Where").selectOption({ label: "Talk" });
  await join.getByLabel("Allow", { exact: true }).click();
  await expect(join).toContainText("through Mod, Talk");
  await change("Talk");
  await expect(row(page, "Talk")).toContainText("Restricted: Friends, Mod, or password");
  await expect(dialog).toContainText("Also let in by a rule of their own: Mod.");
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await row(page, "Talk").getByRole("link", { name: "Permissions" }).click();
  await join.getByLabel("No rule").click();
  await expect(join).toContainText("only with the password");
  await open(page, "Server");
  const tree = page.getByRole("list", { name: "Channels and people" });
  const node = (name: string) => tree.locator(".node").filter({ has: page.getByText(name, { exact: true }) });
  await expect(node("Talk")).toContainText("restricted, with a password");
  await page.getByRole("button", { name: "Log out" }).click();

  // Moderators do not see the rules, and are told why they cannot move anybody there or away.
  await login(page, "Mod");
  await open(page, "Channels");
  await expect(row(page, "Talk")).toContainText("Restricted: only some groups can join, or whoever knows the password");
  await expect(row(page, "Talk").getByRole("button", { name: "Access" })).toHaveCount(0);
  await open(page, "Server");
  await node("Zoe").locator("summary").click();
  await node("Zoe").getByRole("button", { name: "Move…", exact: true }).click();
  await dialog.getByRole("combobox").selectOption({ label: "Lobby" });
  await dialog.getByRole("button", { name: "Move" }).click();
  await expect(dialog.getByRole("alert")).toContainText("You only get into this channel with its password");
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await page.getByRole("button", { name: "Log out" }).click();

  // Without the password, whoever came in with it has to go.
  await login(page, "Chef");
  await change("Talk");
  await dialog.getByLabel("Remove the password").check();
  await expect(secret).toBeDisabled();
  await save();
  await expect(row(page, "Talk")).toContainText("Restricted: Friends");
  await expect(row(page, "Talk")).not.toContainText("password");
  await expect.poll(() => answers.filter((a) => a.type === "user_moved").at(-1)?.data.channel_id).toBe(1);
  zoe.socket.close();
  await open(page, "Accounts");
  await row(page, "Zoe").getByRole("button", { name: "Delete" }).click();
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(row(page, "Zoe")).toHaveCount(0);
  await open(page, "Audit log");
  const log = page.getByRole("row").filter({ hasText: "Channel restricted" });
  await expect(log).toHaveCount(3);
  await expect(log.first()).toContainText("password removed");
  await expect(log.last()).toContainText("new password");
  await change("Talk");
  await dialog.getByLabel("Private:").check();
  await save();
  await expect(row(page, "Talk")).toContainText("Private");
});

test("an administrator sets up a bot, whose key works once shown", async ({ page }) => {
  await login(page, "Chef");
  await open(page, "Bots");
  await expect(page.getByText("No bots yet.")).toBeVisible();
  await page.getByRole("button", { name: "New bot" }).click();
  const dialog = page.getByRole("dialog");
  await dialog.getByLabel("Name").fill("Announcer");
  await dialog.getByRole("button", { name: "Create" }).click();
  const shown = page.getByRole("dialog", { name: "Key of Announcer" });
  const key = await shown.getByLabel("Key").inputValue();
  expect(key).toMatch(/^osbot_[0-9a-f]{64}$/);
  await picture(page, "8-bot-key");
  await shown.getByRole("button", { name: "Done" }).click();
  await expect(row(page, "Announcer")).toContainText("Active");

  // Scripts write with it. Bots are not among the accounts of people.
  const write = (secret: string) =>
    fetch(`${address}api/v1/messages`, {
      method: "POST",
      headers: { Authorization: `Bot ${secret}`, "Content-Type": "application/json" },
      body: JSON.stringify({ channel_id: 1, text: "deployed" }),
    }).then((r) => r.status);
  expect(await write(key)).toBe(204);
  await open(page, "Accounts");
  await expect(row(page, "Chef")).toBeVisible();
  await expect(row(page, "Announcer")).toHaveCount(0);

  await open(page, "Bots");
  await row(page, "Announcer").getByRole("button", { name: "New key" }).click();
  await dialog.getByRole("button", { name: "New key" }).click();
  const renewed = await page.getByRole("dialog", { name: "Key of Announcer" }).getByLabel("Key").inputValue();
  expect(renewed).not.toBe(key);
  await page.getByRole("button", { name: "Done" }).click();
  expect(await write(key)).toBe(401);
  expect(await write(renewed)).toBe(204);

  await open(page, "Audit log");
  await expect(page.getByRole("row").filter({ hasText: "Bot key renewed" })).toContainText("Announcer");
  await open(page, "Bots");
  await row(page, "Announcer").getByRole("button", { name: "Delete" }).click();
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(page.getByText("No bots yet.")).toBeVisible();
});

test("the overview shows who is there", async ({ page }) => {
  await login(page, "Chef");
  await expect(page.getByText("0 of 64")).toBeVisible();
  // The link to invite others with one click.
  await page.context().grantPermissions(["clipboard-read", "clipboard-write"]);
  await page.getByRole("button", { name: "Copy" }).first().click();
  await expect(page.getByRole("button", { name: "Copied" })).toBeVisible();
  expect(await page.evaluate(() => navigator.clipboard.readText()))
    .toBe(await page.getByRole("link", { name: /^openspeak:/ }).getAttribute("href"));
  const { socket: guest, say, fingerprint } = await person("<i>Guest</i>");
  say("set_state", { muted: true, deafened: false });
  say("create_channel", { name: "Corner", temporary: true });
  const corner = page.getByRole("listitem").filter({ has: page.getByRole("heading", { name: "Corner" }) });
  await expect(corner).toContainText("<i>Guest</i>microphone off");
  await expect(page.getByText("1 of 64")).toBeVisible();

  // The load of the last hour, with a value for every point under the pointer, and as a table.
  await page.reload();
  await expect(page.getByRole("heading", { name: "Load during the last hour" })).toBeVisible();
  const connected = page.getByRole("figure", { name: "Connected" });
  await expect(connected.getByRole("listitem")).toHaveText(["People", "Bots"]);
  await connected.getByRole("img").hover();
  await expect(connected.locator(".tooltip")).toContainText(/People: \d+\s*Bots: 0/);
  await picture(page, "2-load");
  await connected.getByText("As a table").click();
  await expect(connected.getByRole("row").first()).toHaveText("TimePeopleBots");
  // Processor, memory and network of the server and its machine.
  const processor = page.getByRole("figure", { name: "Processor" });
  await expect(processor.getByRole("listitem")).toHaveText(["Server", "Whole machine"]);
  await expect(page.getByRole("figure", { name: "Memory of the server" }).getByRole("img"))
    .toHaveAttribute("aria-label", /^Server: [\d,.]+ MB$/);
  await expect(page.getByRole("figure", { name: "Network" }).getByRole("listitem"))
    .toHaveText(["Received", "Sent"]);
  await expect(page.getByText("Memory of the machine")).toBeVisible();
  await picture(page, "2-overview");
  guest.close();
  await expect(corner).toHaveCount(0);

  // The profile stays known, with its fingerprint, to be given rights.
  await open(page, "Accounts");
  const known = row(page, "<i>Guest</i>");
  await expect(known).toContainText(fingerprint);
  await expect(known.getByRole("button", { name: "Reset password" })).toHaveCount(0);
  await known.getByRole("button", { name: "Hand over" }).click();
  await expect(page.getByRole("dialog")).toContainText("No other profile is there yet.");
  await picture(page, "2-profile");
});

test("guests join in the browser until that is turned off", async ({ page }) => {
  await login(page, "Chef");
  const link = page.getByRole("link", { name: address, exact: true });
  const [guest] = await Promise.all([page.waitForEvent("popup"), link.click()]);
  await expect(guest.getByLabel("Your name")).toBeVisible();
  // Whoever talks along must not find the login of the administrator.
  expect(await guest.evaluate(() => [sessionStorage.length, window.opener])).toEqual([0, null]);
  await guest.goto(address);
  await expect(guest).toHaveURL(`${address}talk/`);

  await open(page, "Server");
  const choice = page.getByRole("checkbox", { name: "People can join in the browser" });
  await expect(choice).toBeChecked();
  await choice.click();
  await expect(page.getByText("Only OpenSpeak itself gets in.")).toBeVisible();
  await expect(choice).not.toBeChecked();
  // A page that is still open gets nowhere either.
  await guest.getByLabel("Your name").fill("Gerda");
  await guest.getByRole("button", { name: "Join" }).click();
  await expect(guest.getByRole("alert")).toHaveText("The server cannot be reached.");
  await guest.goto(address);
  await expect(guest).toHaveURL(`${address}admin/`);
  await open(page, "Overview");
  await expect(page.getByRole("link", { name: /^openspeak:/ })).toBeVisible();
  await expect(link).toHaveCount(0);

  await open(page, "Server");
  await choice.click();
  await expect(choice).toBeChecked();
  await guest.goto(address);
  await expect(guest.getByLabel("Your name")).toBeVisible();
  await open(page, "Audit log");
  await expect(page.getByRole("row", { name: /Joining in the browser turned off/ })).toBeVisible();
  await guest.close();
});

test("the server page shows who is where, and moderates them", async ({ page }) => {
  await login(page, "Chef");
  const clara = await person("Clara");
  const david = await person("David");

  // Handing over a profile cannot be undone, so nobody is chosen from the start.
  await open(page, "Accounts");
  await row(page, "Clara").getByRole("button", { name: "Hand over" }).click();
  const handOver = page.getByRole("dialog");
  await expect(handOver.getByLabel("New profile")).toHaveValue("");
  await handOver.getByRole("button", { name: "Hand over" }).click();
  await expect(handOver.getByLabel("New profile")).toBeFocused();
  await page.keyboard.press("Escape");
  await expect(handOver).toHaveCount(0);

  await open(page, "Server");
  await heading(page, "Server");
  const tree = page.getByRole("list", { name: "Channels and people" });
  const node = (name: string) => tree.locator(".node").filter({ has: page.getByText(name, { exact: true }) });
  await expect(node("Clara")).toBeVisible();

  // Temporary channels are listed while somebody is in them.
  david.say("create_channel", { name: "Tent", temporary: true, password: "canvas" });
  await expect(node("Tent")).toContainText("temporary, with a password");
  await picture(page, "10-temporary");
  david.say("join", { channel_id: 1 });
  await expect(node("Tent")).toHaveCount(0);

  // Muting, with the person's own menu.
  const menu = async (name: string, action: string) => {
    await node(name).locator("summary").click();
    await node(name).getByRole("button", { name: action, exact: true }).click();
  };
  await menu("Clara", "Mute");
  await expect(node("Clara")).toContainText("muted by a moderator");
  await picture(page, "10-server-tree");
  await menu("Clara", "Let speak again");
  await expect(node("Clara")).not.toContainText("muted by a moderator");

  // Administrators are marked.
  const badge = node("Clara").getByRole("img", { name: "Administrator" });
  await expect(badge).toHaveCount(0);
  for (const admin of [true, false]) {
    await open(page, "Accounts");
    await row(page, "Clara").getByRole("button", { name: "Change groups" }).click();
    await page.getByRole("dialog").getByLabel("Admin", { exact: true }).setChecked(admin);
    await page.getByRole("dialog").getByRole("button", { name: "Save" }).click();
    await expect(page.getByRole("dialog")).toHaveCount(0);
    await open(page, "Server");
    await expect(badge).toHaveCount(admin ? 1 : 0);
    if (admin) await picture(page, "11-administrator");
  }

  // Groups have pictures, shown next to their members.
  const red = await page.evaluate(() => {
    const canvas = document.createElement("canvas");
    canvas.width = canvas.height = 80;
    const context = canvas.getContext("2d")!;
    context.fillStyle = "#ff0000";
    context.fillRect(0, 0, 80, 80);
    return canvas.toDataURL("image/png").split(",")[1]!;
  });
  const form = page.getByRole("dialog");
  const join = async (member: boolean) => {
    await open(page, "Accounts");
    await row(page, "Clara").getByRole("button", { name: "Change groups" }).click();
    await form.getByLabel("Moderator", { exact: true }).setChecked(member);
    await form.getByRole("button", { name: "Save" }).click();
    await expect(form).toHaveCount(0);
  };
  await join(true);
  await open(page, "Groups");
  await row(page, "Moderator").getByRole("button", { name: "Icon" }).click();
  await expect(form.getByLabel("Search for pictures")).toHaveValue("Moderator");
  await form.getByLabel("Own picture").setInputFiles({
    name: "red.png", mimeType: "image/png", buffer: Buffer.from(red, "base64"),
  });
  await expect(form.getByLabel("Zoom")).toBeVisible();
  await form.getByRole("button", { name: "Save" }).click();
  await expect(form).toHaveCount(0);
  await expect(row(page, "Moderator").locator("img")).toHaveCount(1);
  await picture(page, "12-groups");
  await open(page, "Server");
  const moderator = node("Clara").getByRole("img", { name: "Moderator" });
  await expect(moderator).toBeVisible();
  await expect.poll(() => moderator.evaluate((img: HTMLImageElement) => img.naturalWidth)).toBe(64);
  await picture(page, "13-group-icon");
  await open(page, "Groups");
  await row(page, "Moderator").getByRole("button", { name: "Icon" }).click();
  await form.getByRole("button", { name: "Remove icon" }).click();
  await expect(form).toHaveCount(0);
  await join(false);
  await open(page, "Audit log");
  await expect(page.getByRole("row", { name: "Group icon removed" })).toContainText("Moderator");
  await open(page, "Server");

  // Moving: by the menu, and by dragging onto a channel.
  const dialog = page.getByRole("dialog");
  await menu("David", "Move…");
  await dialog.getByLabel("Into").selectOption({ label: "AFK" });
  await dialog.getByRole("button", { name: "Move" }).click();
  const channelNode = page.locator(".node.channel").filter({ has: page.getByText("AFK", { exact: true }) });
  const afk = tree.locator("li").filter({ has: channelNode }).first();
  await expect(afk).toContainText("David");
  await node("Clara").dragTo(node("AFK"));
  await expect(afk).toContainText("Clara");

  // Channels, also inside each other.
  await page.getByRole("button", { name: "New channel" }).click();
  await dialog.getByLabel("Name").fill("Games");
  await dialog.getByRole("button", { name: "Create" }).click();
  await expect(node("Games")).toBeVisible();
  await node("Games").dragTo(node("AFK"));
  await expect(afk.locator("ul").locator(".node.channel")).toContainText("Games");
  await node("Games").dragTo(page.getByText("Drop a channel here", { exact: false }));
  await expect(afk.locator(".node.channel").filter({ hasText: "Games" })).toHaveCount(0);

  // What the server is called, also on the overview.
  const serverName = page.getByLabel("Name of the server");
  await serverName.fill("Kellerbande");
  await page.locator("form").filter({ has: serverName }).getByRole("button", { name: "Save" }).click();
  await expect(serverName).toHaveValue("Kellerbande");
  await open(page, "Overview");
  await heading(page, "Kellerbande");
  // The tests run without TLS, so the link says so.
  await expect(page.getByRole("link", { name: /^openspeak:\/\/127\.0\.0\.1:\d+\?tls=0#[A-Za-z0-9_-]{43}$/ })).toBeVisible();
  await open(page, "Server");
  await serverName.fill("Test <b>server</b>");
  await page.locator("form").filter({ has: serverName }).getByRole("button", { name: "Save" }).click();
  await expect(serverName).toHaveValue("Test <b>server</b>");

  // How many may connect at once.
  const most = page.getByLabel("Most people at once");
  const saveMost = page.locator("form").filter({ has: most }).getByRole("button", { name: "Save" });
  await most.fill("2");
  await saveMost.click();
  await expect(page.getByText("2 of at most 2")).toBeVisible();
  await most.fill("64");
  await saveMost.click();
  await expect(page.getByText("2 of at most 64")).toBeVisible();

  // How much a shared screen may use.
  const limit = page.getByLabel("Most a shared screen may use (Mbit/s)");
  await expect(limit).toHaveValue("12");
  await limit.fill("20");
  await page.locator("form").filter({ has: limit }).getByRole("button", { name: "Save" }).click();
  // Polled, as the field already shows the value while it is still being saved.
  const token = await page.evaluate(() => sessionStorage.getItem("openspeak-token"));
  await expect.poll(async () => (await (await page.request.get(`${address}api/v1/server`, {
    headers: { Authorization: `Bearer ${token}` },
  })).json()).max_screen_kbps).toBe(20000);
  await expect(limit).toHaveValue("20");

  // A message to everybody in the voice client.
  await page.getByLabel("Announcement to everybody").fill("Pizza is here");
  await page.getByRole("button", { name: "Send", exact: true }).click();
  await expect(page.getByText("Sent. People who got it: 2")).toBeVisible();
  await expect(page.getByLabel("Announcement to everybody")).toHaveValue("");

  // What guests need to get in.
  const secret = page.getByLabel("Server password");
  await expect(page.getByText("gets in without a password")).toBeVisible();
  await secret.fill("party");
  await page.getByRole("button", { name: "Set", exact: true }).click();
  await expect(page.getByText("Guests need a password.")).toBeVisible();
  await expect(secret).toHaveValue("");
  await picture(page, "server-password");
  await page.locator("form").filter({ has: secret }).getByRole("button", { name: "Remove…" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Remove" }).click();
  await expect(page.getByText("gets in without a password")).toBeVisible();

  // Against flooding.
  const changes = page.getByLabel("Changes of the channel: how many");
  await expect(changes).toHaveValue("5");
  await changes.fill("3");
  await page.getByLabel("Changes of the channel: seconds").fill("60");
  await page.locator("form.flood").getByRole("button", { name: "Save" }).click();
  await expect.poll(async () => (await (await page.request.get(`${address}api/v1/server`, {
    headers: { Authorization: `Bearer ${token}` },
  })).json()).channel_rate).toEqual({ count: 3, seconds: 60 });

  // Removing.
  await menu("David", "Remove…");
  await dialog.getByRole("button", { name: "Remove" }).click();
  await expect(node("David")).toHaveCount(0);
  clara.socket.close();
  david.socket.close();
  await expect(node("Clara")).toHaveCount(0);
});

test("several people are moved and changed at once", async ({ page }) => {
  const [emil, frida, gustav] = [await person("Emil"), await person("Frida"), await person("Gustav")];
  await login(page, "Chef");
  await open(page, "Server");
  const dialog = page.getByRole("dialog");
  const box = (name: string) => page.getByRole("checkbox", { name, exact: true });
  const selection = page.getByRole("group", { name: "With everybody selected" });
  const act = (name: string) => selection.getByRole("button", { name, exact: true }).click();
  const tree = page.getByRole("list", { name: "Channels and people" });
  const node = (name: string) => tree.locator(".node").filter({ has: page.getByText(name, { exact: true }) });
  // Only the people right in the channel, not those in channels inside it.
  const inside = (channel: string) =>
    tree.locator("li").filter({ has: page.locator(":scope > .node").getByText(channel, { exact: true }) })
      .locator("> ul > li > .person .name");
  await expect(inside("Lobby")).toHaveText(["Emil", "Frida", "Gustav"]);

  // Whoever is dragged takes along everybody who is ticked.
  await expect(selection).toHaveCount(0);
  await box("Select Emil").check();
  await box("Select Frida").check();
  await expect(selection).toContainText("Selected: 2");
  const everybody = box("Select everybody in Lobby");
  expect(await everybody.evaluate((b: HTMLInputElement) => [b.checked, b.indeterminate])).toEqual([false, true]);
  await expect(box("Select everybody in AFK")).toBeHidden();
  await picture(page, "14-several-people");
  await node("Emil").dragTo(node("AFK"));
  await expect(inside("AFK")).toHaveText(["Emil", "Frida"]);
  await expect(inside("Lobby")).toHaveText(["Gustav"]);
  await expect(selection).toHaveCount(0);
  // Whoever is not ticked goes alone.
  await box("Select Emil").check();
  await node("Gustav").dragTo(node("AFK"));
  await expect(inside("AFK")).toHaveText(["Emil", "Frida", "Gustav"]);
  await expect(selection).toContainText("Selected: 1");

  // The same without dragging, with everybody in a channel.
  await box("Select everybody in AFK").check();
  await expect(selection).toContainText("Selected: 3");
  await act("Move…");
  await expect(dialog).toContainText("Emil, Frida, Gustav");
  await dialog.getByLabel("Into").selectOption({ label: "Lobby" });
  await picture(page, "14-move-several");
  await dialog.getByRole("button", { name: "Move" }).click();
  await expect(inside("Lobby")).toHaveText(["Emil", "Frida", "Gustav"]);

  await box("Select everybody in Lobby").check();
  await act("Mute");
  await expect(tree.getByText("muted by a moderator")).toHaveCount(3);
  await box("Select Emil").check();
  await box("Select Frida").check();
  await act("Let speak again");
  await expect(tree.getByText("muted by a moderator")).toHaveCount(1);

  // Whoever has left meanwhile does not keep the others from being removed.
  await box("Select Emil").check();
  await box("Select Frida").check();
  await act("Remove…");
  emil.socket.close();
  await expect(node("Emil")).toHaveCount(0);
  await dialog.getByRole("button", { name: "Remove" }).click();
  await expect(dialog.getByRole("alert")).toHaveText("Not done for Emil: This user is not connected any more.");
  await expect(node("Frida")).toHaveCount(0);
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(node("Gustav")).toBeVisible();

  // Accounts are found one after the other and then changed together. Nobody selects themselves.
  await open(page, "Accounts");
  const pair = ["Emil", "Frida"];
  const selectPair = async () => {
    for (const name of pair) {
      await page.getByLabel("Filter").fill(name);
      await box(`Select ${name}`).check();
    }
    await page.getByLabel("Filter").fill("");
    await expect(selection).toContainText("Selected: 2");
  };
  const both = async (text: string | RegExp) => {
    await expect(dialog).toHaveCount(0);
    for (const name of pair) await expect(row(page, name)).toContainText(text);
  };
  await expect(box("Select Chef")).toHaveCount(0);
  await box("Select all that are shown").check();
  await expect(selection).toContainText(`Selected: ${(await page.getByRole("rowheader").count()) - 1}`);
  await act("Clear selection");
  await expect(selection).toHaveCount(0);

  await selectPair();
  await picture(page, "15-several-accounts");
  await act("Change groups");
  await expect(dialog).toContainText("Emil, Frida");
  await dialog.getByLabel("Moderator").selectOption("Add");
  await picture(page, "15-groups-of-several");
  await dialog.getByRole("button", { name: "Save" }).click();
  await both("Moderator");
  await expect(row(page, "Gustav")).not.toContainText("Moderator");
  await expect(selection).toHaveCount(0);
  // Whoever is not in the group stays out of it, and the others leave it.
  await selectPair();
  await box("Select Gustav").check();
  await act("Change groups");
  await expect(dialog).toContainText("Moderator2 of 3");
  await dialog.getByLabel("Moderator").selectOption("Remove");
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(dialog).toHaveCount(0);
  for (const name of [...pair, "Gustav"]) await expect(row(page, name)).not.toContainText("Moderator");

  await selectPair();
  await act("Screen limit");
  await dialog.getByLabel("Most a shared screen may use (Mbit/s)").fill("4");
  await dialog.getByRole("button", { name: "Save" }).click();
  await both("4 Mbit/s");

  await selectPair();
  await expect(selection.getByRole("button", { name: "Enable" })).toHaveCount(0);
  await act("Disable");
  await dialog.getByRole("button", { name: "Disable" }).click();
  await both("Disabled");
  await selectPair();
  await expect(selection.getByRole("button", { name: "Disable" })).toHaveCount(0);
  await act("Enable");
  await dialog.getByRole("button", { name: "Enable" }).click();
  await both("Active");

  await selectPair();
  await act("Ban");
  await dialog.getByLabel("Reason").fill("too loud");
  await dialog.getByRole("button", { name: "Ban" }).click();
  await expect(dialog).toHaveCount(0);
  await open(page, "Bans");
  await both("too loud");

  gustav.socket.close();
  await open(page, "Accounts");
  await selectPair();
  await box("Select Gustav").check();
  await act("Delete");
  await expect(dialog).toContainText("Emil, Frida, Gustav");
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(dialog).toHaveCount(0);
  for (const name of [...pair, "Gustav"]) await expect(row(page, name)).toHaveCount(0);
  await expect(row(page, "Chef")).toBeVisible();
  frida.socket.close();
});

test("a backup brings everything back as it was", async ({ page }) => {
  await login(page, "Chef");
  await open(page, "Server");
  // Being logged in is not enough for everything the server knows.
  const dialog = page.getByRole("dialog");
  await page.getByRole("button", { name: "Download backup…" }).click();
  await expect(dialog.getByLabel("Code from the app")).toHaveCount(0);
  await dialog.getByLabel("Current password").fill("wrong horse");
  await dialog.getByRole("button", { name: "Download", exact: true }).click();
  await expect(dialog.getByRole("alert")).toContainText("Wrong account name or password");
  await dialog.getByLabel("Current password").fill(password);
  await picture(page, "11-backup");
  const download = page.waitForEvent("download");
  await dialog.getByRole("button", { name: "Download", exact: true }).click();
  const file = await (await download).path();
  expect((await download).suggestedFilename()).toMatch(/^openspeak-backup-.*\.json$/);
  await expect(dialog).toHaveCount(0);

  // A change after the backup, which the restore takes back.
  await page.getByRole("button", { name: "New channel" }).click();
  await dialog.getByLabel("Name").fill("Later");
  await dialog.getByRole("button", { name: "Create" }).click();
  const tree = page.getByRole("list", { name: "Channels and people" });
  await expect(tree.getByText("Later", { exact: true })).toBeVisible();

  await page.getByRole("button", { name: "Restore…" }).click();
  await dialog.getByLabel("Backup file").setInputFiles(file);
  await dialog.getByLabel("Current password").fill(password);
  await picture(page, "11-restore");
  await dialog.getByRole("button", { name: "Restore", exact: true }).click();
  await expect(page.getByText("The backup has been restored. Log in again.")).toBeVisible();
  expect(readdirSync(folder).filter((f) => f.startsWith("openspeak-before-restore-"))).toHaveLength(1);

  await login(page, "Chef");
  await open(page, "Server");
  await expect(tree.getByText("AFK", { exact: true })).toBeVisible();
  await expect(tree.getByText("Later", { exact: true })).toHaveCount(0);

  // Anything else is refused, and changes nothing.
  await page.getByRole("button", { name: "Restore…" }).click();
  await dialog.getByLabel("Backup file").setInputFiles({ name: "x.json", mimeType: "application/json",
    buffer: Buffer.from("not json") });
  await dialog.getByLabel("Current password").fill(password);
  await dialog.getByRole("button", { name: "Restore", exact: true }).click();
  await expect(dialog.getByText("This file is no backup of OpenSpeak.")).toBeVisible();
});

test("others see only what they may use, and change their password", async ({ page }) => {
  await login(page, "Mod");
  const sections = page.getByRole("navigation").getByRole("link");
  await expect(sections).toHaveText(["Overview", "Server", "Channels", "Bans", "Audit log", "My account"]);
  // Addresses of hidden pages lead nowhere.
  await page.goto(`${address}admin/#permissions`);
  await heading(page, "Test <b>server</b>");

  await open(page, "My account");
  const change = async (old: string, next: string, again: string) => {
    await page.getByLabel("Current password").fill(old);
    await page.getByLabel("New password", { exact: true }).fill(next);
    await page.getByLabel("Repeat new password").fill(again);
    await page.getByRole("button", { name: "Change password" }).click();
  };
  await change(password, "battery staple", "battery stable");
  await expect(page.getByRole("alert")).toContainText("different");
  await change("wrong password", "battery staple", "battery staple");
  await expect(page.getByRole("alert")).toContainText("Wrong account name or password.");
  await picture(page, "8-me");
  await change(password, "battery staple", "battery staple");
  await expect(page.getByRole("status")).toContainText("Your password has been changed.");
  await login(page, "Mod", "battery staple");
  await heading(page, "Test <b>server</b>");
});

/// What an authenticator app shows for a Base32 key, `steps` times 30 seconds from now.
function appCode(key: string, steps = 0) {
  const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
  const bits = [...key.replaceAll(" ", "")].map((c) => alphabet.indexOf(c).toString(2).padStart(5, "0")).join("");
  const secret = Buffer.from(bits.match(/.{8}/g)!.map((byte) => parseInt(byte, 2)));
  const counter = Buffer.alloc(8);
  counter.writeBigUInt64BE(BigInt(Math.floor(Date.now() / 30000) + steps));
  const hash = createHmac("sha1", secret).update(counter).digest();
  const offset = hash[hash.length - 1]! & 15;
  return String((hash.readUInt32BE(offset) & 0x7fffffff) % 1_000_000).padStart(6, "0");
}

test("a second administrator logs in with an authenticator app", async ({ page }) => {
  await login(page, "Chef");
  await open(page, "Accounts");
  await page.getByRole("button", { name: "New account" }).click();
  const dialog = page.getByRole("dialog");
  await dialog.getByLabel("Name").fill("Vize");
  await dialog.getByLabel("Password").fill(password);
  await dialog.getByLabel("Admin").check();
  await dialog.getByRole("button", { name: "Create" }).click();
  await expect(page.getByRole("row", { name: /Vize/ })).toContainText("Admin");
  await page.getByRole("button", { name: "Log out" }).click();

  await login(page, "Vize");
  await open(page, "My account");
  await page.getByRole("button", { name: "Set up" }).click();
  await expect(page.getByRole("img", { name: "QR code for the authenticator app" })).toBeVisible();
  const key = (await page.locator(".secret").textContent())!;
  const form = page.locator("form").filter({ has: page.getByLabel("Code from the app") });
  // Wrong for certain: no code the server could accept around now, whatever the clock says.
  const near = [-2, -1, 0, 1, 2, 3].map((steps) => appCode(key, steps));
  const wrong = ["000000", "111111", "222222", "333333", "444444", "555555", "666666"]
    .find((code) => !near.includes(code))!;
  await form.getByLabel("Code from the app").fill(wrong);
  await form.getByLabel("Current password").fill(password);
  await form.getByRole("button", { name: "Turn on" }).click();
  await expect(form.getByRole("alert")).toContainText("Wrong code");
  await picture(page, "9-authenticator-app");
  // Each code counts once, so this takes the one before, which still does.
  const left = 30_000 - (Date.now() % 30_000);
  if (left < 10_000) await page.waitForTimeout(left);
  await form.getByLabel("Code from the app").fill(appCode(key, -1));
  await form.getByRole("button", { name: "Turn on" }).click();
  await expect(page.getByRole("status")).toContainText("The authenticator app is set up.");

  // After the password, the page asks for the code.
  await login(page, "Vize");
  await page.getByLabel("Code from the authenticator app").fill(appCode(key));
  await page.getByRole("button", { name: "Log in" }).click();
  await heading(page, "Test <b>server</b>");
  await open(page, "My account");
  await expect(page.getByText("On: logging in here needs a code")).toBeVisible();

  // So does a backup, and not the same one again.
  await open(page, "Server");
  await page.getByRole("button", { name: "Download backup…" }).click();
  await dialog.getByLabel("Current password").fill(password);
  await dialog.getByLabel("Code from the app").fill(appCode(key, 1));
  const download = page.waitForEvent("download");
  await dialog.getByRole("button", { name: "Download", exact: true }).click();
  expect((await download).suggestedFilename()).toMatch(/^openspeak-backup-.*\.json$/);
  await expect(dialog).toHaveCount(0);
  await page.getByRole("button", { name: "Log out" }).click();

  // Lost the phone: another administrator turns it off.
  await login(page, "Chef");
  await open(page, "Accounts");
  const row = page.getByRole("row", { name: /Vize/ });
  await expect(row).toContainText("App");
  await row.getByRole("button", { name: "Turn off app" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Turn off" }).click();
  await expect(row.getByRole("button", { name: "Turn off app" })).toHaveCount(0);
  await page.getByRole("button", { name: "Log out" }).click();
  await login(page, "Vize");
  await heading(page, "Test <b>server</b>");
});

test("channels get icons from a search, a file or the clipboard", async ({ page }) => {
  // Stands in for the services on the internet.
  const svg = `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><path fill="currentColor" d="M4 4h16v16H4z"/></svg>`;
  const url = "https://thumb.wikimedia.org/flag.svg";
  await page.route("**/api/v1/icon-search?*", (route) =>
    route.fulfill({ json: {
      symbols: [{ title: "sword", svg }],
      games: null,
      pictures: [{ title: "flag", url }, { title: "broken", url: `${url}?broken` }],
    } }));
  await page.route("**/api/v1/icon-search/picture?*", (route) =>
    route.request().url().includes("broken")
      ? route.fulfill({ status: 503, json: { error: { code: "unavailable", message: "" } } })
      : route.fulfill({ contentType: "image/svg+xml", body: svg }));

  await login(page, "Chef");
  await open(page, "Channels");
  const dialog = page.getByRole("dialog");
  const lobby = page.getByRole("row", { name: /Lobby/ });
  const start = () => lobby.getByRole("button", { name: "Icon" }).click();
  const image = lobby.locator("img");
  /// Red, green, blue and opacity of one pixel of the icon in the list.
  const pixel = (x: number, y: number) => image.evaluate(async (img: HTMLImageElement, [x, y]) => {
    await img.decode();
    const canvas = document.createElement("canvas");
    canvas.width = img.naturalWidth;
    canvas.height = img.naturalHeight;
    const context = canvas.getContext("2d")!;
    context.drawImage(img, 0, 0);
    return [canvas.width, canvas.height, ...context.getImageData(x!, y!, 1, 1).data];
  }, [x, y]);

  await start();
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(dialog.getByRole("alert")).toContainText("Choose a picture first.");
  await expect(dialog.getByLabel("Search for pictures")).toHaveValue("Lobby");
  await expect(dialog).toContainText("sends what you search for to Iconify, Steam and Wikimedia Commons");
  await dialog.getByLabel("Search for pictures").fill("sword & shield");
  await expect(dialog.getByRole("link", { name: "Search in Google Images" }))
    .toHaveAttribute("href", "https://www.google.com/search?udm=2&q=sword%20%26%20shield");
  await dialog.getByLabel("Search for pictures").press("Enter");
  await expect(dialog.getByRole("group", { name: "Games" })).toContainText("does not answer");
  await expect(dialog.getByRole("button", { name: "broken" })).toHaveCount(0);
  await dialog.getByRole("button", { name: "flag" }).click();
  await expect(dialog.getByLabel("Zoom")).toBeVisible();
  await dialog.getByRole("button", { name: "sword" }).click();
  await dialog.getByLabel("Color of symbols").fill("#ff0000");
  await expect(dialog.getByLabel("Zoom")).toBeVisible();
  await picture(page, "5-icon");
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(dialog).toHaveCount(0);
  await expect(image).toBeVisible();
  expect(await pixel(32, 32)).toEqual([64, 64, 255, 0, 0, 255]);
  expect((await pixel(2, 2))[5]).toBe(0);

  // A wide picture, red on the left and blue on the right: the middle is taken, and moving it to
  // the right shows more of the left.
  const wide = await page.evaluate(() => {
    const canvas = document.createElement("canvas");
    canvas.width = 300;
    canvas.height = 100;
    const context = canvas.getContext("2d")!;
    context.fillStyle = "#ff0000";
    context.fillRect(0, 0, 150, 100);
    context.fillStyle = "#0000ff";
    context.fillRect(150, 0, 150, 100);
    return canvas.toDataURL("image/png").split(",")[1]!;
  });
  await start();
  await dialog.getByLabel("Own picture").setInputFiles({
    name: "wide.png", mimeType: "image/png", buffer: Buffer.from(wide, "base64"),
  });
  await expect(dialog.getByLabel("Zoom")).toBeVisible();
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(dialog).toHaveCount(0);
  await expect.poll(() => pixel(5, 32)).toEqual([64, 64, 255, 0, 0, 255]);
  expect(await pixel(58, 32)).toEqual([64, 64, 0, 0, 255, 255]);

  // Copied elsewhere, such as in Google Images.
  const paste = (kind: string, content: string) => page.evaluate(([kind, content]) => {
    const data = new DataTransfer();
    if (kind === "text/plain") data.setData(kind, content!);
    else data.items.add(new File([Uint8Array.from(atob(content!), (c) => c.charCodeAt(0))], "image.png", { type: kind }));
    document.body.dispatchEvent(new ClipboardEvent("paste", { clipboardData: data, bubbles: true, cancelable: true }));
  }, [kind, content]);
  await start();
  await paste("text/plain", "https://example.org/picture.png");
  await expect(dialog.getByRole("alert")).toContainText("Copy the picture itself, not its address.");
  await paste("image/png", btoa("no picture"));
  await expect(dialog.getByRole("alert")).toContainText("no picture the browser can read");
  await paste("image/png", wide);
  const cutter = dialog.getByRole("img", { name: "What is in the icon" });
  await expect(dialog.getByRole("alert")).toHaveCount(0);
  await cutter.focus();
  for (let i = 0; i < 60; i++) await cutter.press("ArrowRight");
  await dialog.getByRole("button", { name: "Save" }).click();
  await expect(dialog).toHaveCount(0);
  await expect.poll(() => pixel(58, 32)).toEqual([64, 64, 255, 0, 0, 255]);
  await picture(page, "5-channels-with-icons");

  // Other pages show it as well.
  await open(page, "Overview");
  await expect(page.locator(".channel-icon")).toHaveCount(1);
  await open(page, "Channels");
  await start();
  await dialog.getByRole("button", { name: "Remove icon" }).click();
  await expect(dialog).toHaveCount(0);
  await expect(image).toHaveCount(0);
  await open(page, "Audit log");
  await expect(page.getByRole("row", { name: "Channel icon removed" })).toContainText("Lobby");
});

test("a server that does not search for icons says so", async ({ page }) => {
  // As with --no-icon-search.
  await page.route("**/api/v1/server", async (route) => {
    const response = await route.fetch();
    await route.fulfill({ response, json: { ...(await response.json()), icon_search: false } });
  });
  await login(page, "Chef");
  await open(page, "Channels");
  await page.getByRole("row", { name: /Lobby/ }).getByRole("button", { name: "Icon" }).click();
  const dialog = page.getByRole("dialog");
  await expect(dialog).toContainText("Searching for pictures is turned off on this server.");
  await expect(dialog.getByLabel("Search for pictures")).toHaveCount(0);
  await expect(dialog.getByRole("link", { name: "Search in Google Images" })).toHaveCount(0);
  await expect(dialog.getByLabel("Own picture")).toBeVisible();
});

test("the server protects the page", async ({ request }) => {
  const page = await request.get(`${address}admin/`);
  const policy = page.headers()["content-security-policy"];
  expect(policy).toContain("default-src 'none'");
  expect(policy).toContain("frame-ancestors 'none'");
  expect((await request.get(`${address}admin/../../Cargo.toml`)).status()).toBe(404);
  expect((await request.get(`${address}admin/nothing`)).status()).toBe(404);
  const api = await request.get(`${address}api/v1/me`);
  expect([api.status(), api.headers()["cache-control"]]).toEqual([401, "no-store"]);
});

test.describe("in German, on a phone, in the dark", () => {
  test.use({ locale: "de-DE", colorScheme: "dark", viewport: { width: 390, height: 800 } });
  test("everything fits", async ({ page }) => {
    await page.goto(`${address}admin/`);
    await page.getByLabel("Konto").fill("Chef");
    await page.getByLabel("Passwort").fill(password);
    await page.getByRole("button", { name: "Anmelden" }).click();
    for (const name of ["Übersicht", "Konten", "Bots", "Gruppen", "Channels", "Rechte", "Sperren", "Protokoll", "Mein Konto"]) {
      await open(page, name);
      await expect(page).toHaveTitle(`${name} – OpenSpeak`);
      await expect(page.getByText("Wird geladen…")).toHaveCount(0);
      const width = await page.evaluate(() => document.documentElement.scrollWidth);
      expect(width, `${name} must not scroll sideways`).toBeLessThanOrEqual(390);
      for (const button of await page.getByRole("button").all()) {
        const box = (await button.boundingBox())!;
        expect(box.x + box.width, `${name}: ${await button.textContent()}`).toBeLessThanOrEqual(390);
      }
      await picture(page, `9-${name}`);
    }
    // What can be done with several accounts takes several lines.
    await open(page, "Konten");
    await page.getByLabel("Alle angezeigten auswählen").check();
    for (const button of await page.getByRole("group", { name: "Mit allen Ausgewählten" }).getByRole("button").all()) {
      const box = (await button.boundingBox())!;
      expect(box.x + box.width, `${await button.textContent()}`).toBeLessThanOrEqual(390);
    }
    await picture(page, "9-Konten-ausgewählt");
    await open(page, "Channels");
    const dialog = page.getByRole("dialog");
    await page.getByRole("button", { name: "Zugang", exact: true }).last().click();
    await dialog.getByLabel("Beschränkt:").check();
    await expect(dialog).toContainText("Gruppen, die hineinkommen");
    expect(await dialog.evaluate((d) => d.scrollWidth - d.clientWidth)).toBeLessThanOrEqual(0);
    await picture(page, "9-Zugang");
    await dialog.getByRole("button", { name: "Abbrechen" }).click();
    await page.getByRole("button", { name: "Icon", exact: true }).first().click();
    await expect(dialog).toContainText("In Google Bilder suchen");
    expect(await dialog.evaluate((d) => d.scrollWidth - d.clientWidth)).toBeLessThanOrEqual(0);
    await picture(page, "9-Icon");
  });
});

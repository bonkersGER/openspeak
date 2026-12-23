// People who talk along in real browsers, with a made-up microphone, over a real server. Needs the server
// built in release mode after the web interface, like admin.spec.ts.

import { type ChildProcess, spawn } from "node:child_process";
import { existsSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createServer } from "node:net";
import { networkInterfaces, tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { type Browser, type Page, chromium, expect, firefox, test } from "@playwright/test";

const root = resolve(import.meta.dirname, "../..");
const exe = process.platform === "win32" ? ".exe" : "";
const program =
  process.env.OPENSPEAK_SERVER ?? join(root, `server/target/release/openspeak-server${exe}`);

let server: ChildProcess;
let browser: Browser;
let folder: string;
let address: string;
/// Of the server, to start it again.
let options: string[];

/// A microphone that hears somebody for a second, then nothing for two, and so on. The voice changes all
/// the time, or the browser would take it for noise and remove it.
function voice() {
  const rate = 48000;
  const samples = new Int16Array(3 * rate);
  for (let i = 0, phase = 0; i < rate; i++) {
    const at = i / rate;
    phase += (2 * Math.PI * (180 + 60 * Math.sin(2 * Math.PI * 3 * at))) / rate;
    const loud = 0.35 * (0.6 + 0.4 * Math.sin(2 * Math.PI * 5 * at));
    samples[i] = 32767 * loud * (Math.sin(phase) + Math.sin(3 * phase) / 2 + Math.sin(7 * phase) / 4) / 1.75;
  }
  const head = Buffer.alloc(44);
  head.write("RIFF", 0);
  head.writeUInt32LE(36 + samples.byteLength, 4);
  head.write("WAVEfmt ", 8);
  head.writeUInt32LE(16, 16);
  head.writeUInt16LE(1, 20);
  head.writeUInt16LE(1, 22);
  head.writeUInt32LE(rate, 24);
  head.writeUInt32LE(2 * rate, 28);
  head.writeUInt16LE(2, 32);
  head.writeUInt16LE(16, 34);
  head.write("data", 36);
  head.writeUInt32LE(samples.byteLength, 40);
  return Buffer.concat([head, Buffer.from(samples.buffer)]);
}

test.beforeAll(async () => {
  folder = mkdtempSync(join(tmpdir(), "openspeak-talk-"));
  // Not 127.0.0.1: Edge 159 crashes when it is to send voice there.
  const host = Object.values(networkInterfaces()).flat()
    .find((a) => a && a.family === "IPv4" && !a.internal)?.address;
  expect(host, "this needs a network").toBeTruthy();
  const port = await new Promise<number>((done) => {
    const probe = createServer().listen(0, host, () => {
      const { port } = probe.address() as { port: number };
      probe.close(() => done(port));
    });
  });
  address = `https://${host}:${port}/talk/`;
  options = ["--no-database", "--listen", `${host}:${port}`, "--advertise-ip", host!, "--media-port", "0", "--no-files",
    "--password", "party"];
  start();
  const file = join(folder, "voice.wav");
  writeFileSync(file, voice());
  browser = await chromium.launch({
    channel: process.env.OPENSPEAK_BROWSER ?? "msedge",
    // Nobody shall hear the test, least of all somebody who works on this computer.
    args: ["--use-fake-device-for-media-stream", `--use-file-for-fake-audio-capture=${file}`, "--mute-audio"],
  });
});

function start() {
  server = spawn(program, options,
    { stdio: "ignore", cwd: folder, env: { ...process.env, OPENSPEAK_METRICS_TOKEN: "numbers" } });
}

async function stop() {
  if (!server || server.exitCode !== null) return;
  const exited = new Promise((done) => server.once("exit", done));
  server.kill();
  await exited;
}

test.afterAll(async () => {
  await browser?.close();
  await stop();
  if (folder) rmSync(folder, { recursive: true, force: true, maxRetries: 5 });
});

/// Somebody with a browser of their own, as far as the server can tell.
async function visit(permissions = ["microphone"], from = browser) {
  const context = await from.newContext({ ignoreHTTPSErrors: true, permissions, locale: "en-US" });
  // The page keeps its connection to itself, but the test wants to know what goes over it.
  await context.addInitScript(() => {
    const peers: RTCPeerConnection[] = ((window as unknown as { peers: RTCPeerConnection[] }).peers = []);
    // As loud as it is, so that everybody knows what the gate makes of it.
    const media = navigator.mediaDevices;
    const real = media.getUserMedia.bind(media);
    media.getUserMedia = (wanted) =>
      real({ audio: { ...(wanted?.audio as MediaTrackConstraints), autoGainControl: false } });
    window.RTCPeerConnection = class extends RTCPeerConnection {
      constructor() {
        super();
        peers.push(this);
      }
    };
    window.AudioContext = class extends AudioContext {
      constructor() {
        super();
        (window as unknown as { audio: AudioContext }).audio = this;
      }
    };
  });
  const page = await context.newPage();
  page.on("pageerror", (e) => expect.soft(e.message, "error in the page").toBe(""));
  page.on("console", (m) => {
    if (m.type() === "error" && !m.text().startsWith("Failed to load resource"))
      expect.soft(m.text(), "error in the console").toBe("");
  });
  await expect(() => page.goto(address)).toPass();
  return page;
}

async function enter(name: string, permissions?: string[], from?: Browser) {
  const page = await visit(permissions, from);
  await page.getByLabel("Your name").fill(name);
  await page.getByRole("button", { name: "Join" }).click();
  await page.getByLabel("Server password").fill("party");
  await page.getByRole("button", { name: "Join" }).click();
  await expect(page.getByRole("heading", { level: 1, name: "OpenSpeak" })).toBeVisible();
  await expect(person(page, name)).toContainText("you");
  return page;
}

const channels = (page: Page) => page.getByRole("region", { name: "Channels" });
const person = (page: Page, name: string) => channels(page).getByRole("listitem").filter({ hasText: name }).last();
const inChannel = (page: Page, channel: string, name: string) =>
  channels(page).getByRole("listitem").filter({ has: page.getByRole("button", { name: channel, exact: true }) })
    .getByRole("listitem").filter({ hasText: name });

/// Packets of voice sent so far, and how much could be heard.
const traffic = (page: Page) => page.evaluate(async () => {
  const peer = (window as unknown as { peers: RTCPeerConnection[] }).peers.at(-1)!;
  let sent = 0, heard = 0;
  for (const s of (await peer.getStats()).values()) {
    if (s.type === "outbound-rtp") sent += s.packetsSent;
    if (s.type === "inbound-rtp") heard += s.totalAudioEnergy;
  }
  return { sent, heard };
});

test("people talk in the browser", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben")]);
  await expect(inChannel(anna, "Lobby", "Ben")).toBeVisible();

  // Each sees and hears when the other speaks, and that they stop.
  await expect(person(anna, "Ben")).toContainText("speaking");
  await expect(person(ben, "Anna")).toContainText("speaking");
  await expect(person(anna, "Ben")).not.toContainText("speaking");
  await expect.poll(async () => (await traffic(anna)).heard).toBeGreaterThan(0.001);

  // In a pause nothing is sent, or everybody would seem to speak all the time.
  await expect(person(ben, "Ben")).toContainText("speaking");
  await expect(person(ben, "Ben")).not.toContainText("speaking");
  const pause = await traffic(ben);
  await ben.waitForTimeout(800);
  expect((await traffic(ben)).sent - pause.sent).toBeLessThanOrEqual(2);

  await ben.getByRole("button", { name: "Mute microphone" }).click();
  await expect(person(anna, "Ben")).toContainText("muted");
  await ben.waitForTimeout(300); // The last word ends with a moment of silence.
  const muted = await traffic(ben);
  await ben.waitForTimeout(3200); // A whole round of the microphone.
  expect((await traffic(ben)).sent - muted.sent).toBeLessThanOrEqual(2);
  await ben.getByRole("button", { name: "Mute microphone" }).click();
  await expect(person(anna, "Ben")).toContainText("speaking");

  await ben.getByRole("button", { name: "Mute sound" }).click();
  await expect(person(anna, "Ben")).toContainText("sound off");
  await ben.getByRole("button", { name: "Mute sound" }).click();

  // In another channel they do not hear each other.
  await ben.getByRole("button", { name: "Talk", exact: true }).click();
  await expect(inChannel(anna, "Talk", "Ben")).toBeVisible();
  await expect(person(ben, "Ben")).toContainText("speaking");
  await expect(person(anna, "Ben")).not.toContainText("speaking");
  await ben.getByRole("button", { name: "Lobby", exact: true }).click();
  await expect(person(anna, "Ben")).toContainText("speaking");

  // Empty packets, with which browsers measure the bandwidth, would leave gaps in the voice of others.
  const metrics = await anna.request.get(new URL("/metrics", address).href,
    { headers: { Authorization: "Bearer numbers" } });
  expect(await metrics.text()).toContain("openspeak_voice_packets_rejected_total 0");

  await ben.getByRole("button", { name: "Leave" }).click();
  await expect(ben.getByLabel("Your name")).toHaveValue("Ben");
  await expect(channels(anna).getByText("Ben")).toHaveCount(0);
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("Firefox talks with the others", async () => {
  test.skip(!process.env.CI && !existsSync(firefox.executablePath()),
    "needs Firefox: npx playwright install firefox");
  // Its microphone hears a tone that never ends. It needs something to play sound on, as it starts
  // no sound at all otherwise.
  const fox = await firefox.launch({ channel: undefined, firefoxUserPrefs: {
    "media.navigator.streams.fake": true, "media.navigator.permission.disabled": true, "media.volume_scale": "0.0",
  } });
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben", [], fox)]);
  await expect(ben.getByText("Your browser has not started the sound")).toHaveCount(0);
  await expect(person(ben, "Ben")).toContainText("speaking");
  await expect(person(anna, "Ben")).toContainText("speaking");
  await expect(person(ben, "Anna")).toContainText("speaking");
  for (const page of [anna, ben])
    await expect.poll(async () => (await traffic(page)).heard).toBeGreaterThan(0.001);
  await ben.getByRole("button", { name: "Mute microphone" }).click();
  await expect(person(anna, "Ben")).not.toContainText("speaking");
  const muted = await traffic(ben);
  await ben.waitForTimeout(800);
  expect((await traffic(ben)).sent - muted.sent).toBeLessThanOrEqual(2);
  await Promise.all([anna.context().close(), fox.close()]);
});

test("whoever comes back is the same person", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben")]);
  await ben.reload();
  await expect(ben.getByLabel("Your name")).toHaveValue("Ben");
  await ben.getByRole("button", { name: "Join" }).click();
  await ben.getByLabel("Server password").fill("wrong");
  await ben.getByRole("button", { name: "Join" }).click();
  await expect(ben.getByRole("alert")).toContainText("The password is wrong.");
  await ben.getByLabel("Server password").fill("party");
  await ben.getByRole("button", { name: "Join" }).click();
  await expect(person(ben, "Ben")).toContainText("you");
  await expect(channels(anna).getByRole("button", { name: "Ben" })).toHaveCount(1);

  // Two tabs would throw each other out for ever if they tried to come back.
  const second = await ben.context().newPage();
  await second.goto(address);
  await second.getByRole("button", { name: "Join" }).click();
  await second.getByLabel("Server password").fill("party");
  await second.getByRole("button", { name: "Join" }).click();
  await expect(person(second, "Ben")).toContainText("you");
  await expect(ben.getByRole("alert")).toContainText("maybe in another tab");
  await expect(ben.getByRole("button", { name: "Join" })).toBeVisible();
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("without a microphone one can listen", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben", [])]);
  await expect(ben.getByText("Your browser does not allow the microphone")).toBeVisible();
  await expect(ben.getByRole("button", { name: "Mute microphone" })).toBeDisabled();
  await expect(person(ben, "Anna")).toContainText("speaking");
  await expect.poll(async () => (await traffic(ben)).heard).toBeGreaterThan(0.001);

  // Allowed after all.
  await ben.context().grantPermissions(["microphone"]);
  await ben.getByRole("button", { name: "Try again" }).click();
  await expect(ben.getByText("Your browser does not allow the microphone")).toHaveCount(0);
  await expect(person(anna, "Ben")).toContainText("speaking");
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("whoever is not heard is told", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben")]);
  await expect(person(anna, "Ben")).toContainText("speaking");
  // As in Firefox without a loudspeaker.
  await ben.evaluate(() => (window as unknown as { audio: AudioContext }).audio.suspend());
  await expect(ben.getByText("Your browser has not started the sound")).toBeVisible();
  await expect(person(anna, "Ben")).not.toContainText("speaking");
  await ben.getByRole("button", { name: "Try again" }).click();
  await expect(ben.getByText("Your browser has not started the sound")).toHaveCount(0);
  await expect(person(anna, "Ben")).toContainText("speaking");
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("people write to each other", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben")]);
  const write = async (page: Page, text: string) => {
    await page.getByLabel("Message").fill(text);
    await page.getByLabel("Message").press("Enter");
    await expect(page.getByLabel("Message")).toHaveValue("");
  };
  await write(anna, "Join <b>us</b> at https://example.org/game?map=1.");
  const line = ben.getByRole("log").getByRole("listitem").filter({ hasText: "Anna" });
  await expect(line).toContainText("Join <b>us</b> at https://example.org/game?map=1.");
  await expect(line.getByRole("link")).toHaveAttribute("href", "https://example.org/game?map=1");
  await expect(line.getByRole("link")).toHaveAttribute("rel", /noopener/);
  await expect(anna.getByRole("log").getByRole("listitem").filter({ hasText: "Anna" })).toHaveCount(1);

  // To one person, who sees that there is something new.
  await channels(ben).getByRole("button", { name: "Anna" }).click();
  await write(ben, "Only for you");
  const chat = anna.getByRole("region", { name: "Chat" });
  await expect(chat.getByRole("button", { name: /^Ben/ })).toContainText("1 new");
  await expect(anna).toHaveTitle(/^\(1\) /);
  await expect(anna.getByRole("log")).not.toContainText("Only for you");
  await chat.getByRole("button", { name: /^Ben/ }).click();
  await expect(anna.getByRole("log")).toContainText("Only for you");
  await expect(anna).toHaveTitle(/^OpenSpeak/);

  // The channel is another one, and what is written there is told apart.
  await chat.getByRole("button", { name: "Channel", exact: true }).click();
  await channels(anna).getByRole("button", { name: "Talk", exact: true }).click();
  await expect(anna.getByRole("log").getByRole("listitem").last()).toHaveText("In Talk");

  // Nobody to write to any more.
  await ben.getByRole("button", { name: "Leave" }).click();
  await chat.getByRole("button", { name: /^Ben/ }).click();
  await expect(anna.getByLabel("Message")).toBeDisabled();
  await expect(anna.getByPlaceholder("Ben is not here any more.")).toBeVisible();
  await anna.getByRole("button", { name: "Close the conversation with Ben" }).click();
  await expect(anna.getByLabel("Message")).toBeEnabled();

  // Whoever writes too quickly is told.
  for (let i = 0; i < 12; i++) await write(anna, `Line ${i}`);
  await expect(anna.getByRole("alert")).toContainText("You are writing too quickly");
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("a channel wants its password", async () => {
  const anna = await enter("Anna");
  // Somebody with the desktop client, who has made one.
  await anna.evaluate(async () => {
    const base64 = (bytes: ArrayBuffer) => btoa(String.fromCharCode(...new Uint8Array(bytes)));
    const socket = new WebSocket(`wss://${location.host}/ws`);
    const send = (type: string, data: object) => socket.send(JSON.stringify({ v: 2, type, data }));
    await new Promise<void>((done) => {
      socket.onmessage = async ({ data }) => {
        const message = JSON.parse(data as string);
        if (message.type === "challenge") {
          const { nonce, server_id } = message.data;
          const keys = await crypto.subtle.generateKey("Ed25519", false, ["sign", "verify"]) as CryptoKeyPair;
          const text = new TextEncoder().encode(`openspeak login v1\n${nonce}\n${server_id}`);
          send("hello", { nickname: "Olga", password: "party", identity: {
            public_key: base64(await crypto.subtle.exportKey("raw", keys.publicKey)),
            signature: base64(await crypto.subtle.sign("Ed25519", keys.privateKey, text)),
          } });
        }
        if (message.type === "welcome") send("create_channel", { name: "Secret", temporary: true, password: "sesame" });
        if (message.type === "channel_created") done();
      };
    });
    (window as unknown as { olga: WebSocket }).olga = socket;
  });
  const secret = channels(anna).getByRole("button", { name: "Secret needs a password" });
  await secret.click();
  const question = anna.getByRole("dialog", { name: "Password for Secret" });
  await expect(question.getByRole("alert")).toHaveCount(0);
  await question.getByLabel("Password").fill("wrong");
  await question.getByRole("button", { name: "Enter" }).click();
  await expect(question.getByRole("alert")).toHaveText("The password is wrong.");
  await question.getByLabel("Password").fill("sesame");
  await question.getByRole("button", { name: "Enter" }).click();
  await expect(question).toHaveCount(0);
  await expect(secret).toHaveAttribute("aria-current", "true");
  await anna.context().close();
});

test("everybody chooses when they are heard", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben")]);
  await expect(person(anna, "Ben")).toContainText("speaking");
  await ben.getByRole("button", { name: "Settings" }).click();
  const settings = ben.getByRole("dialog", { name: "Settings" });
  await expect(settings.getByLabel("Microphone").getByRole("option")).not.toHaveCount(1);

  // The voice is not that loud.
  await settings.getByLabel("Sensitivity").fill("-10");
  await ben.waitForTimeout(500);
  const quiet = await traffic(ben);
  await ben.waitForTimeout(3200); // A whole round of the microphone.
  expect((await traffic(ben)).sent - quiet.sent).toBeLessThanOrEqual(2);

  // With a key, everything is heard as long as it is held, and nothing otherwise.
  await settings.getByLabel("while I hold a key").check();
  await settings.getByLabel("Key", { exact: true }).click();
  await ben.keyboard.press("t");
  await expect(settings.getByLabel("Key", { exact: true })).toHaveText("t");
  await settings.getByRole("button", { name: "Close" }).click();
  await ben.keyboard.down("t");
  await expect(person(anna, "Ben")).toContainText("speaking");
  await anna.waitForTimeout(3000);
  await expect(person(anna, "Ben")).toContainText("speaking");
  await ben.keyboard.up("t");
  await expect(person(anna, "Ben")).not.toContainText("speaking");
  // While writing, it is a letter.
  await ben.getByLabel("Message").pressSequentially("ttt");
  await expect(ben.getByLabel("Message")).toHaveValue("ttt");
  await expect(person(ben, "Ben")).not.toContainText("speaking");

  // All of it is still there the next time.
  await ben.reload();
  await ben.getByRole("button", { name: "Join" }).click();
  await ben.getByLabel("Server password").fill("party");
  await ben.getByRole("button", { name: "Join" }).click();
  await ben.getByRole("button", { name: "Settings" }).click();
  await expect(settings.getByLabel("while I hold a key")).toBeChecked();
  await expect(settings.getByLabel("Key", { exact: true })).toHaveText("t");
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("the page comes back when the server does", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben")]);
  for (const page of [anna, ben]) await channels(page).getByRole("button", { name: "Talk", exact: true }).click();
  await ben.getByRole("button", { name: "Mute microphone" }).click();
  await anna.getByLabel("Message").fill("Before");
  await anna.getByLabel("Message").press("Enter");
  await expect(ben.getByRole("log")).toContainText("Before");
  await expect(anna.getByText("Voice is being connected…")).toHaveCount(0);

  await stop();
  await expect(anna.getByText("The connection is lost.")).toBeVisible();
  await expect(channels(anna).getByRole("button", { name: "Ben" })).toHaveCount(0);
  await expect(anna.getByRole("button", { name: "Send" })).toBeDisabled();
  start();
  await expect(anna.getByText("The connection is lost.")).toHaveCount(0, { timeout: 15000 });
  // Where they were and as they were, and they hear each other again.
  await expect(inChannel(anna, "Talk", "Ben")).toContainText("muted", { timeout: 15000 });
  await expect(ben.getByRole("log")).toContainText("Before");
  await expect(person(ben, "Anna")).toContainText("speaking");
  await expect.poll(async () => (await traffic(ben)).heard).toBeGreaterThan(0.001);
  await ben.getByRole("button", { name: "Mute microphone" }).click();
  await expect(person(anna, "Ben")).toContainText("speaking");

  // Whoever leaves in the meantime is not brought back.
  await stop();
  await expect(anna.getByText("The connection is lost.")).toBeVisible();
  await anna.getByRole("button", { name: "Leave" }).click();
  start();
  await expect(ben.getByText("The connection is lost.")).toHaveCount(0, { timeout: 15000 });
  await expect(anna.getByRole("button", { name: "Join" })).toBeVisible();
  await expect(channels(ben).getByRole("button", { name: "Anna" })).toHaveCount(0);
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("everything fits on a phone, in German and in the dark", async () => {
  const context = await browser.newContext({
    ignoreHTTPSErrors: true, permissions: ["microphone"], locale: "de-DE", colorScheme: "dark",
    viewport: { width: 360, height: 740 },
  });
  const page = await context.newPage();
  await page.goto(address);
  const fits = async () =>
    expect(await page.evaluate(() => document.documentElement.scrollWidth - innerWidth)).toBeLessThanOrEqual(0);
  await fits();
  await page.getByLabel("Dein Name").fill("Annabella Wolkenschieberin");
  await page.getByRole("button", { name: "Beitreten" }).click();
  await expect(page.getByRole("alert")).toHaveText("Dieser Server braucht ein Passwort.");
  await page.getByLabel("Serverpasswort").fill("party");
  await page.getByRole("button", { name: "Beitreten" }).click();
  await expect(page.getByText("Hier hat noch niemand geschrieben.")).toBeVisible();
  await page.getByLabel("Nachricht").fill("W".repeat(200));
  await page.getByRole("button", { name: "Senden" }).click();
  await expect(page.getByRole("log")).toContainText("WWW");
  await fits();
  await page.getByRole("button", { name: "Einstellungen" }).click();
  await expect(page.getByLabel("Empfindlichkeit")).toBeVisible();
  await fits();
  await context.close();
});

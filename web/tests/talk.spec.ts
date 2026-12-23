// People who talk along in real browsers, with a made-up microphone, over a real server. Needs the server
// built in release mode after the web interface, like admin.spec.ts.

import { type ChildProcess, spawn } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createServer } from "node:net";
import { networkInterfaces, tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { type Browser, type Page, chromium, expect, test } from "@playwright/test";

const root = resolve(import.meta.dirname, "../..");
const exe = process.platform === "win32" ? ".exe" : "";
const program =
  process.env.OPENSPEAK_SERVER ?? join(root, `server/target/release/openspeak-server${exe}`);

let server: ChildProcess;
let browser: Browser;
let folder: string;
let address: string;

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
  server = spawn(program, ["--no-database", "--listen", `${host}:${port}`, "--advertise-ip", host!,
    "--media-port", "0", "--no-files", "--password", "party"],
    { stdio: "ignore", cwd: folder, env: { ...process.env, OPENSPEAK_METRICS_TOKEN: "numbers" } });
  const file = join(folder, "voice.wav");
  writeFileSync(file, voice());
  browser = await chromium.launch({
    channel: process.env.OPENSPEAK_BROWSER ?? "msedge",
    // Nobody shall hear the test, least of all somebody who works on this computer.
    args: ["--use-fake-device-for-media-stream", `--use-file-for-fake-audio-capture=${file}`, "--mute-audio"],
  });
});

test.afterAll(async () => {
  await browser?.close();
  if (server && server.exitCode === null) {
    const exited = new Promise((done) => server.once("exit", done));
    server.kill();
    await exited;
  }
  if (folder) rmSync(folder, { recursive: true, force: true, maxRetries: 5 });
});

/// Somebody with a browser of their own, as far as the server can tell.
async function visit(permissions = ["microphone"]) {
  const context = await browser.newContext({ ignoreHTTPSErrors: true, permissions, locale: "en-US" });
  // The page keeps its connection to itself, but the test wants to know what goes over it.
  await context.addInitScript(() => {
    const peers: RTCPeerConnection[] = ((window as unknown as { peers: RTCPeerConnection[] }).peers = []);
    window.RTCPeerConnection = class extends RTCPeerConnection {
      constructor() {
        super();
        peers.push(this);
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

async function enter(name: string, permissions?: string[]) {
  const page = await visit(permissions);
  await page.getByLabel("Your name").fill(name);
  await page.getByRole("button", { name: "Join" }).click();
  await page.getByLabel("Server password").fill("party");
  await page.getByRole("button", { name: "Join" }).click();
  await expect(page.getByRole("heading", { level: 1, name: "OpenSpeak" })).toBeVisible();
  await expect(person(page, name)).toContainText("you");
  return page;
}

const person = (page: Page, name: string) => page.getByRole("listitem").filter({ hasText: name }).last();
const inChannel = (page: Page, channel: string, name: string) =>
  page.getByRole("listitem").filter({ has: page.getByRole("button", { name: channel, exact: true }) })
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
  await expect(anna.getByText("Ben")).toHaveCount(0);
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("whoever comes back is the same person", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben")]);
  await ben.reload();
  await expect(ben.getByLabel("Your name")).toHaveValue("Ben");
  await ben.getByRole("button", { name: "Join" }).click();
  await ben.getByLabel("Server password").fill("wrong");
  await ben.getByRole("button", { name: "Join" }).click();
  await expect(ben.getByRole("alert")).toContainText("wrong server password");
  await ben.getByLabel("Server password").fill("party");
  await ben.getByRole("button", { name: "Join" }).click();
  await expect(person(ben, "Ben")).toContainText("you");
  await expect(anna.getByRole("listitem").filter({ hasText: "Ben" }).filter({ hasNot: anna.getByRole("list") }))
    .toHaveCount(1);
  await Promise.all([anna.context().close(), ben.context().close()]);
});

test("without a microphone one can listen", async () => {
  const [anna, ben] = await Promise.all([enter("Anna"), enter("Ben", [])]);
  await expect(ben.getByText("Without a microphone you can only listen.")).toBeVisible();
  await expect(ben.getByRole("button", { name: "Mute microphone" })).toBeDisabled();
  await expect(person(ben, "Anna")).toContainText("speaking");
  await expect.poll(async () => (await traffic(ben)).heard).toBeGreaterThan(0.001);
  await Promise.all([anna.context().close(), ben.context().close()]);
});

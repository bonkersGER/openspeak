// Runs the finished plugin between a Stream Deck and an OpenSpeak that only pretend to be.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { createServer, type Server, type Socket } from "node:net";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { WebSocketServer, type WebSocket } from "ws";

const uuid = "io.github.bonkersger.openspeak";
const folder = fileURLToPath(new URL(`../${uuid}.sdPlugin/`, import.meta.url));
const pipe = `\\\\.\\pipe\\OpenSpeak-plugin-test-${process.pid}`;

type Message = Record<string, any>;

async function until(what: string, holds: () => boolean, ms = 8000): Promise<void> {
  for (const end = Date.now() + ms; !holds(); await new Promise((done) => setTimeout(done, 20)))
    if (Date.now() > end) assert.fail(`never happened: ${what}`);
}

class FakeOpenSpeak {
  readonly commands: Message[] = [];
  state: Message = { event: "state", allowed: true, connected: true, microphone: "on", sound: "on", camera: "off", share: "off", may: { camera: true, share: true } };
  refuse = "";
  readonly sockets = new Set<Socket>();
  #server: Server | undefined;

  async start(): Promise<void> {
    this.#server = createServer((socket) => {
      this.sockets.add(socket);
      socket.on("close", () => this.sockets.delete(socket)).on("error", () => {});
      socket.write(JSON.stringify(this.state) + "\n");
      let text = "";
      socket.setEncoding("utf8").on("data", (part: string) => {
        const lines = (text + part).split("\n");
        text = lines.pop()!;
        for (const line of lines) {
          const command = JSON.parse(line);
          this.commands.push(command);
          const answer = this.refuse ? { event: "refused", reason: this.refuse } : { event: "done" };
          socket.write(JSON.stringify({ ...answer, id: command.id }) + "\n");
        }
      });
    });
    await new Promise<void>((done) => this.#server!.listen(pipe, done));
  }
  change(state: Message): void {
    Object.assign(this.state, state);
    // In two parts, as a pipe may deliver it.
    const text = JSON.stringify(this.state) + "\n";
    for (const socket of this.sockets) {
      socket.write(text.slice(0, 30));
      setTimeout(() => socket.write(text.slice(30)), 20);
    }
  }
  async stop(): Promise<void> {
    for (const socket of this.sockets) socket.destroy();
    await new Promise((done) => (this.#server?.listening ? this.#server.close(done) : done(undefined)));
  }
}

test("the plugin shows OpenSpeak on the keys and passes on what is pressed", async (t) => {
  const deck = new WebSocketServer({ port: 0, host: "127.0.0.1" });
  await new Promise((done) => deck.on("listening", done));
  const told: Message[] = [];
  let plugin: WebSocket | undefined;
  deck.on("connection", (socket) => {
    plugin = socket;
    socket.on("message", (data) => told.push(JSON.parse(String(data))));
  });
  const info = {
    application: { font: "", language: "de", platform: "windows", platformVersion: "10", version: "7.1.0.0" },
    colors: {},
    devicePixelRatio: 1,
    devices: [{ id: "mini", name: "Mini", size: { columns: 3, rows: 2 }, type: 1 }],
    plugin: { uuid, version: "0.1.0.0" },
  };
  const { port } = deck.address() as { port: number };
  const child = spawn(
    process.execPath,
    ["bin/plugin.mjs", "-port", `${port}`, "-pluginUUID", "me", "-registerEvent", "registerPlugin", "-info", JSON.stringify(info)],
    { cwd: folder, env: { ...process.env, OPENSPEAK_TEST_PIPE: pipe }, stdio: "inherit" },
  );
  const openspeak = new FakeOpenSpeak();
  // Also after a failure, or what is left would keep the test from ending.
  t.after(() => {
    child.kill();
    for (const socket of deck.clients) socket.terminate();
    deck.close();
    return openspeak.stop();
  });

  const send = (event: string, name: string, payload: Message = {}, context = name) =>
    plugin!.send(
      JSON.stringify({
        event,
        action: `${uuid}.${name}`,
        context,
        device: "mini",
        payload: { controller: "Keypad", coordinates: { column: 0, row: 0 }, isInMultiAction: false, settings: {}, resources: {}, state: 0, ...payload },
      }),
    );
  const image = (context: string) => told.findLast((m) => m["event"] === "setImage" && m["context"] === context)?.["payload"].image;
  const state = (context: string) => told.findLast((m) => m["event"] === "setState" && m["context"] === context)?.["payload"].state;
  const shows = (context: string, name: string) => until(`${context} shows ${name}`, () => image(context) === `imgs/keys/${name}.svg`);
  // Not only the latest picture: on a busy computer, what is shown for a moment may be gone again.
  const answers = async (context: string, name: string, then: string) => {
    await until(`${context} answers ${name}`, () => told.some((m) => m["event"] === "setImage" && m["context"] === context && m["payload"].image === `imgs/keys/${name}.svg`));
    await shows(context, then);
  };
  const alerts = () => told.filter((m) => m["event"] === "showAlert").length;

  await until("registered", () => told.some((m) => m["event"] === "registerPlugin" && m["uuid"] === "me"));
  for (const name of ["microphone", "sound", "camera", "screen", "switch"]) send("willAppear", name);
  // OpenSpeak does not run yet: grey, and pressing says so.
  await shows("microphone", "microphone-none");
  send("keyDown", "microphone");
  await until("an alert", () => alerts() === 1);

  await openspeak.start();
  await shows("microphone", "microphone-on");
  await shows("camera", "camera-off");
  await shows("switch", "switch-none");

  send("keyDown", "microphone");
  await until("a command", () => openspeak.commands.length === 1);
  assert.equal(openspeak.commands[0]!["do"], "microphone");
  assert.equal(openspeak.commands[0]!["to"], "toggle");
  // Only OpenSpeak decides what is shown.
  assert.equal(image("microphone"), "imgs/keys/microphone-on.svg");
  openspeak.change({ microphone: "off", share: "on" });
  await shows("microphone", "microphone-off");
  assert.equal(state("microphone"), 1);
  await shows("screen", "screen-on");
  await shows("switch", "switch-on");
  assert.equal(alerts(), 1);

  send("keyDown", "switch");
  await until("a second command", () => openspeak.commands.length === 2);
  assert.deepEqual([openspeak.commands[1]!["do"], openspeak.commands[1]!["to"]], ["share", "front"]);
  // It is the same as before then, so for a moment it says how that went.
  await answers("switch", "switch-done", "switch-on");
  openspeak.refuse = "no-window";
  send("keyDown", "switch");
  send("keyDown", "camera");
  await Promise.all([answers("switch", "switch-failed", "switch-on"), answers("camera", "camera-off-failed", "camera-off")]);
  openspeak.refuse = "already-shared";
  send("keyDown", "switch");
  await answers("switch", "switch-same", "switch-on");
  assert.equal(alerts(), 1);
  openspeak.refuse = "";

  // In a multi action, what was chosen there counts.
  send("willAppear", "camera", { isInMultiAction: true }, "multi");
  send("keyDown", "camera", { isInMultiAction: true, userDesiredState: 1 }, "multi");
  await until("a chosen command", () => openspeak.commands.length === 6);
  assert.deepEqual([openspeak.commands[5]!["do"], openspeak.commands[5]!["to"]], ["camera", "on"]);
  // Its pictures are not seen there, so the sign has to say what went wrong.
  openspeak.refuse = "no-right";
  send("keyDown", "camera", { isInMultiAction: true, userDesiredState: 1 }, "multi");
  await until("an alert in a multi action", () => alerts() === 2);
  openspeak.refuse = "";

  // The same key on another page, and nothing said twice.
  send("willAppear", "microphone", {}, "second");
  await shows("second", "microphone-off");
  const before = told.length;
  openspeak.change({});
  await new Promise((done) => setTimeout(done, 200));
  assert.equal(told.length, before);

  // OpenSpeak ends and is started again.
  await openspeak.stop();
  await shows("microphone", "microphone-none");
  await shows("screen", "screen-none");
  await openspeak.start();
  await shows("microphone", "microphone-off");

  // With no key on show, it leaves OpenSpeak alone.
  for (const name of ["microphone", "sound", "camera", "screen", "switch"]) send("willDisappear", name);
  send("willDisappear", "microphone", {}, "second");
  send("willDisappear", "camera", { isInMultiAction: true }, "multi");
  await until("disconnected", () => openspeak.sockets.size === 0);

  // Pressed in the moment it appears, before there is a connection.
  const count = openspeak.commands.length;
  send("willAppear", "sound", { isInMultiAction: true }, "quick");
  send("keyDown", "sound", { isInMultiAction: true, userDesiredState: 1 }, "quick");
  await until("a quick command", () => openspeak.commands.length === count + 1);
  assert.equal(openspeak.commands.at(-1)!["to"], "off");
  assert.equal(alerts(), 2);
  assert.ok(!told.some((m) => m["event"] === "showOk"));
  await openspeak.stop();
});

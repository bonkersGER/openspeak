import assert from "node:assert/strict";
import { existsSync, readFileSync } from "node:fs";
import { test } from "node:test";

import { alreadyShared, keys, nothing, type State } from "../src/keys.ts";

const online: State = { ...nothing, allowed: true, connected: true, microphone: true, sound: true, mayCamera: true, mayShare: true };
const folder = new URL("../io.github.bonkersger.openspeak.sdPlugin/", import.meta.url);
const looks = (state: State) => keys.map((key) => key.look(state).image);

test("keys show what is on", () => {
  assert.deepEqual(looks(nothing), ["microphone-none", "sound-none", "camera-none", "screen-none", "switch-none"]);
  assert.deepEqual(looks(online), ["microphone-on", "sound-on", "camera-off", "screen-off", "switch-none"]);
  assert.deepEqual(looks({ ...online, microphone: false, sound: false, camera: true, share: true }), [
    "microphone-off",
    "sound-off",
    "camera-on",
    "screen-on",
    "switch-on",
  ]);
  // What is not allowed is grey, unless it is on and can be turned off.
  assert.deepEqual(looks({ ...online, mayCamera: false, mayShare: false }).slice(2, 4), ["camera-none", "screen-none"]);
  assert.equal(looks({ ...online, share: true, mayShare: false })[3], "screen-on");
});

test("keys answer in color", () => {
  const answers = (problem: string | undefined, state: State) => keys.map((key) => key.answer(problem, state));
  assert.deepEqual(answers(undefined, online), [undefined, undefined, undefined, undefined, "switch-done"]);
  // Never red for microphone and sound, where that means that they are off.
  assert.deepEqual(answers("no-window", online), [undefined, undefined, "camera-off-failed", "screen-off-failed", "switch-failed"]);
  assert.deepEqual(answers("no-answer", { ...online, camera: true, share: true }).slice(2), ["camera-on-failed", "screen-on-failed", "switch-failed"]);
  assert.equal(keys[4]!.answer(alreadyShared, { ...online, share: true }), "switch-same");
});

test("answers can be told apart without their color", () => {
  const drawn = (image: string) => readFileSync(new URL(`imgs/keys/${image}.svg`, folder), "utf8").replace(/#[0-9a-f]{6}/gi, "");
  for (const key of keys)
    for (const state of [online, { ...online, camera: true, share: true }]) {
      const images = [undefined, alreadyShared, "no-window"].map((problem) => key.answer(problem, state)).filter((image) => image !== undefined);
      const different = new Set([key.look(state).image, ...images]);
      assert.equal(new Set([...different].map(drawn)).size, different.size, key.name);
    }
});

test("keys fit the manifest", () => {
  const manifest = JSON.parse(readFileSync(new URL("manifest.json", folder), "utf8"));
  const german = JSON.parse(readFileSync(new URL("de.json", folder), "utf8"));
  assert.deepEqual(manifest.Actions.map((a: { UUID: string }) => a.UUID), keys.map((key) => `${manifest.UUID}.${key.name}`));
  for (const action of manifest.Actions) assert.equal(german[action.UUID].States.length, action.States.length);
  for (const key of keys)
    for (const state of [nothing, online, { ...online, microphone: false, sound: false, camera: true, share: true }]) {
      const look = key.look(state);
      assert.ok(existsSync(new URL(`imgs/keys/${look.image}.svg`, folder)), look.image);
      const action = manifest.Actions.find((a: { UUID: string }) => a.UUID.endsWith(`.${key.name}`));
      assert.ok(look.state < action.States.length);
      for (const image of [undefined, alreadyShared, "no-window"].map((problem) => key.answer(problem, state)))
        if (image) assert.ok(existsSync(new URL(`imgs/keys/${image}.svg`, folder)), image);
      // The number of a state means the same to the Stream Deck as to us.
      if (!look.image.endsWith("-none")) assert.equal(action.States[look.state].Image, `imgs/keys/${look.image}`);
    }
});

test("multi actions choose, single keys turn over", () => {
  const [microphone, sound, camera, screen, swap] = keys;
  assert.deepEqual(microphone!.command(), { do: "microphone", to: "toggle" });
  assert.deepEqual(microphone!.command(0), { do: "microphone", to: "on" });
  assert.deepEqual(microphone!.command(1), { do: "microphone", to: "off" });
  assert.deepEqual(sound!.command(1), { do: "sound", to: "off" });
  assert.deepEqual(camera!.command(1), { do: "camera", to: "on" });
  assert.deepEqual(screen!.command(0), { do: "share", to: "off" });
  assert.deepEqual(swap!.command(0), { do: "share", to: "front" });
});

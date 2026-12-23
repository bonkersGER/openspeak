// What this browser remembers, besides the key of the profile.

export interface Settings {
  name: string;
  /// Of the microphone; empty for the one the browser chooses.
  microphone: string;
  /// When to talk: while there is a voice, or while a key is held.
  mode: "voice" | "key";
  /// RMS level relative to full scale from which on something counts as a voice.
  threshold: number;
  /// As in KeyboardEvent.code, and what to call it.
  key: string;
  keyName: string;
  /// Of everybody together, from 0 to 1.
  volume: number;
}

/// The range of the meter, as in the desktop client.
export const QUIETEST = -70;
export const LOUDEST = -10;

const STORE = "openspeak-talk";
const FIRST: Settings =
  { name: "", microphone: "", mode: "voice", threshold: -45, key: "Space", keyName: "", volume: 1 };

/// Whatever is in the store may be from another version, or not from us at all.
function load(): Settings {
  try {
    const stored = JSON.parse(localStorage.getItem(STORE) ?? "{}") as Record<string, unknown>;
    const known = Object.entries(FIRST).map(([name, first]) =>
      [name, typeof stored[name] === typeof first ? stored[name] : first]);
    const all = Object.fromEntries(known) as Settings;
    return {
      ...all,
      mode: all.mode === "key" ? "key" : "voice",
      threshold: Math.min(LOUDEST, Math.max(QUIETEST, all.threshold)),
      volume: Math.min(1, Math.max(0, all.volume)),
    };
  } catch {
    return FIRST;
  }
}

export let settings = load();

export function keep(change: Partial<Settings>) {
  settings = { ...settings, ...change };
  try {
    localStorage.setItem(STORE, JSON.stringify(settings));
  } catch (e) {
    console.info("nothing can be kept here:", e);
  }
}

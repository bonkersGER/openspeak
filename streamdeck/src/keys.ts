// What each key shows and asks for. Knows neither the Stream Deck nor the pipe.

/** What OpenSpeak tells about itself, see docs/streamdeck-plan.md. */
export interface State {
  allowed: boolean;
  connected: boolean;
  microphone: boolean;
  sound: boolean;
  camera: boolean;
  share: boolean;
  mayCamera: boolean;
  mayShare: boolean;
}

/** While OpenSpeak does not run. */
export const nothing: State = {
  allowed: false,
  connected: false,
  microphone: false,
  sound: false,
  camera: false,
  share: false,
  mayCamera: false,
  mayShare: false,
};

export interface Command {
  do: "microphone" | "sound" | "camera" | "share";
  to: "on" | "off" | "toggle" | "front";
}

/** `state` is one of the two in the manifest, where 0 is how it usually is. */
export interface Look {
  state: 0 | 1;
  image: string;
}

export interface Key {
  /** The last part of the UUID in the manifest. */
  name: string;
  look(state: State): Look;
  /** `wanted` is the state chosen in a multi action; otherwise the key turns it over. */
  command(wanted?: number): Command;
  /** Looks the same after it has worked, so that has to be said. */
  confirms?: true;
  /** Pictures for answers that are no failure, shown for a moment instead of the warning sign. */
  answers?: Readonly<Record<string, string>>;
}

function toggle(name: string, what: Command["do"], usually: "on" | "off", on: (s: State) => boolean, can: (s: State) => boolean): Key {
  const other = usually === "on" ? "off" : "on";
  return {
    name,
    look(state) {
      if (!can(state)) return { state: 0, image: `${name}-none` };
      const changed = on(state) !== (usually === "on");
      return { state: changed ? 1 : 0, image: `${name}-${changed ? other : usually}` };
    },
    command: (wanted) => ({ do: what, to: wanted === undefined ? "toggle" : wanted === 0 ? usually : other }),
  };
}

export const keys: readonly Key[] = [
  toggle("microphone", "microphone", "on", (s) => s.microphone, (s) => s.connected),
  toggle("sound", "sound", "on", (s) => s.sound, (s) => s.connected),
  // What is on can always be turned off.
  toggle("camera", "camera", "off", (s) => s.camera, (s) => s.connected && (s.mayCamera || s.camera)),
  toggle("screen", "share", "off", (s) => s.share, (s) => s.connected && (s.mayShare || s.share)),
  {
    name: "switch",
    look: (state) => ({ state: 0, image: state.connected && state.share ? "switch-on" : "switch-none" }),
    command: () => ({ do: "share", to: "front" }),
    confirms: true,
    answers: { "already-shared": "switch-same" },
  },
];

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

/** Why nothing has changed, though nothing went wrong. */
export const alreadyShared = "already-shared";

export interface Key {
  /** The last part of the UUID in the manifest. */
  name: string;
  look(state: State): Look;
  /** `wanted` is the state chosen in a multi action; otherwise the key turns it over. */
  command(wanted?: number): Command;
  /**
   * The picture that answers a press for a moment. `problem` is why it has not worked, if so. Without
   * a picture, the usual one shows what has worked, and the sign of the Stream Deck what has not.
   */
  answer(problem: string | undefined, state: State): string | undefined;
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
    // What is usually on is red while it is off. Red for a failure would look as if nobody heard you.
    answer: (problem, state) => (problem !== undefined && usually === "off" ? `${name}-${on(state) ? "on" : "off"}-failed` : undefined),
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
    // Looks the same after it has worked, so that has to be said, too.
    answer: (problem) => (problem === undefined ? "switch-done" : problem === alreadyShared ? "switch-same" : "switch-failed"),
  },
];

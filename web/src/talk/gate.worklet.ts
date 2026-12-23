// Lets the microphone through while somebody speaks, and says when that starts and ends. Runs with the
// audio and not on a timer of the page: browsers slow those down in the background, which is where the page
// is during a game.
//
// Opus describes every packet by the ones before. If the first of a word was missing, all that follow
// would be distorted for everybody. So the sound comes out a moment after the news that it will, and the
// end of it is silence, from which the next word can go on.

// Not among the types of TypeScript, as it only exists in here.
declare const sampleRate: number;
declare function registerProcessor(name: string, processor: unknown): void;
declare class AudioWorkletProcessor {
  readonly port: MessagePort;
}

/// Told by the page.
export interface Order {
  /// Lets nothing through, whatever is heard.
  muted?: boolean;
  /// What opens the gate: a level from this many dB on, or whether a key is held.
  open?: number | boolean;
  /// Where else to say when it opens, instead of the one before.
  tell?: MessagePort;
}

/// How long to stay open after the voice, and after the key, which many let go too early. As in the desktop
/// client.
const HANGOVER_SECONDS = 0.3;
const RELEASE_SECONDS = 0.2;
/// Long enough to measure a level, short enough not to notice.
const FRAME_SECONDS = 0.01;
/// How much later the sound comes out: the frame that opened the gate, and time for the news to arrive.
const DELAY_SECONDS = 0.025;
const FADE_SECONDS = 0.005;
/// Silence at the end, before nothing is sent any more.
const TAIL_SECONDS = 0.1;

class Gate extends AudioWorkletProcessor {
  private readonly delayed = new Float32Array(Math.round(DELAY_SECONDS * sampleRate));
  private at = 0;
  private energy = 0;
  private samples = 0;
  /// How long the voice still counts as going on, and how long something is sent.
  private voice = 0;
  private sending = 0;
  private volume = 0;
  private open = false;
  private muted = false;
  /// Nothing before the page has said what.
  private opener: number | boolean = false;
  private listener: MessagePort | undefined;

  constructor() {
    super();
    this.port.onmessage = ({ data }) => {
      const { muted, open, tell } = data as Order;
      if (muted !== undefined) this.muted = muted;
      if (open !== undefined) this.opener = open;
      if (tell) {
        this.listener = tell;
        tell.postMessage(this.open); // Somebody may be speaking already.
      }
    };
  }

  process([input]: Float32Array[][], [output]: Float32Array[][]): boolean {
    const from = input?.[0];
    const to = output![0]!;
    const speaks = this.voice > 0 && !this.muted;
    const step = (speaks ? 1 : -1) / (FADE_SECONDS * sampleRate);
    for (let i = 0; i < to.length; i++) {
      const sample = from?.[i] ?? 0;
      this.energy += sample * sample;
      this.volume = Math.min(1, Math.max(0, this.volume + step));
      to[i] = this.delayed[this.at]! * this.volume;
      this.delayed[this.at] = sample;
      this.at = (this.at + 1) % this.delayed.length;
    }
    this.samples += to.length;
    if (this.samples >= sampleRate * FRAME_SECONDS) this.measure();
    return true;
  }

  private measure() {
    const seconds = this.samples / sampleRate;
    const level = 10 * Math.log10(Math.max(this.energy / this.samples, 1e-12));
    this.energy = this.samples = 0;
    const [opens, lasts] = typeof this.opener === "boolean"
      ? [this.opener, RELEASE_SECONDS] : [level >= this.opener, HANGOVER_SECONDS];
    this.voice = opens ? lasts : Math.max(0, this.voice - seconds);
    this.sending = this.voice > 0 && !this.muted ? TAIL_SECONDS : Math.max(0, this.sending - seconds);
    const open = this.sending > 0;
    if (open === this.open) return;
    this.open = open;
    this.port.postMessage(open);
    this.listener?.postMessage(open);
  }
}

registerProcessor("gate", Gate);

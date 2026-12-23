// The microphone and the gate behind it. Stays open while the connection to the server comes and goes, as
// browsers may ask again for every new one.

import type { Order } from "./gate.worklet";
import gateUrl from "./gate.worklet.ts?worker&url";

/// Why there is no sound from it, if there is none. "asleep": the browser has not started to work on sound,
/// which Firefox does not do on computers without a loudspeaker.
export type Trouble = "denied" | "missing" | "busy" | "asleep";

/// How long browsers may take for it.
const WAKING_MS = 3000;

export class Microphone {
  /// Also tells when it was pulled out.
  onTrouble: (trouble: Trouble | undefined) => void = () => {};
  /// Whether the gate is open.
  talking = false;

  private readonly audio = new AudioContext();
  private gate: AudioWorkletNode | undefined;
  private readonly meter = new AnalyserNode(this.audio, { fftSize: 1024 });
  private readonly behind = new MediaStreamAudioDestinationNode(this.audio, { channelCount: 1 });
  private source: MediaStreamAudioSourceNode | undefined;
  private silent = false;
  private fault: Trouble | undefined = "missing";
  private asleep = false;
  private waking: ReturnType<typeof setTimeout> | undefined;
  /// Counts how often one was chosen, as the answers may come in another order.
  private choice = 0;
  private closed = false;

  get trouble(): Trouble | undefined {
    return this.fault ?? (this.asleep ? "asleep" : undefined);
  }

  /// What is sent: there from the start, and silent as long as there is no microphone.
  get track() {
    return this.behind.stream.getAudioTracks()[0]!;
  }

  /// Call it from a click: without one, browsers neither record nor play anything.
  async open(device: string) {
    this.audio.onstatechange = () => this.look();
    this.look();
    // Not waited for: without a loudspeaker it may never start.
    void this.audio.resume();
    await this.audio.audioWorklet.addModule(gateUrl);
    this.gate = new AudioWorkletNode(this.audio, "gate", { channelCount: 1, channelCountMode: "explicit" });
    this.gate.port.onmessage = ({ data }) => {
      this.talking = data as boolean;
    };
    this.gate.connect(this.behind);
    navigator.mediaDevices.addEventListener("devicechange", this.plugged);
    await this.choose(device);
  }

  private readonly plugged = () => {
    if (this.fault === "missing") void this.choose("");
  };

  private look() {
    clearTimeout(this.waking);
    const tell = (asleep: boolean) => {
      if (this.asleep === asleep) return;
      this.asleep = asleep;
      this.onTrouble(this.trouble);
    };
    if (this.audio.state === "running") tell(false);
    else this.waking = setTimeout(() => tell(true), WAKING_MS);
  }

  /// Takes another one, or tries again. Without one, or without the permission, one can only listen.
  async choose(device: string) {
    const choice = ++this.choice;
    void this.audio.resume();
    let stream: MediaStream | undefined;
    let fault: Trouble | undefined;
    try {
      stream = await navigator.mediaDevices.getUserMedia({
        audio: {
          echoCancellation: true, noiseSuppression: true, autoGainControl: true,
          ...(device && { deviceId: { ideal: device } }),
        },
      });
    } catch (e) {
      console.info("no microphone:", e);
      const { name } = e as DOMException;
      fault = name === "NotAllowedError" ? "denied" : name === "NotFoundError" ? "missing" : "busy";
    }
    if (choice !== this.choice || this.closed) return stop(stream);
    this.release();
    if (stream) {
      const [track] = stream.getAudioTracks();
      // Pulled out. Maybe the browser has another one.
      track!.onended = () => void this.choose("");
      track!.enabled = !this.silent;
      this.source = this.audio.createMediaStreamSource(stream);
      this.source.connect(this.gate!);
      this.source.connect(this.meter);
    }
    this.fault = fault;
    this.onTrouble(this.trouble);
  }

  /// Those there are, with the names that browsers tell once one may be used.
  static async list() {
    const devices = await navigator.mediaDevices.enumerateDevices();
    return devices.filter((d) => d.kind === "audioinput" && d.deviceId && d.label);
  }

  /// The one in use.
  get device() {
    return this.source?.mediaStream.getAudioTracks()[0]?.getSettings().deviceId ?? "";
  }

  order(order: Order, transfer: Transferable[] = []) {
    this.gate?.port.postMessage(order, transfer);
  }

  /// Also switches off the light that says it is recording, in browsers that have one.
  setSilent(silent: boolean) {
    this.silent = silent;
    this.order({ muted: silent });
    for (const track of this.source?.mediaStream.getTracks() ?? []) track.enabled = !silent;
  }

  /// How loud it is right now, in dB relative to full scale.
  level() {
    const samples = new Float32Array(this.meter.fftSize);
    this.meter.getFloatTimeDomainData(samples);
    const energy = samples.reduce((sum, s) => sum + s * s, 0) / samples.length;
    return 10 * Math.log10(Math.max(energy, 1e-12));
  }

  close() {
    this.closed = true;
    this.audio.onstatechange = null;
    clearTimeout(this.waking);
    navigator.mediaDevices.removeEventListener("devicechange", this.plugged);
    this.release();
    void this.audio.close();
  }

  private release() {
    const { source } = this;
    if (!source) return;
    source.disconnect();
    source.mediaStream.getAudioTracks()[0]!.onended = null;
    stop(source.mediaStream);
    this.source = undefined;
  }
}

const stop = (stream?: MediaStream) => stream?.getTracks().forEach((track) => track.stop());

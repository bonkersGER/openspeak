// The WebRTC connection to the server: what the microphone hears goes out, what others say comes in.

import type { Microphone } from "./microphone";
import PausesWorker from "./pauses.worker.ts?worker";

/// How many people can be heard at once, as in the desktop client.
const SLOTS = 12;
const SPEAKING_INTERVAL = 100;
/// The page shows somebody as speaking for this long after their last packet.
const SPEAKING_TIMEOUT = 250;
/// Second sources of a packet tell how it was spoken. Sessions have higher numbers.
const MARKS = 3;

/// With these, Chromium measures the bandwidth with empty packets now and then. The server drops them, and
/// to everybody else it looks as if voice had been lost. For voice alone nothing needs measuring.
const PROBING = /^a=(?:rtcp-fb:\d+ transport-cc|extmap:\d+ \S*(?:transport-wide-cc|abs-send-time)\S*)\r\n/gm;

export interface Said {
  self: boolean;
  others: number[];
}

export class Voice {
  onSpeaking: (said: Said) => void = () => {};
  onReady: () => void = () => {};
  onLost: () => void = () => {};

  private readonly peer = new RTCPeerConnection();
  private readonly worker = new PausesWorker();
  private slots: { receiver: RTCRtpReceiver; player: HTMLAudioElement; packet: number; at: number }[] = [];
  private timer: ReturnType<typeof setInterval> | undefined;

  constructor(private readonly microphone: Microphone) {}

  /// The server takes one offer, so everything is in it from the start.
  async offer(): Promise<string> {
    const { sender } = this.peer.addTransceiver(this.microphone.track, { direction: "sendonly" });
    // The gate tells the worker itself: the page may be busy or slowed down in the background.
    const { port1, port2 } = new MessageChannel();
    sender.transform = new RTCRtpScriptTransform(this.worker, { gate: port2 }, [port2]);
    this.microphone.order({ tell: port1 }, [port1]);
    for (let i = 0; i < SLOTS; i++) {
      const { receiver } = this.peer.addTransceiver("audio", { direction: "recvonly" });
      const player = new Audio();
      player.srcObject = new MediaStream([receiver.track]);
      player.play().catch((e) => console.info("not playing:", e)); // Also when one leaves at once.
      this.slots.push({ receiver, player, packet: 0, at: -Infinity });
    }
    // Without this, browsers also offer formats that the server has to turn down.
    const opus = RTCRtpReceiver.getCapabilities("audio")?.codecs
      .filter((c) => c.mimeType.toLowerCase() === "audio/opus");
    if (opus?.length) for (const line of this.peer.getTransceivers()) line.setCodecPreferences?.(opus);
    this.peer.onconnectionstatechange = () => {
      if (this.peer.connectionState === "connected") this.onReady();
      if (this.peer.connectionState === "failed") this.onLost();
    };
    this.timer = setInterval(() => this.notice(), SPEAKING_INTERVAL);
    await this.peer.setLocalDescription();
    return this.peer.localDescription!.sdp.replace(PROBING, "");
  }

  async accept(sdp: string) {
    await this.peer.setRemoteDescription({ type: "answer", sdp });
  }

  setSound(deafened: boolean, volume: number) {
    for (const { player } of this.slots) {
      player.muted = deafened;
      player.volume = volume;
    }
  }

  close() {
    clearInterval(this.timer);
    this.peer.onconnectionstatechange = null;
    this.peer.close();
    for (const { player } of this.slots) player.srcObject = null;
    this.worker.terminate();
  }

  /// Finds out who is speaking. The server names them in every packet.
  private notice() {
    const now = performance.now();
    for (const slot of this.slots) {
      const latest = Math.max(0, ...slot.receiver.getContributingSources().map((s) => s.timestamp));
      // Compared with the one before instead of the time: browsers count from different moments.
      if (latest !== slot.packet) [slot.packet, slot.at] = [latest, now];
    }
    const others = this.slots.filter((s) => now - s.at < SPEAKING_TIMEOUT).flatMap((s) =>
      s.receiver.getContributingSources()
        .filter((c) => c.timestamp === s.packet && c.source > MARKS).map((c) => c.source));
    this.onSpeaking({ self: this.microphone.talking, others });
  }
}

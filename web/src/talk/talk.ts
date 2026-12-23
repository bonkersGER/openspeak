// The connection to the server and what goes on there, see docs/protocol.md. Only what the page needs:
// no screens, webcams, files or whispering of one's own.

import { type Said, Voice } from "./voice";
import { sign } from "./identity";
import { t } from "./texts";

export interface Channel {
  id: number;
  name: string;
  parent_id: number | null;
}

export interface User {
  session_id: number;
  nickname: string;
  channel_id: number;
  muted: boolean;
  deafened: boolean;
  away: boolean;
  silenced: boolean;
}

export interface Room {
  me: number;
  serverName: string;
  channels: Channel[];
  users: User[];
  /// Who is speaking right now, by session.
  speaking: ReadonlySet<number>;
  muted: boolean;
  deafened: boolean;
  /// Without a microphone one can still listen.
  microphone: boolean;
  /// Why the last thing one tried did not work.
  notice?: string;
}

export type State =
  | { phase: "outside"; error?: string; needsPassword?: boolean }
  | { phase: "joining"; needsPassword?: boolean }
  | { phase: "inside"; room: Room };

/// What the server says, as far as the page cares.
type Message =
  | { type: "challenge"; data: { nonce: string; server_id: string } }
  | { type: "welcome"; data: { session_id: number; server_name: string; channels: Channel[]; users: User[] } }
  | { type: "media_answer"; data: { sdp: string } }
  | { type: "server_renamed"; data: { name: string } }
  | { type: "user_joined"; data: { user: User } }
  | { type: "user_left"; data: { session_id: number } }
  | { type: "user_moved"; data: { session_id: number; channel_id: number } }
  | { type: "user_state"; data: { session_id: number; muted: boolean; deafened: boolean; away: boolean } }
  | { type: "user_silenced"; data: { session_id: number; silenced: boolean } }
  | { type: "channel_created" | "channel_changed"; data: { channel: Channel } }
  | { type: "channel_removed"; data: { channel_id: number } }
  | { type: "error"; data: { code: string; message: string } };

let state: State = { phase: "outside" };
let connection: Connection | undefined;
const watchers = new Set<() => void>();

export const current = () => state;
export function watch(changed: () => void) {
  watchers.add(changed);
  return () => void watchers.delete(changed);
}
function show(next: State) {
  state = next;
  for (const changed of watchers) changed();
}

/// Call it from a click: without one, browsers do not play anything.
export async function join(nickname: string, password: string) {
  if (state.phase !== "outside") return;
  const { needsPassword } = state;
  show({ phase: "joining", needsPassword });
  const voice = new Voice();
  try {
    await voice.open();
    connection = new Connection(voice, nickname, password, needsPassword);
  } catch (e) {
    console.error(e);
    voice.close();
    show({ phase: "outside", needsPassword, error: tooOld });
  }
}

export const leave = () => connection?.end();
export const enter = (channel: number) => connection?.send("join", { channel_id: channel });
export const setMuted = (muted: boolean) => connection?.setState({ muted });
export const setDeafened = (deafened: boolean) => connection?.setState({ deafened });

const tooOld = t("This browser is too old to join. Use a newer one, or OpenSpeak for Windows.");

class Connection {
  private readonly socket = new WebSocket(`${location.origin.replace("http", "ws")}/ws`);
  private room: Room | undefined;
  private ended = false;

  constructor(
    private readonly voice: Voice,
    private readonly nickname: string,
    private readonly password: string,
    private readonly neededPassword: boolean | undefined,
  ) {
    this.socket.onmessage = ({ data }) => this.receive(JSON.parse(data as string) as Message);
    this.socket.onclose = () =>
      this.end(this.room ? t("The connection to the server has ended.") : t("The server cannot be reached."));
    voice.onSpeaking = (said) => this.showSpeaking(said);
    voice.onLost = () =>
      this.end(t("The voice connection failed. Maybe the network does not let it through."));
  }

  send(type: string, data: object) {
    if (this.socket.readyState === WebSocket.OPEN) this.socket.send(JSON.stringify({ v: 2, type, data }));
  }

  end(error?: string, needsPassword = this.neededPassword) {
    if (this.ended) return;
    this.ended = true;
    this.socket.close();
    this.voice.close();
    connection = undefined;
    show({ phase: "outside", error, needsPassword });
  }

  setState(change: { muted?: boolean; deafened?: boolean }) {
    if (!this.room) return;
    const { muted, deafened } = { ...this.room, ...change };
    this.voice.setState(muted, deafened);
    this.send("set_state", { muted, deafened, away: false });
    this.update({ muted, deafened });
  }

  private update(change: Partial<Room>) {
    if (!this.room || this.ended) return;
    this.room = { ...this.room, ...change };
    show({ phase: "inside", room: this.room });
  }

  private changeUser(session: number, change: Partial<User>) {
    const users = this.room?.users.map((u) => (u.session_id === session ? { ...u, ...change } : u));
    this.update({ users });
  }

  private showSpeaking({ self, others }: Said) {
    if (!this.room) return;
    const speaking = new Set(others);
    if (self) speaking.add(this.room.me);
    const before = this.room.speaking;
    if (speaking.size !== before.size || [...speaking].some((s) => !before.has(s))) this.update({ speaking });
  }

  private receive({ type, data }: Message) {
    switch (type) {
      case "challenge":
        void sign(data).then(
          (identity) => this.send("hello", {
            nickname: this.nickname, identity, ...(this.password && { password: this.password }),
          }),
          (e) => {
            console.error(e);
            this.end(tooOld);
          },
        );
        break;
      case "welcome":
        this.room = {
          me: data.session_id,
          serverName: data.server_name,
          channels: data.channels,
          users: data.users,
          speaking: new Set(),
          muted: false,
          deafened: false,
          microphone: this.voice.microphone,
        };
        this.update({});
        this.voice.offer().then((sdp) => this.send("media_offer", { sdp }), (e) => {
          console.error(e);
          this.end(tooOld);
        });
        break;
      case "media_answer":
        this.voice.accept(data.sdp).catch((e) => {
          console.error(e);
          this.voice.onLost();
        });
        break;
      case "server_renamed":
        this.update({ serverName: data.name });
        break;
      case "user_joined": {
        const { user } = data;
        this.update({ users: [...this.others(user.session_id), user] });
        break;
      }
      case "user_left":
        this.update({ users: this.others(data.session_id) });
        break;
      case "user_moved":
        this.changeUser(data.session_id, { channel_id: data.channel_id });
        if (data.session_id === this.room?.me) this.update({ notice: undefined });
        break;
      case "user_state":
        this.changeUser(data.session_id, { muted: data.muted, deafened: data.deafened, away: data.away });
        break;
      case "user_silenced":
        this.changeUser(data.session_id, { silenced: data.silenced });
        break;
      case "channel_created":
      case "channel_changed": {
        const { channel } = data;
        const channels = this.room?.channels ?? [];
        const known = channels.some((c) => c.id === channel.id);
        this.update({ channels: known ? channels.map((c) => (c.id === channel.id ? channel : c)) : [...channels, channel] });
        break;
      }
      case "channel_removed":
        this.update({ channels: this.room?.channels.filter((c) => c.id !== data.channel_id) });
        break;
      case "error":
        this.refused(data.code, data.message);
        break;
    }
  }

  private others = (session: number) => this.room?.users.filter((u) => u.session_id !== session) ?? [];

  private refused(code: string, message: string) {
    if (code === "kicked") return this.end([t("You were thrown out."), message].join(" "));
    if (code === "banned") return this.end([t("You are banned from this server."), message].join(" "));
    if (this.room) return this.update({ notice: message });
    // Only accounts and bots are refused with this for other reasons.
    if (code === "authentication_failed")
      return this.end(this.password ? message : t("This server needs a password."), true);
    if (code === "unsupported_version")
      return this.end(t("The server only lets in people with OpenSpeak for Windows."));
    this.end(message);
  }
}

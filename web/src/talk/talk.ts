// What goes on at the server, see docs/protocol.md. Only what the page needs: no screens, webcams, files or
// whispering of one's own.

import { explain, tooOld, unreachable } from "./explain";
import { sign } from "./identity";
import { Microphone, type Trouble } from "./microphone";
import { type Settings, keep, settings } from "./settings";
import { t } from "./texts";
import { type Said, Voice } from "./voice";

export interface Channel {
  id: number;
  name: string;
  parent_id: number | null;
  /// Some only get in with a password.
  password?: boolean;
}

export interface User {
  session_id: number;
  nickname: string;
  account_id: number | null;
  fingerprint: string | null;
  channel_id: number;
  muted: boolean;
  deafened: boolean;
  away: boolean;
  silenced: boolean;
}

export interface Line {
  id: number;
  at: Date;
  /// Who wrote it. Without, it says to which channel the following ones belong.
  from?: string;
  mine?: boolean;
  announcement?: boolean;
  text: string;
}

export interface Conversation {
  /// CHANNEL, or that of the person.
  key: string;
  name: string;
  lines: Line[];
  unread: number;
}

type Permission = "speak" | "write";
interface Permissions {
  server: string[];
  /// Only where it differs.
  channels: { channel_id: number; permissions: string[] }[];
}

export interface Room {
  me: number;
  serverName: string;
  channels: Channel[];
  users: User[];
  permissions?: Permissions;
  /// Who is speaking right now, by session.
  speaking: ReadonlySet<number>;
  muted: boolean;
  deafened: boolean;
  /// Why there is no microphone. Without one can still listen.
  trouble?: Trouble;
  /// Whether voice gets through, or the server is gone and we try to get back.
  line: "connecting" | "ready" | "lost";
  /// The first one is that of the channel.
  conversations: Conversation[];
  selected: string;
  /// The channel that wants a password, and what was wrong with the last one.
  asking?: { channel: number; error?: string };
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
  | { type: "permissions"; data: Permissions }
  | { type: "media_answer"; data: { sdp: string } }
  | { type: "server_renamed"; data: { name: string } }
  | { type: "user_joined"; data: { user: User } }
  | { type: "user_left"; data: { session_id: number } }
  | { type: "user_moved"; data: { session_id: number; channel_id: number } }
  | { type: "user_state"; data: { session_id: number; muted: boolean; deafened: boolean; away: boolean } }
  | { type: "user_silenced"; data: { session_id: number; silenced: boolean } }
  | { type: "channel_created" | "channel_changed"; data: { channel: Channel } }
  | { type: "channel_removed"; data: { channel_id: number } }
  | { type: "channel_message"; data: { from: number; channel_id: number; text: string; bot_name?: string; announcement?: boolean } }
  | { type: "private_message"; data: { from: number; to: number; text: string; bot_name?: string } }
  | { type: "error"; data: { code: string; message: string } };

export const CHANNEL = "";
/// Of each conversation. The page would get slower and slower otherwise.
const MAX_LINES = 500;
const DELAYS_MS = [1000, 2000, 5000, 10000, 30000];
/// Refusals that may be over at the next attempt: the server may still hold the old connection, or not be
/// fully up yet.
const PASSING = ["nickname_in_use", "server_full", "too_many_attempts", "unavailable"];
/// After these the server ends the connection for good.
const FINAL = ["kicked", "banned", "flooding", "media_failed"];

let state: State = { phase: "outside" };
let talk: Talk | undefined;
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

/// Call it from a click: without one, browsers neither record nor play anything.
export async function join(nickname: string, password: string) {
  if (state.phase !== "outside") return;
  const { needsPassword } = state;
  keep({ name: nickname });
  show({ phase: "joining", needsPassword });
  let microphone: Microphone | undefined;
  try {
    microphone = new Microphone();
    await microphone.open(settings.microphone);
    talk = new Talk(microphone, nickname, password, needsPassword);
  } catch (e) {
    console.error(e);
    microphone?.close();
    // The part of the page that listens to the microphone is only fetched now.
    const missing = e instanceof DOMException && e.name === "AbortError";
    show({ phase: "outside", needsPassword, error: missing ? unreachable : tooOld });
  }
}

export const leave = () => talk?.end();
export const enter = (channel: number, password?: string) => talk?.enter(channel, password);
export const dismiss = () => talk?.update({ asking: undefined, notice: undefined });
export const setMuted = (muted: boolean) => talk?.setState({ muted });
export const setDeafened = (deafened: boolean) => talk?.setState({ deafened });
/// Whether the key is held, for those who talk with one.
export const hold = (held: boolean) => talk?.hold(held);
export const change = (changed: Partial<Settings>) => {
  keep(changed);
  talk?.apply();
};
export const chooseMicrophone = (device: string) => {
  keep({ microphone: device });
  void talk?.microphone.choose(device);
};
export const microphoneInUse = () => talk?.microphone.device ?? "";
export const level = () => talk?.microphone.level() ?? -Infinity;
export const write = (text: string) => talk?.write(text);
export const select = (key: string) => talk?.select(key);
export const writeTo = (user: User) => talk?.select(keyOf(user), user.nickname);
export const closeConversation = (key: string) => talk?.closeConversation(key);

/// Stays the same when somebody connects again, unlike the session, and nobody can take it over with the
/// name alone.
const keyOf = (user: User) => `${user.nickname}\n${user.fingerprint ?? user.account_id ?? ""}`;

export const channelOf = (room: Room) => room.users.find((u) => u.session_id === room.me)?.channel_id;
/// The person of a conversation, if they are here.
export const partner = (room: Room, key: string) => room.users.find((u) => keyOf(u) === key);

/// Whether one may do something in the channel, or without one, everywhere.
export function may(room: Room, permission: Permission, channel?: number) {
  const { permissions } = room;
  if (!permissions) return true;
  const here = permissions.channels.find((c) => c.channel_id === channel);
  return (here?.permissions ?? permissions.server).includes(permission);
}

/// From joining to leaving, over as many connections as it takes.
class Talk {
  private socket!: WebSocket;
  private voice: Voice | undefined;
  private room: Room | undefined;
  /// Whether the server has let us in, over this connection.
  private welcome = false;
  private ended = false;
  private held = false;
  private wasReady = false;
  private attempts = 0;
  private retry: ReturnType<typeof setTimeout> | undefined;
  /// Where to go back to after the connection was lost, and which channel was tried last.
  private wanted: number | undefined;
  private tried: number | undefined;
  private readonly passwords = new Map<number, string>();
  /// The channel the last line of the chat belongs to.
  private place: number | undefined;
  private lines = 0;

  constructor(
    readonly microphone: Microphone,
    private readonly nickname: string,
    private readonly password: string,
    private readonly neededPassword: boolean | undefined,
  ) {
    microphone.onTrouble = (trouble) => this.update({ trouble });
    document.addEventListener("visibilitychange", this.looked);
    this.connect();
  }

  end(error?: string, needsPassword = this.neededPassword) {
    if (this.ended) return;
    this.ended = true;
    document.removeEventListener("visibilitychange", this.looked);
    this.hangUp();
    this.microphone.close();
    talk = undefined;
    show({ phase: "outside", error, needsPassword });
  }

  update(change: Partial<Room>) {
    if (!this.room || this.ended) return;
    this.room = { ...this.room, ...change };
    show({ phase: "inside", room: this.room });
  }

  enter(channel: number, password = this.passwords.get(channel)) {
    if (password) this.passwords.set(channel, password);
    this.tried = channel;
    this.update({ notice: undefined });
    this.send("join", { channel_id: channel, ...(password && { password }) });
  }

  setState(change: { muted?: boolean; deafened?: boolean }) {
    this.update({ ...change, notice: undefined });
    this.apply();
    this.tellState();
  }

  hold(held: boolean) {
    if (held === this.held) return;
    this.held = held;
    this.apply();
  }

  /// Passes on what is set to those who need to know.
  apply() {
    if (!this.room) return;
    const { muted, deafened } = this.room;
    this.microphone.order({ open: settings.mode === "key" ? this.held : settings.threshold });
    this.microphone.setSilent(muted || deafened);
    this.voice?.setSound(deafened, settings.volume);
    this.update({});
  }

  write(text: string) {
    const channel = this.room && channelOf(this.room);
    const to = this.room && partner(this.room, this.room.selected);
    this.update({ notice: undefined });
    if (this.room?.selected === CHANNEL) this.send("send_channel_message", { channel_id: channel, text });
    else if (to) this.send("send_private_message", { session_id: to.session_id, text });
  }

  /// Opens a new conversation if `name` is given and there is none yet.
  select(key: string, name?: string) {
    if (!this.room) return;
    const { conversations } = this.room;
    const known = conversations.some((c) => c.key === key);
    if (!known && name === undefined) return;
    const all = known ? conversations : [...conversations, { key, name: name!, lines: [], unread: 0 }];
    this.update({ selected: key, conversations: all.map((c) => (c.key === key ? { ...c, unread: 0 } : c)) });
  }

  closeConversation(key: string) {
    if (!this.room || key === CHANNEL) return;
    const { conversations, selected } = this.room;
    this.update({
      conversations: conversations.filter((c) => c.key !== key),
      selected: selected === key ? CHANNEL : selected,
    });
  }

  private connect() {
    clearTimeout(this.retry);
    this.welcome = false;
    const socket = new WebSocket(`${location.origin.replace("http", "ws")}/ws`);
    this.socket = socket;
    socket.onmessage = ({ data }) => this.receive(JSON.parse(data as string) as Message);
    socket.onclose = () => this.lost();
  }

  private hangUp() {
    clearTimeout(this.retry);
    this.socket.onmessage = this.socket.onclose = null;
    this.socket.close();
    this.voice?.close();
    this.voice = undefined;
  }

  /// Tries to get back in, if we were in before.
  private lost() {
    if (this.ended) return;
    if (!this.room) return this.end(unreachable);
    this.hangUp();
    this.update({ line: "lost", users: [], speaking: new Set(), asking: undefined, notice: undefined });
    const delay = DELAYS_MS[Math.min(this.attempts++, DELAYS_MS.length - 1)];
    this.retry = setTimeout(() => this.connect(), delay);
  }

  /// Somebody looks at the page again. In the background, browsers slow down its timers a lot.
  private readonly looked = () => {
    if (document.hidden || !this.room) return;
    this.select(this.room.selected);
    if (this.room.line === "lost" && this.socket.readyState === WebSocket.CLOSED) this.connect();
  };

  private send(type: string, data: object) {
    if (this.welcome || type === "hello") this.socket.send(JSON.stringify({ v: 2, type, data }));
  }

  private tellState() {
    const { muted, deafened } = this.room!;
    this.send("set_state", { muted, deafened, away: false });
  }

  private changeUser(session: number, change: Partial<User>) {
    this.update({ users: this.room?.users.map((u) => (u.session_id === session ? { ...u, ...change } : u)) });
  }

  private readonly others = (session: number) =>
    this.room?.users.filter((u) => u.session_id !== session) ?? [];

  private showSpeaking({ self, others }: Said) {
    if (!this.room) return;
    const speaking = new Set(others);
    if (self) speaking.add(this.room.me);
    const before = this.room.speaking;
    if (speaking.size !== before.size || [...speaking].some((s) => !before.has(s))) this.update({ speaking });
  }

  private call() {
    const voice = new Voice(this.microphone);
    this.voice = voice;
    voice.onSpeaking = (said) => this.showSpeaking(said);
    voice.onReady = () => {
      this.attempts = 0;
      this.wasReady = true;
      this.update({ line: "ready" });
    };
    voice.onLost = () => {
      if (this.wasReady) this.lost();
      else this.end(t("The server answers, but voice does not get through. Its UDP port may be blocked by a firewall."));
    };
    voice.offer().then((sdp) => {
      if (this.voice === voice) this.send("media_offer", { sdp });
    }, (e) => {
      if (this.voice !== voice) return; // Left in the meantime.
      console.error(e);
      this.end(tooOld);
    });
  }

  private receive({ type, data }: Message) {
    switch (type) {
      case "challenge": {
        const { socket } = this;
        sign(data).then((identity) => {
          const { nickname, password } = this;
          if (socket === this.socket && socket.readyState === WebSocket.OPEN)
            this.send("hello", { nickname, identity, ...(password && { password }) });
        }, (e) => {
          console.error(e);
          this.end(tooOld);
        });
        break;
      }
      case "welcome": {
        this.welcome = true;
        const { session_id: me, server_name: serverName, channels, users } = data;
        this.room = {
          muted: false,
          deafened: false,
          trouble: this.microphone.trouble,
          conversations: [{ key: CHANNEL, name: "", lines: [], unread: 0 }],
          selected: CHANNEL,
          ...this.room,
          me, serverName, channels, users,
          permissions: undefined,
          speaking: new Set(),
          line: "connecting",
        };
        this.call();
        this.apply();
        if (this.room.muted || this.room.deafened) this.tellState();
        const here = channelOf(this.room);
        if (this.wanted !== undefined && this.wanted !== here && channels.some((c) => c.id === this.wanted))
          this.enter(this.wanted);
        else this.arrive(here);
        break;
      }
      case "permissions":
        this.update({ permissions: data });
        break;
      case "media_answer":
        this.voice?.accept(data.sdp).catch((e) => {
          console.error(e);
          this.voice?.onLost();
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
        if (data.session_id === this.room?.me) {
          this.update({ asking: undefined, notice: undefined });
          this.arrive(data.channel_id);
        }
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
      case "channel_message": {
        const { from, bot_name: bot, announcement, text } = data;
        this.enterPlace(data.channel_id);
        this.hear(CHANNEL, "", { from: bot ?? this.nameOf(from), mine: from === this.room?.me, announcement, text });
        break;
      }
      case "private_message": {
        const { from, to, bot_name: bot, text } = data;
        const mine = from === this.room?.me;
        const other = this.room?.users.find((u) => u.session_id === (mine ? to : from));
        const name = bot ?? other?.nickname ?? "?";
        this.hear(other ? keyOf(other) : `${name}\n`, name, { from: mine ? this.nickname : name, mine, text });
        break;
      }
      case "error":
        this.refused(data.code, data.message);
        break;
    }
  }

  private readonly nameOf = (session: number) =>
    this.room?.users.find((u) => u.session_id === session)?.nickname ?? "?";

  private arrive(channel: number | undefined) {
    this.tried = undefined;
    this.wanted = channel;
    this.enterPlace(channel);
  }

  /// Says in the chat of the channel which one it is from here on.
  private enterPlace(channel: number | undefined) {
    if (channel === undefined || channel === this.place) return;
    this.place = channel;
    this.hear(CHANNEL, "", { text: this.room?.channels.find((c) => c.id === channel)?.name ?? "?" });
  }

  private hear(key: string, name: string, said: Omit<Line, "id" | "at">) {
    if (!this.room) return;
    const line = { ...said, id: ++this.lines, at: new Date() };
    const before = this.room.conversations;
    const all = before.some((c) => c.key === key) ? before : [...before, { key, name, lines: [], unread: 0 }];
    const read = !said.from || said.mine || (key === this.room.selected && !document.hidden);
    this.update({
      conversations: all.map((c) => (c.key !== key ? c
        : { ...c, lines: [...c.lines, line].slice(-MAX_LINES), unread: read ? c.unread : c.unread + 1 })),
    });
  }

  private refused(code: string, message: string) {
    if (!this.welcome) {
      if (this.room && PASSING.includes(code)) return this.lost();
      if (this.room && code === "unsupported_version")
        return this.end(t("The server has a new version. Load this page again."));
      if (code === "authentication_failed")
        return this.end(this.password ? t("The password is wrong.") : t("This server needs a password."), true);
      return this.end(explain(code, message));
    }
    if (FINAL.includes(code)) return this.end(explain(code, message));
    const { tried } = this;
    if (tried !== undefined && (code === "channel_password" || (code === "too_many_attempts" && this.room?.asking))) {
      const error = this.passwords.has(tried) ? explain(code, message) : undefined;
      this.passwords.delete(tried);
      return this.update({ asking: { channel: tried, error } });
    }
    this.update({ notice: explain(code, message) });
  }
}

// Inside: the channels with the people in them, and what one can do.

import { useEffect, useState } from "react";
import { Chat } from "./chat";
import { Dialog } from "./dialog";
import type { Trouble } from "./microphone";
import { Options } from "./options";
import { settings } from "./settings";
import {
  type Channel, type Room, type User, channelOf, chooseMicrophone, dismiss, enter, hold, leave, may, setDeafened,
  setMuted, writeTo,
} from "./talk";
import { t } from "./texts";

function Person({ user, room }: { user: User; room: Room }) {
  const speaking = room.speaking.has(user.session_id);
  const me = user.session_id === room.me;
  const notes = [
    me && t("you"),
    speaking && t("speaking"),
    user.silenced && t("muted by a moderator"),
    user.deafened ? t("sound off") : user.muted && t("muted"),
    user.away && t("away"),
  ].filter(Boolean);
  return (
    <li className={speaking ? "speaking" : undefined}>
      <span className="light" aria-hidden />
      {me ? <span>{user.nickname}</span> : (
        <button type="button" title={t("Write to {name}", { name: user.nickname })} onClick={() => writeTo(user)}>
          {user.nickname}
        </button>
      )}
      {notes.length > 0 && <small className="quiet">{notes.join(", ")}</small>}
    </li>
  );
}

function ChannelTree({ room, parent, seen }: { room: Room; parent: number | null; seen: number[] }) {
  const channels = room.channels.filter((c) => c.parent_id === parent && !seen.includes(c.id));
  const mine = channelOf(room);
  if (!channels.length) return null;
  return (
    <ul className="rooms">
      {channels.map((channel: Channel) => (
        <li key={channel.id}>
          <button type="button" aria-current={channel.id === mine || undefined} disabled={room.line === "lost"}
            onClick={() => channel.id !== mine && enter(channel.id)}>
            {channel.name}{" "}
            {channel.password && <span className="tag">{t("needs a password")}</span>}
          </button>
          <ul className="people">
            {room.users.filter((u) => u.channel_id === channel.id)
              .sort((a, b) => a.nickname.localeCompare(b.nickname))
              .map((u) => <Person key={u.session_id} user={u} room={room} />)}
          </ul>
          <ChannelTree room={room} parent={channel.id} seen={[...seen, channel.id]} />
        </li>
      ))}
    </ul>
  );
}

function PasswordQuestion({ room, asking }: { room: Room; asking: NonNullable<Room["asking"]> }) {
  const [password, setPassword] = useState("");
  const channel = room.channels.find((c) => c.id === asking.channel)?.name ?? "";
  return (
    <Dialog title={t("Password for {channel}", { channel })} onClose={() => dismiss()}>
      <form onSubmit={(event) => {
        event.preventDefault();
        enter(asking.channel, password);
      }}>
        {asking.error && <p className="error" role="alert">{asking.error}</p>}
        <div className="field">
          <label htmlFor="channel-password">{t("Password")}</label>
          <input id="channel-password" type="password" required autoFocus autoComplete="off"
            value={password} onChange={(e) => setPassword(e.target.value)} />
        </div>
        <div className="buttons">
          <button type="button" onClick={() => dismiss()}>{t("Cancel")}</button>
          <button className="primary">{t("Enter")}</button>
        </div>
      </form>
    </Dialog>
  );
}

/// Talking with a key, while the page is in front. In a text field the key writes.
function useKey() {
  const { mode, key } = settings;
  useEffect(() => {
    if (mode !== "key") return;
    const writes = (target: EventTarget | null) =>
      target instanceof HTMLElement && target.matches("textarea, select, input:not([type=radio], [type=range])");
    const press = (event: KeyboardEvent) => {
      if (event.code !== key || writes(event.target) || event.ctrlKey && !event.code.startsWith("Control")) return;
      event.preventDefault(); // The space bar would scroll or click.
      hold(true);
    };
    const release = (event: KeyboardEvent) => {
      if (event.code !== key) return;
      if (!writes(event.target)) event.preventDefault();
      hold(false);
    };
    const away = () => hold(false);
    window.addEventListener("keydown", press);
    window.addEventListener("keyup", release);
    window.addEventListener("blur", away);
    return () => {
      window.removeEventListener("keydown", press);
      window.removeEventListener("keyup", release);
      window.removeEventListener("blur", away);
      hold(false);
    };
  }, [mode, key]);
}

const troubles: Record<Trouble, string> = {
  denied: t("Your browser does not allow the microphone, so you can only listen. Allow it next to the address of this page, then try again."),
  missing: t("No microphone was found, so you can only listen."),
  busy: t("The microphone cannot be used, so you can only listen. Maybe another program is using it."),
  asleep: t("Your browser has not started the sound, so nobody hears you. Are headphones or loudspeakers connected?"),
};

/// What one should know, most important first.
function Notes({ room }: { room: Room }) {
  if (room.line === "lost")
    return <p className="warning" role="status">{t("The connection is lost. Trying to get back in…")}</p>;
  const me = room.users.find((u) => u.session_id === room.me);
  return (
    <>
      {room.notice && <p className="error" role="alert">{room.notice}</p>}
      {room.line === "connecting" && <p className="quiet" role="status">{t("Voice is being connected…")}</p>}
      {room.trouble && (
        <div className="warning trouble">
          <p>{troubles[room.trouble]}</p>
          <button type="button" onClick={() => chooseMicrophone(settings.microphone)}>{t("Try again")}</button>
        </div>
      )}
      {me?.silenced ? <p className="warning">{t("A moderator has muted you. Nobody hears you.")}</p>
        : !may(room, "speak", me?.channel_id) &&
          <p className="warning">{t("You are not allowed to speak in this channel.")}</p>}
    </>
  );
}

export function Inside({ room }: { room: Room }) {
  const [options, setOptions] = useState(false);
  useKey();
  const unread = room.conversations.reduce((sum, c) => sum + c.unread, 0);
  useEffect(() => {
    document.title = `${unread ? `(${unread}) ` : ""}${room.serverName} – OpenSpeak`;
    return () => {
      document.title = "OpenSpeak";
    };
  }, [room.serverName, unread]);
  return (
    <main className="talk">
      <header>
        <h1>{room.serverName}</h1>
        <div className="buttons">
          <button type="button" aria-pressed={room.muted} disabled={!!room.trouble}
            onClick={() => setMuted(!room.muted)}>{t("Mute microphone")}</button>
          <button type="button" aria-pressed={room.deafened}
            onClick={() => setDeafened(!room.deafened)}>{t("Mute sound")}</button>
          <button type="button" onClick={() => setOptions(true)}>{t("Settings")}</button>
          <button type="button" onClick={() => leave()}>{t("Leave")}</button>
        </div>
        <Notes room={room} />
      </header>
      <section aria-label={t("Channels")}>
        <ChannelTree room={room} parent={null} seen={[]} />
      </section>
      <Chat room={room} />
      {room.asking && <PasswordQuestion key={room.asking.channel} room={room} asking={room.asking} />}
      {options && <Options room={room} onClose={() => setOptions(false)} />}
    </main>
  );
}

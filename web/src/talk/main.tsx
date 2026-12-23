// The web client: talking along in the browser, without installing anything. For now the bare minimum,
// see docs/webclient-plan.md.

import { StrictMode, useEffect, useState, useSyncExternalStore } from "react";
import { createRoot } from "react-dom/client";
import { type Channel, type Room, type State, type User, current, enter, join, leave, setDeafened, setMuted, watch } from "./talk";
import { t } from "./texts";
import "../style.css";
import "./talk.css";

const NAME = "openspeak-name";

function Entrance({ state }: { state: Exclude<State, { phase: "inside" }> }) {
  const [name, setName] = useState(() => localStorage.getItem(NAME) ?? "");
  const [password, setPassword] = useState("");
  const busy = state.phase === "joining";
  return (
    <main className="login">
      <h1>OpenSpeak</h1>
      <p className="quiet">{t("Talk along in the browser, without installing anything.")}</p>
      {state.phase === "outside" && state.error && <p className="error" role="alert">{state.error}</p>}
      <form onSubmit={(event) => {
        event.preventDefault();
        localStorage.setItem(NAME, name);
        void join(name, password);
      }}>
        <div className="field">
          <label htmlFor="name">{t("Your name")}</label>
          <input id="name" required maxLength={32} autoFocus autoComplete="nickname"
            value={name} onChange={(e) => setName(e.target.value)} />
        </div>
        {state.needsPassword && (
          <div className="field">
            <label htmlFor="password">{t("Server password")}</label>
            <input id="password" type="password" required autoFocus autoComplete="current-password"
              value={password} onChange={(e) => setPassword(e.target.value)} />
          </div>
        )}
        <button className="primary" disabled={busy}>{busy ? t("Joining…") : t("Join")}</button>
      </form>
    </main>
  );
}

function Person({ user, room }: { user: User; room: Room }) {
  const speaking = room.speaking.has(user.session_id);
  const notes = [
    user.session_id === room.me && t("you"),
    speaking && t("speaking"),
    user.silenced && t("muted by a moderator"),
    user.deafened ? t("sound off") : user.muted && t("muted"),
    user.away && t("away"),
  ].filter(Boolean);
  return (
    <li className={speaking ? "speaking" : undefined}>
      <span className="light" aria-hidden />
      {user.nickname}
      {notes.length > 0 && <small className="quiet">{notes.join(", ")}</small>}
    </li>
  );
}

function ChannelTree({ room, parent, seen }: { room: Room; parent: number | null; seen: number[] }) {
  const channels = room.channels.filter((c) => c.parent_id === parent && !seen.includes(c.id));
  const mine = room.users.find((u) => u.session_id === room.me)?.channel_id;
  if (!channels.length) return null;
  return (
    <ul className="channels">
      {channels.map((channel: Channel) => (
        <li key={channel.id}>
          <button type="button" aria-current={channel.id === mine || undefined}
            onClick={() => channel.id !== mine && enter(channel.id)}>
            {channel.name}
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

function Inside({ room }: { room: Room }) {
  useEffect(() => {
    document.title = `${room.serverName} – OpenSpeak`;
    return () => {
      document.title = "OpenSpeak";
    };
  }, [room.serverName]);
  return (
    <main className="talk">
      <h1>{room.serverName}</h1>
      <div className="buttons">
        <button type="button" aria-pressed={room.muted} disabled={!room.microphone}
          onClick={() => setMuted(!room.muted)}>{t("Mute microphone")}</button>
        <button type="button" aria-pressed={room.deafened}
          onClick={() => setDeafened(!room.deafened)}>{t("Mute sound")}</button>
        <button type="button" onClick={() => leave()}>{t("Leave")}</button>
      </div>
      {!room.microphone && <p className="warning">{t("Without a microphone you can only listen.")}</p>}
      {room.notice && <p className="error" role="alert">{room.notice}</p>}
      <section aria-label={t("Channels")}>
        <ChannelTree room={room} parent={null} seen={[]} />
      </section>
    </main>
  );
}

function App() {
  const state = useSyncExternalStore(watch, current);
  return state.phase === "inside" ? <Inside room={state.room} /> : <Entrance state={state} />;
}

createRoot(document.getElementById("root")!).render(<StrictMode><App /></StrictMode>);

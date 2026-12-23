// Before joining: a name, and the password if the server wants one.

import { useState } from "react";
import { settings } from "./settings";
import { type State, join } from "./talk";
import { t } from "./texts";

const WINDOWS = "https://github.com/bonkersGER/openspeak/releases/latest";

export function Entrance({ state }: { state: Exclude<State, { phase: "inside" }> }) {
  const [name, setName] = useState(settings.name);
  const [password, setPassword] = useState("");
  const busy = state.phase === "joining";
  return (
    <main className="login">
      <h1>OpenSpeak</h1>
      <p className="quiet">{t("Talk along in the browser, without installing anything.")}</p>
      {state.phase === "outside" && state.error && <p className="error" role="alert">{state.error}</p>}
      <form onSubmit={(event) => {
        event.preventDefault();
        void join(name.trim(), password);
      }}>
        <div className="field">
          <label htmlFor="name">{t("Your name")}</label>
          {/* Not only spaces, which the server would refuse. */}
          <input id="name" required maxLength={32} pattern=".*\S.*" autoFocus autoComplete="nickname"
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
      <p className="hint">
        {t("Your browser will ask for the microphone. If you do not allow it, you can only listen.")}
      </p>
      <p className="hint">
        <a href={WINDOWS} target="_blank" rel="noopener noreferrer">{t("OpenSpeak for Windows")}</a>{" "}
        {t("also shares screens and webcams, and talks at the press of a key during games.")}
      </p>
      <p className="hint"><a href="/admin/">{t("Manage this server")}</a></p>
    </main>
  );
}

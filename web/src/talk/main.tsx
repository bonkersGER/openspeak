// The web client: talking along in the browser, without installing anything. See docs/webclient-plan.md.

import { StrictMode, useSyncExternalStore } from "react";
import { createRoot } from "react-dom/client";
import { Entrance } from "./entrance";
import { Inside } from "./room";
import { current, watch } from "./talk";
import "../style.css";
import "./talk.css";

function App() {
  const state = useSyncExternalStore(watch, current);
  return state.phase === "inside" ? <Inside room={state.room} /> : <Entrance state={state} />;
}

createRoot(document.getElementById("root")!).render(<StrictMode><App /></StrictMode>);

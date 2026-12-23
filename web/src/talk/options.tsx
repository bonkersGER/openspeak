// The settings: which microphone, when one is heard, and how loud the others are.

import { useEffect, useRef, useState } from "react";
import { Dialog } from "./dialog";
import { Microphone } from "./microphone";
import { LOUDEST, QUIETEST, settings } from "./settings";
import { type Room, change, chooseMicrophone, level, microphoneInUse } from "./talk";
import { t } from "./texts";

/// How much of the bar a level fills, from 0 to 1.
const part = (db: number) => Math.min(1, Math.max(0, (db - QUIETEST) / (LOUDEST - QUIETEST)));

function Meter() {
  const bar = useRef<HTMLDivElement>(null);
  useEffect(() => {
    let frame = 0;
    let shown = 0;
    const draw = () => {
      const now = level();
      // Falls slowly, or nobody could see how far it went.
      shown = Math.max(part(now), shown - 0.02);
      bar.current!.style.transform = `scaleX(${shown})`;
      bar.current!.dataset.open = String(shown >= part(settings.threshold));
      frame = requestAnimationFrame(draw);
    };
    draw();
    return () => cancelAnimationFrame(frame);
  }, []);
  return <div className="meter" aria-hidden><div ref={bar} /></div>;
}

function KeyChoice() {
  const [waiting, setWaiting] = useState(false);
  return (
    <div className="field">
      <label htmlFor="key">{t("Key")}</label>
      <button id="key" type="button" aria-describedby="key-hint" onClick={() => setWaiting(true)}
        onBlur={() => setWaiting(false)}
        onKeyDown={(event) => {
          if (!waiting || event.key === "Tab" || event.key === "Escape") return;
          event.preventDefault();
          setWaiting(false);
          change({ key: event.code, keyName: event.key.trim() });
        }}
        // Browsers click on buttons when the space bar is let go.
        onKeyUp={(event) => event.code === "Space" && event.preventDefault()}>
        {waiting ? t("Press a key…") : settings.keyName || t("Space bar")}
      </button>
      <p className="hint" id="key-hint">
        {t("The browser only notices the key while this page is in front. During a game, choose “when I speak”.")}
      </p>
    </div>
  );
}

export function Options({ room, onClose }: { room: Room; onClose: () => void }) {
  const [microphones, setMicrophones] = useState<MediaDeviceInfo[]>([]);
  useEffect(() => {
    const look = () => void Microphone.list().then(setMicrophones, () => setMicrophones([]));
    look();
    navigator.mediaDevices.addEventListener("devicechange", look);
    return () => navigator.mediaDevices.removeEventListener("devicechange", look);
  }, [room.trouble]);
  // One that is not plugged in right now stays remembered.
  const chosen = microphones.some((m) => m.deviceId === settings.microphone) ? settings.microphone : "";
  const used = microphones.find((m) => m.deviceId === microphoneInUse());
  return (
    <Dialog title={t("Settings")} onClose={onClose}>
      <div className="options">
        <div className="field">
          <label htmlFor="microphone">{t("Microphone")}</label>
          <select id="microphone" value={chosen} disabled={!microphones.length}
            onChange={(e) => chooseMicrophone(e.target.value)}>
            <option value="">{t("Chosen by the browser")}</option>
            {microphones.filter((m) => m.deviceId !== "default" && m.deviceId !== "communications").map((m) =>
              <option key={m.deviceId} value={m.deviceId}>{m.label}</option>)}
          </select>
          {!chosen && used && <p className="hint">{used.label}</p>}
        </div>
        <fieldset>
          <legend>{t("I am heard")}</legend>
          {(["voice", "key"] as const).map((mode) => (
            <label className="check" key={mode}>
              <input type="radio" name="mode" checked={settings.mode === mode} onChange={() => change({ mode })} />
              {mode === "voice" ? t("when I speak") : t("while I hold a key")}
            </label>
          ))}
        </fieldset>
        {settings.mode === "voice" ? (
          <div className="field">
            <label htmlFor="threshold">{t("Sensitivity")}</label>
            <Meter />
            <input id="threshold" type="range" min={QUIETEST} max={LOUDEST} aria-describedby="threshold-hint"
              aria-valuetext={`${settings.threshold} dB`}
              value={settings.threshold} onChange={(e) => change({ threshold: Number(e.target.value) })} />
            <p className="hint" id="threshold-hint">
              {room.muted || room.deafened ? t("Your microphone is muted.")
                : t("Set the slider so that the bar passes it when you speak, and stays left of it otherwise.")}
            </p>
          </div>
        ) : <KeyChoice />}
        <div className="field">
          <label htmlFor="volume">{t("Volume of the others")}</label>
          <input id="volume" type="range" min={0} max={100} aria-valuetext={`${Math.round(settings.volume * 100)} %`}
            value={Math.round(settings.volume * 100)}
            onChange={(e) => change({ volume: Number(e.target.value) / 100 })} />
        </div>
      </div>
      <div className="buttons">
        <button type="button" className="primary" onClick={onClose}>{t("Close")}</button>
      </div>
    </Dialog>
  );
}

// Building blocks shared by the pages.

import { type ReactNode, type SubmitEvent, useEffect, useId, useRef, useState } from "react";
import { ApiError, type Status } from "./api";
import { t } from "./i18n";

export function Page(props: { title: string; action?: ReactNode; children: ReactNode }) {
  return (
    <>
      <header className="page-head">
        <h1>{props.title}</h1>
        {props.action}
      </header>
      {props.children}
    </>
  );
}

/// Browsers let pages copy only if they came encrypted or from this computer.
export function CopyButton({ text }: { text: string }) {
  const [copied, setCopied] = useState<string>();
  if (!navigator.clipboard) return null;
  return (
    <button type="button" onClick={() =>
      void navigator.clipboard.writeText(text).then(() => setCopied(text), () => setCopied(undefined))}>
      {copied === text ? t("Copied") : t("Copy")}
    </button>
  );
}

export function ErrorNote({ children }: { children?: string }) {
  return children ? (
    <p className="error" role="alert">
      {children}
    </p>
  ) : null;
}

/// Shows an error above data that may be out of date, and a hint while there is none.
export function Loaded<T>(props: {
  from: { data?: T; error?: string };
  children: (data: T) => ReactNode;
}) {
  const { data, error } = props.from;
  return (
    <>
      <ErrorNote>{error}</ErrorNote>
      {data !== undefined ? props.children(data) : !error && <p className="quiet">{t("Loading…")}</p>}
    </>
  );
}

export function Field(props: {
  label: string;
  hint?: string;
  children: (attributes: { id: string; "aria-describedby"?: string }) => ReactNode;
}) {
  const id = useId();
  const hint = `${id}-hint`;
  return (
    <div className="field">
      <label htmlFor={id}>{props.label}</label>
      {props.children(props.hint ? { id, "aria-describedby": hint } : { id })}
      {props.hint && (
        <p className="hint" id={hint}>
          {props.hint}
        </p>
      )}
    </div>
  );
}

/// Runs something that can fail, and keeps the error and whether it is still running.
export function useAction() {
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string>();
  const run = async (action: () => Promise<void>) => {
    setBusy(true);
    setError(undefined);
    try {
      await action();
    } catch (e) {
      setError((e as Error).message);
    } finally {
      setBusy(false);
    }
  };
  return { busy, error, run };
}

/// A modal window with a form. Stays open with an explanation if `onSubmit` fails.
export function Dialog(props: {
  title: string;
  action: string;
  danger?: boolean;
  wide?: boolean;
  onSubmit: (form: FormData) => Promise<void>;
  onClose: () => void;
  children?: ReactNode;
}) {
  const dialog = useRef<HTMLDialogElement>(null);
  const title = useId();
  const { busy, error, run } = useAction();
  useEffect(() => dialog.current?.showModal(), []);
  const submit = (event: SubmitEvent<HTMLFormElement>) => {
    event.preventDefault();
    const form = new FormData(event.currentTarget);
    void run(async () => {
      await props.onSubmit(form);
      dialog.current?.close();
    });
  };
  return (
    <dialog ref={dialog} className={props.wide ? "wide" : undefined} onClose={props.onClose} aria-labelledby={title}>
      <form onSubmit={submit}>
        <h2 id={title}>{props.title}</h2>
        {props.children}
        <ErrorNote>{error}</ErrorNote>
        <div className="buttons">
          <button type="button" onClick={() => dialog.current?.close()}>
            {t("Cancel")}
          </button>
          <button className={props.danger ? "danger" : "primary"} disabled={busy}>
            {props.action}
          </button>
        </div>
      </form>
    </dialog>
  );
}

/// The window that is open, if any. `show` opens one, `close` goes into its `onClose`.
export function useDialog() {
  const [open, setOpen] = useState<ReactNode>(null);
  return { open, show: setOpen, close: () => setOpen(null) };
}

interface Somebody {
  id: number;
  name: string;
}

/// Who is ticked in a list, by id, to do something with all of them.
export function useTicked() {
  const [ticked, setTicked] = useState<ReadonlySet<number>>(new Set());
  const tick = (ids: number[], on: boolean) =>
    setTicked((before) => {
      const after = new Set(before);
      for (const id of ids)
        if (on) after.add(id);
        else after.delete(id);
      return after;
    });
  /// What this returns does something with each of them, one after the other, and goes on after those
  /// the server refuses, whom the error names. They stay ticked, and trying again takes only them.
  const forEach = <T extends Somebody>(people: T[]) => {
    let left = people;
    return async (action: (one: T) => Promise<unknown>) => {
      const refused = new Map<string, string[]>();
      for (const one of left) {
        try {
          await action(one);
        } catch (e) {
          // Nobody else would fare better, or nobody else is meant.
          if (people.length === 1 || (e instanceof ApiError && ["unreachable", "not_authenticated"].includes(e.code)))
            throw e;
          const reason = (e as Error).message;
          refused.set(reason, [...(refused.get(reason) ?? []), one.name]);
          continue;
        }
        left = left.filter((other) => other !== one);
        tick([one.id], false);
      }
      if (refused.size > 0)
        throw new Error([...refused].map(([reason, names]) =>
          t("Not done for {names}: {reason}", { names: names.join(", "), reason })).join(" "));
    };
  };
  return { ticked, tick, clear: () => setTicked(new Set()), forEach };
}
export type Ticked = ReturnType<typeof useTicked>;

/// Ticks everybody in `ids`; in between while only some of them are.
export function TickBox(props: { of: Ticked; ids: number[]; label?: string }) {
  const { ids } = props;
  const count = ids.filter((id) => props.of.ticked.has(id)).length;
  return (
    <input type="checkbox" aria-label={props.label} title={props.label} disabled={ids.length === 0}
      checked={count > 0 && count === ids.length}
      ref={(box) => {
        if (box) box.indeterminate = count > 0 && count < ids.length;
      }}
      onChange={(e) => props.of.tick(ids, e.target.checked)} />
  );
}

/// What can be done with everybody who is ticked. Below the list, so that it does not move.
export function TickedBar(props: { of: Ticked; count: number; children: ReactNode }) {
  if (props.count === 0) return null;
  return (
    <div className="ticked" role="group" aria-label={t("With everybody selected")}>
      <strong role="status">{t("Selected: {count}", { count: props.count })}</strong>
      {props.children}
      <button onClick={props.of.clear}>{t("Clear selection")}</button>
    </div>
  );
}

/// Whom a dialog is about, as some of them may be out of sight.
export function Names({ of }: { of: Somebody[] }) {
  return <p className="names">{of.map((one) => one.name).join(", ")}</p>;
}

export function NameField(props: { label?: string; value?: string }) {
  return (
    <Field label={props.label ?? t("Name")}>
      {(a) => (
        <input {...a} name="name" required maxLength={32} defaultValue={props.value} autoFocus
          autoComplete="off" />
      )}
    </Field>
  );
}

/// The 6 digits from an authenticator app. Phones offer to fill them in themselves.
export function CodeInput(props: { id: string; "aria-describedby"?: string; autoFocus?: boolean }) {
  return (
    <input {...props} name="code" required inputMode="numeric" pattern="[0-9 ]{6,7}" maxLength={7}
      autoComplete="one-time-code" />
  );
}

/// A QR code from rows of modules, true for dark, with the white border scanners need.
export function QrCode(props: { rows: boolean[][]; label: string }) {
  const border = 4;
  const size = props.rows.length + 2 * border;
  const dark = props.rows.flatMap((row, y) =>
    row.map((on, x) => (on ? `M${x + border} ${y + border}h1v1h-1z` : "")),
  );
  return (
    <svg className="qr" viewBox={`0 0 ${size} ${size}`} role="img" aria-label={props.label}
      shapeRendering="crispEdges">
      <rect width={size} height={size} fill="#fff" />
      <path d={dark.join("")} fill="#000" />
    </svg>
  );
}

export const textOf = (form: FormData, name: string) => String(form.get(name) ?? "");

/// The symbols of somebody's groups, next to the name.
export function Badges({ user }: { user: Status["users"][number] }) {
  const badges = user.badges ?? [];
  return (
    <>
      {user.admin && !badges.some((b) => b.admin) && <AdminBadge />}
      {badges.map((b, i) => (
        <img key={i} className="badge" src={`/api/v1/icons/${b.icon}`} alt={b.name} title={b.name} />
      ))}
    </>
  );
}

function AdminBadge() {
  return (
    <svg className="badge admin" viewBox="0 0 24 24" role="img" aria-label={t("Administrator")}>
      <title>{t("Administrator")}</title>
      <path d="M12 3l7.5 2.8v5.2c0 4.9-3.1 8.2-7.5 10-4.4-1.8-7.5-5.1-7.5-10V5.8z" />
      <path d="M8.8 11.8l2.3 2.3 4.2-4.4" />
    </svg>
  );
}

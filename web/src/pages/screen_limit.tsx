import type { ReactNode } from "react";
import { t } from "../i18n";
import { Dialog, Field, textOf } from "../ui";

/// How a limit of a group or account is shown: missing means the server's applies.
export const screenLimitText = (kbps: number | null) =>
  kbps === null ? t("Default") : t("{count} Mbit/s", { count: kbps / 1000 });

/// Sets or removes what the screens of a group or of accounts may use instead of the server's limit.
export function ScreenLimitDialog(props: {
  title: string;
  explanation: string;
  kbps: number | null;
  onClose: () => void;
  onSave: (limit: { screen_kbps: number | null }) => Promise<unknown>;
  children?: ReactNode;
}) {
  return (
    <Dialog
      title={props.title}
      action={t("Save")}
      onClose={props.onClose}
      onSubmit={async (form) => {
        const mbps = textOf(form, "mbps").trim();
        const screen_kbps = mbps === "" ? null : Math.round(Number(mbps) * 1000);
        await props.onSave({ screen_kbps });
      }}
    >
      {props.children}
      <p>{props.explanation}</p>
      <Field label={t("Most a shared screen may use (Mbit/s)")}
        hint={t("Empty for the limit of the groups or the server. Applies at once, also to screens being shared.")}>
        {(a) => (
          <input {...a} name="mbps" type="number" min={0.5} max={50} step={0.5} autoFocus
            defaultValue={props.kbps === null ? "" : props.kbps / 1000} />
        )}
      </Field>
    </Dialog>
  );
}

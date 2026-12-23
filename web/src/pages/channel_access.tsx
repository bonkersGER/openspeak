// Who gets into a channel: everybody, or some groups and whoever knows the password, or only those
// with permissions of their own for it.

import { useState } from "react";
import { type Account, type Channel, type Group, type Rule, call } from "../api";
import { either, t } from "../i18n";
import { Dialog, Field } from "../ui";
import { accountName } from "./rules";

type Access = "open" | "restricted" | "private";
interface People {
  rules: Rule[];
  groups: Group[];
  accounts: Account[];
}

const accessOf = (channel: Channel): Access =>
  !channel.inherit ? "private" : channel.restricted ? "restricted" : "open";

/// The rules that let somebody into this very channel.
const lettingIn = (channel: Channel, rules: Rule[]) =>
  rules.filter((r) => r.channel_id === channel.id && r.permission === "join" && r.allow);
const groupsIn = (channel: Channel, { rules, groups }: People) => {
  const subjects = lettingIn(channel, rules).map((r) => r.subject);
  return groups.filter((g) => subjects.some((s) => s.kind === "group" && s.id === g.id));
};
const accountsIn = (channel: Channel, { rules, accounts }: People) => {
  const subjects = lettingIn(channel, rules).map((r) => r.subject);
  return accounts.filter((a) => subjects.some((s) => s.kind === "account" && s.id === a.id)).map(accountName);
};

/// For a restricted channel, such as "Restricted: Clan or password". `people` are missing for those
/// who may not see the rules.
export function restrictedText(channel: Channel, people?: People): string {
  if (!people)
    return channel.password
      ? t("Restricted: only some groups can join, or whoever knows the password")
      : t("Restricted: only some groups can join");
  const everyone = lettingIn(channel, people.rules).some((r) => r.subject.kind === "everyone");
  const who = [
    ...(everyone ? [t("Everyone")] : []),
    ...groupsIn(channel, people).map((g) => g.name),
    ...accountsIn(channel, people),
    ...(channel.password ? [t("password")] : []),
  ];
  return who.length ? t("Restricted: {who}", { who: either(who) }) : t("Restricted: only administrators");
}

/// `around` is the name of the channel it is in. Everybody arrives in the `first` one.
export function AccessDialog(props: {
  channel: Channel;
  first: boolean;
  around?: string;
  people: People;
  onClose: () => void;
  onSaved: () => void;
}) {
  const { channel, people } = props;
  const [access, setAccess] = useState(accessOf(channel));
  const [chosen, setChosen] = useState(() => groupsIn(channel, people).map((g) => g.id));
  const [password, setPassword] = useState("");
  const [removed, setRemoved] = useState(false);
  const others = accountsIn(channel, people);
  const locked = !removed && (channel.password || password !== "");

  const save = async () => {
    const body: { access: Access; groups?: number[]; password?: string } = { access };
    if (access === "restricted") {
      body.groups = chosen;
      // Without it, the server keeps the one there is.
      if (removed) body.password = "";
      else if (password) body.password = password;
    }
    await call("PUT", `/channels/${channel.id}/access`, body);
    props.onSaved();
  };
  const choice = (value: Access, text: string, disabled = false) => (
    <label className="check">
      <input type="radio" name="access" value={value} checked={access === value} disabled={disabled}
        onChange={() => setAccess(value)} />
      {text}
    </label>
  );

  return (
    <Dialog title={t("Access to {name}", { name: channel.name })} action={t("Save")} onClose={props.onClose}
      onSubmit={save}>
      <fieldset>
        <legend className="hidden">{t("Access")}</legend>
        {choice("open", props.around
          ? t("Open: whoever gets into {name}", { name: props.around })
          : t("Open: whoever may join channels on this server"))}
        {choice("restricted", t("Restricted: some groups, or whoever knows a password"), props.first)}
        {choice("private", t("Private: every permission on its own, under Permissions"))}
      </fieldset>
      {props.first && <p className="hint">{t("Users arrive here, so this channel cannot be restricted.")}</p>}

      {access === "restricted" && (
        <>
          <fieldset>
            <legend>{t("Groups that get in")}</legend>
            {people.groups.map((group) => (
              <label key={group.id} className="check">
                <input type="checkbox" checked={chosen.includes(group.id)}
                  onChange={(e) => setChosen(e.target.checked
                    ? [...chosen, group.id]
                    : chosen.filter((id) => id !== group.id))} />
                {group.name}
              </label>
            ))}
          </fieldset>
          {others.length > 0 && (
            <p className="hint">
              {t("Also let in by a rule of their own: {who}. You can change that under Permissions.",
                { who: others.join(", ") })}
            </p>
          )}
          <Field label={t("Password")}
            hint={t("Lets in everybody else who knows it. These groups and administrators do not need it.")}>
            {(a) => (
              // Readable, as it is meant to be passed on.
              <input {...a} value={password} disabled={removed} minLength={4} maxLength={128} autoComplete="off"
                placeholder={channel.password ? t("Set. Type another one to change it.") : t("None")}
                onChange={(e) => setPassword(e.target.value)} />
            )}
          </Field>
          {channel.password && (
            <label className="check">
              <input type="checkbox" checked={removed} onChange={(e) => setRemoved(e.target.checked)} />
              {t("Remove the password")}
            </label>
          )}
          {!chosen.length && !others.length && !locked && (
            <p className="warning">{t("Like this, only administrators get in.")}</p>
          )}
          <p className="hint">
            {t("Whoever is inside and no longer gets in goes to the first channel. With a new password everybody stays, and needs it the next time.")}
          </p>
        </>
      )}
      {access === "private" && (
        <p className="hint">
          {t("Afterwards only people with a permission for this channel can join, and admins. Set it up under Permissions.")}
        </p>
      )}
      {access !== "restricted" && channel.password && (
        <p className="warning">{t("The password of the channel is removed.")}</p>
      )}
    </Dialog>
  );
}

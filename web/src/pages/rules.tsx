import { useState } from "react";
import {
  type Account,
  type Channel,
  type Explanation,
  type Group,
  type Permission,
  type Rule,
  type Subject,
  call,
  channelPermissions,
  permissions,
  useData,
} from "../api";
import { limiting, nested, pathOf } from "../channels";
import { type Text, t } from "../i18n";
import { ErrorNote, Field, Loaded, Page, useAction } from "../ui";

export const permissionTexts: Record<Permission, Text> = {
  join: "Join channels",
  speak: "Speak in channels",
  whisper: "Whisper to people and channels",
  write: "Write messages",
  share_screen: "Share the screen",
  webcam: "Show the webcam",
  send_files: "Send files",
  priority_speaker: "Speak with priority",
  manage_channels: "Create, rename and delete channels",
  move_users: "Move people",
  create_temporary_channels: "Create temporary channels",
  kick: "Remove people from the server",
  ban: "Ban people",
  manage_accounts: "Manage accounts",
  manage_permissions: "Manage groups and permissions",
  view_audit_log: "Read the audit log",
  mute_users: "Mute others",
  manage_server: "Change server settings",
};

/// Names of profiles are not unique, and somebody could call themselves like somebody else.
export const accountName = (a: Account) =>
  a.fingerprint ? `${a.name} · ${a.fingerprint}` : a.bot ? `${a.name} (${t("bot")})` : a.name;

// Subjects as values of a select element: "everyone", "group:1" or "account:1".
const encode = (s: Subject) => (s.kind === "everyone" ? s.kind : `${s.kind}:${s.id}`);
function decode(value: string): Subject {
  const [kind, id] = value.split(":");
  return kind === "group" || kind === "account" ? { kind, id: Number(id) } : { kind: "everyone" };
}

/// Everyone first, then groups, then accounts, each by name and then by channel.
function sorted(rules: Rule[], names: Map<string, string>) {
  const kinds = ["everyone", "group", "account"];
  const name = (rule: Rule) => names.get(encode(rule.subject)) ?? "";
  return [...rules].sort(
    (a, b) =>
      kinds.indexOf(a.subject.kind) - kinds.indexOf(b.subject.kind) ||
      name(a).localeCompare(name(b)) ||
      (a.channel_id ?? 0) - (b.channel_id ?? 0) ||
      permissions.indexOf(a.permission) - permissions.indexOf(b.permission),
  );
}

/// State that survives changing pages, and that other pages can set for their links.
function useRemembered(key: string, initial: string) {
  const [value, setValue] = useState(() => sessionStorage.getItem(key) ?? initial);
  const set = (value: string) => {
    sessionStorage.setItem(key, value);
    setValue(value);
  };
  return [value, set] as const;
}

const choices = [
  { value: true, text: "Allow" },
  { value: null, text: "No rule" },
  { value: false, text: "Deny" },
] as const;

export function Rules() {
  const rules = useData<Rule[]>("/rules");
  const groups = useData<Group[]>("/groups");
  const accounts = useData<Account[]>("/accounts");
  const channels = useData<Channel[]>("/channels");
  const [wantedSubject, setSubject] = useRemembered("subject", "everyone");
  const [wantedPlace, setPlace] = useRemembered("place", "");
  const { busy, error, run } = useAction();

  const names = new Map<string, string>([["everyone", t("Everyone")]]);
  for (const g of groups.data ?? []) names.set(`group:${g.id}`, g.name);
  for (const a of accounts.data ?? []) names.set(`account:${a.id}`, accountName(a));
  const channel = channels.data?.find((c) => String(c.id) === wantedPlace);
  // What was chosen before may have been deleted.
  const subject = names.has(wantedSubject) ? wantedSubject : "everyone";
  const place = channel ? wantedPlace : "";
  const channelId = channel?.id ?? null;

  const account = subject.startsWith("account:") ? subject.slice(8) : null;
  const explanations = useData<Explanation[]>(
    account && `/accounts/${account}/permissions${place && `?channel_id=${place}`}`,
  );

  const placeName = (id: number | null) =>
    id === null ? t("Whole server") : pathOf(channels.data ?? [], id);
  const describe = (rule: Rule) =>
    `${names.get(encode(rule.subject)) ?? ""}, ${placeName(rule.channel_id)}`;

  const set = (permission: Permission, allow: boolean | null) =>
    run(async () => {
      try {
        await call("PUT", "/rules", {
          subject: decode(subject), channel_id: channelId, permission, allow,
        });
      } finally {
        rules.reload();
        explanations.reload();
      }
    });

  return (
    <Page title={t("Permissions")}>
      <p className="quiet">
        {t("Deny always wins, wherever it is set. Without any rule, the answer is no.")}
      </p>
      <ErrorNote>{error ?? groups.error ?? accounts.error ?? channels.error ?? explanations.error}</ErrorNote>
      <Loaded from={groups.data && accounts.data && channels.data ? rules : { error: rules.error }}>
        {(rules) => (
          <>
            <fieldset className="row">
              <legend className="hidden">{t("Who and where")}</legend>
              <Field label={t("Who")}>
                {(a) => (
                  <select {...a} value={subject} onChange={(e) => setSubject(e.target.value)}>
                    <option value="everyone">{t("Everyone")}</option>
                    <optgroup label={t("Groups")}>
                      {groups.data?.map((g) => (
                        <option key={g.id} value={`group:${g.id}`}>{g.name}</option>
                      ))}
                    </optgroup>
                    <optgroup label={t("Accounts")}>
                      {accounts.data?.map((a) => (
                        <option key={a.id} value={`account:${a.id}`}>{accountName(a)}</option>
                      ))}
                    </optgroup>
                  </select>
                )}
              </Field>
              <Field label={t("Where")}>
                {(a) => (
                  <select {...a} value={place} onChange={(e) => setPlace(e.target.value)}>
                    <option value="">{t("Whole server")}</option>
                    <optgroup label={t("Channels")}>
                      {nested(channels.data ?? []).map(({ channel, depth }) => (
                        <option key={channel.id} value={channel.id}>
                          {"\u2003".repeat(depth) + channel.name}
                        </option>
                      ))}
                    </optgroup>
                  </select>
                )}
              </Field>
            </fieldset>
            {channel && !channel.inherit && (
              <p>
                {t("This channel is private: what is allowed elsewhere does not count here, only what is denied.")}
              </p>
            )}
            {channel?.inherit && channel.restricted && (
              <p>
                {t("This channel is restricted: being allowed to join elsewhere does not count here, everything else does. Choose groups and a password under Channels.")}
              </p>
            )}
            {channel?.inherit && channel.parent_id !== null && (
              <p>
                {t("The rules for {name} count here as well.", { name: placeName(channel.parent_id) })}
              </p>
            )}
            <div className="scroll">
              <table>
                <thead>
                  <tr>
                    <th>{t("Permission")}</th>
                    <th>{t("Rule")}</th>
                    {account && <th>{t("Result")}</th>}
                  </tr>
                </thead>
                <tbody>
                  {(channel ? channelPermissions : permissions).map((permission) => {
                    const rule = rules.find(
                      (r) =>
                        encode(r.subject) === subject &&
                        r.channel_id === channelId &&
                        r.permission === permission,
                    );
                    const result = explanations.data?.find((e) => e.permission === permission);
                    return (
                      <tr key={permission}>
                        <th scope="row">
                          {t(permissionTexts[permission])}
                          {permission === "manage_permissions" && (
                            <p className="hint">
                              {t("Whoever has this can get every other permission.")}
                            </p>
                          )}
                        </th>
                        <td>
                          <div className="choice" role="radiogroup" aria-busy={busy}
                            aria-label={t(permissionTexts[permission])}>
                            {choices.map(({ value, text }) => (
                              <label key={text} data-choice={text}>
                                <input type="radio" name={permission}
                                  checked={(rule?.allow ?? null) === value}
                                  onChange={() => busy || void set(permission, value)} />
                                {t(text)}
                              </label>
                            ))}
                          </div>
                        </td>
                        {account && (
                          <td>
                            {result && (
                              <>
                                {result.allowed ? t("Allowed") : t("Not allowed")}
                                <p className="hint">
                                  {result.rule
                                    ? t("through {rule}", { rule: describe(result.rule) })
                                    : permission === "join" && limiting(channels.data ?? [], channelId)?.password
                                      ? t("only with the password")
                                      : t("no rule allows it")}
                                </p>
                              </>
                            )}
                          </td>
                        )}
                      </tr>
                    );
                  })}
                </tbody>
              </table>
            </div>

            <h2>{t("All rules")}</h2>
            <div className="scroll">
              <table>
                <thead>
                  <tr>
                    <th>{t("Who")}</th>
                    <th>{t("Where")}</th>
                    <th>{t("Permission")}</th>
                    <th>{t("Rule")}</th>
                    <th>{t("Actions")}</th>
                  </tr>
                </thead>
                <tbody>
                  {sorted(rules, names).map((rule) => (
                    <tr key={`${encode(rule.subject)} ${rule.channel_id} ${rule.permission}`}>
                      <td>{names.get(encode(rule.subject))}</td>
                      <td>{placeName(rule.channel_id)}</td>
                      <td>{t(permissionTexts[rule.permission])}</td>
                      <td>{rule.allow ? t("Allow") : <strong>{t("Deny")}</strong>}</td>
                      <td className="actions">
                        <button
                          onClick={() => {
                            setSubject(encode(rule.subject));
                            setPlace(rule.channel_id === null ? "" : String(rule.channel_id));
                            scrollTo({ top: 0 });
                          }}
                        >
                          {t("Edit")}
                        </button>
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          </>
        )}
      </Loaded>
    </Page>
  );
}

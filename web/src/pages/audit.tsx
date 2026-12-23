import { useState } from "react";
import { type AuditEntry, type Permission, call, useData } from "../api";
import { type Text, dateText, durationText, t } from "../i18n";
import { ErrorNote, Loaded, Page, useAction } from "../ui";
import { permissionTexts } from "./rules";
import { screenLimitText } from "./screen_limit";

const PAGE = 50;

function title({ action, details }: AuditEntry): string {
  const simple: Record<string, Text> = {
    create_account: "Account created",
    create_bot: "Bot created",
    renew_bot_key: "Bot key renewed",
    set_password: "Password changed",
    set_two_factor: details.enabled ? "Authenticator app set up" : "Authenticator app turned off",
    lock_two_factor: "Locked for 15 minutes: too many wrong codes, with the right password",
    log_in: "Logged in to the web interface",
    set_disabled: details.disabled ? "Account disabled" : "Account enabled",
    delete_account: "Account deleted",
    hand_over: "Handed over to a new profile",
    set_membership: details.member ? "Added to group" : "Removed from group",
    create_group: "Group created",
    rename_group: "Group renamed",
    delete_group: "Group deleted",
    set_group_icon: details.icon ? "Group icon changed" : "Group icon removed",
    create_channel: "Channel created",
    rename_channel: "Channel renamed",
    set_inherit: details.inherit ? "Channel made public" : "Channel made private",
    set_access: details.access === "restricted" ? "Channel restricted"
      : details.access === "open" ? "Channel made public" : "Channel made private",
    set_parent: "Channel moved",
    set_icon: details.icon ? "Channel icon changed" : "Channel icon removed",
    set_afk: details.afk ? "Channel for people who are away chosen" : "Channel no longer for people who are away",
    delete_channel: "Channel deleted",
    set_rule:
      details.allow === null
        ? "Rule removed"
        : details.allow
          ? "Permission allowed"
          : "Permission denied",
    ban: "Banned",
    unban: "Ban lifted",
    kick: "Removed from the server",
    mute: details.muted ? "Muted" : "Allowed to speak again",
    move: "Moved to another channel",
    set_server_name: "Server renamed",
    set_server_password: details.enabled ? "Server password changed" : "Server password removed",
    set_web_client: details.enabled ? "Joining in the browser turned on" : "Joining in the browser turned off",
    announce: "Announcement to everybody",
    set_message_rate: "Flood limit for messages changed",
    set_channel_rate: "Flood limit for channel changes changed",
    set_max_users: "Most people at once changed",
    set_max_screen_kbps: "Most a shared screen may use changed",
    set_screen_limit: "Limit for shared screens changed",
    download_backup: "Backup downloaded",
    restore: "Backup restored",
  };
  const text = simple[action];
  return text ? t(text) : action; // Of a newer server.
}

/// Names of people and groups are theirs, but "everyone" is a word of the server.
function target({ action, target, details }: AuditEntry): string {
  const everyone = (details.subject as { kind?: string } | undefined)?.kind === "everyone";
  return action === "set_rule" && everyone ? target.replace(/^everyone/, t("Everyone")) : target;
}

function more({ action, details }: AuditEntry): string {
  switch (action) {
    case "set_access":
      return details.password === undefined ? ""
        : details.password ? t("new password") : t("password removed");
    case "set_rule": {
      const text = permissionTexts[details.permission as Permission];
      return text ? t(text) : String(details.permission);
    }
    case "rename_group":
    case "rename_channel":
      return t("new name: {name}", { name: String(details.name) });
    case "ban": {
      const minutes = details.minutes as number | null;
      const until = minutes ? durationText(minutes * 60) : t("Forever");
      return [until, details.ip, details.reason].filter(Boolean).join(", ");
    }
    case "lock_two_factor":
    case "log_in":
      return String(details.ip);
    case "kick":
      return String(details.reason);
    case "move":
      return t("from {from} to {to}", { from: String(details.from), to: String(details.to) });
    case "set_message_rate":
    case "set_channel_rate": {
      const rate = details.rate as { count: number; seconds: number };
      return rate.count ? t("{count} in {seconds} s", rate) : t("no limit");
    }
    case "set_server_name":
      return t("new name: {name}", { name: String(details.name) });
    case "set_max_users":
      return String(details.max_users);
    case "set_max_screen_kbps":
      return `${Number(details.max_screen_kbps) / 1000} Mbit/s`;
    case "set_screen_limit":
      return screenLimitText(details.screen_kbps as number | null);
    default:
      return "";
  }
}

export function Audit() {
  const newest = useData<AuditEntry[]>(`/audit?limit=${PAGE}`);
  const [older, setOlder] = useState<AuditEntry[]>([]);
  const [complete, setComplete] = useState(false);
  const { busy, error, run } = useAction();
  return (
    <Page title={t("Audit log")}>
      <Loaded from={newest}>
        {(newest) => {
          const entries = [...newest, ...older];
          const loadMore = () =>
            run(async () => {
              const before = entries.at(-1)!.id;
              const next = await call<AuditEntry[]>("GET", `/audit?limit=${PAGE}&before=${before}`);
              setOlder([...older, ...next]);
              setComplete(next.length < PAGE);
            });
          return (
            <>
              <div className="scroll">
                <table>
                  <thead>
                    <tr>
                      <th>{t("When")}</th>
                      <th>{t("Who did it")}</th>
                      <th>{t("What")}</th>
                      <th>{t("Name")}</th>
                      <th>{t("Details")}</th>
                    </tr>
                  </thead>
                  <tbody>
                    {entries.map((entry) => (
                      <tr key={entry.id}>
                        <td className="nowrap">{dateText(entry.at)}</td>
                        <td>
                          {entry.actor_id === null && entry.actor === "server console"
                            ? t("server console")
                            : entry.action === "lock_two_factor"
                              ? t("somebody not logged in")
                              : entry.actor}
                        </td>
                        <td>{title(entry)}</td>
                        <td>{target(entry)}</td>
                        <td>{more(entry)}</td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
              <ErrorNote>{error}</ErrorNote>
              {!complete && newest.length === PAGE && (
                <button disabled={busy} onClick={() => void loadMore()}>
                  {t("Show older entries")}
                </button>
              )}
            </>
          );
        }}
      </Loaded>
    </Page>
  );
}

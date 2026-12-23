import { useState } from "react";
import { type Account, type Group, type Me, call, useData } from "../api";
import { t } from "../i18n";
import { Dialog, ErrorNote, Field, Loaded, NameField, Page, textOf, useAction, useDialog } from "../ui";
import { ScreenLimitDialog, screenLimitText } from "./screen_limit";

function Durations(attributes: { id: string }) {
  return (
    <select {...attributes} name="minutes" defaultValue="1440">
      <option value="60">{t("1 hour")}</option>
      <option value="1440">{t("1 day")}</option>
      <option value="10080">{t("1 week")}</option>
      <option value="">{t("Forever")}</option>
    </select>
  );
}

/// Asks for how long and why, and bans.
export function BanDialog(props: {
  name: string;
  onClose: () => void;
  onBan: (ban: { reason: string; minutes: number | null }) => Promise<unknown>;
}) {
  return (
    <Dialog
      title={t("Ban {name}", { name: props.name })}
      action={t("Ban")}
      danger
      onClose={props.onClose}
      onSubmit={async (form) => {
        await props.onBan({ reason: textOf(form, "reason"), minutes: Number(textOf(form, "minutes")) || null });
      }}
    >
      <Field label={t("Duration")}>{(a) => <Durations {...a} />}</Field>
      <Field label={t("Reason")} hint={t("Optional, shown to the person")}>
        {(a) => <input {...a} name="reason" maxLength={200} autoComplete="off" />}
      </Field>
    </Dialog>
  );
}

export function GroupChoice(props: { groups: Group[]; chosen: number[] }) {
  return (
    <fieldset>
      <legend>{t("Groups")}</legend>
      {props.groups.map((group) => (
        <label key={group.id} className="check">
          <input type="checkbox" name="group" value={group.id}
            defaultChecked={props.chosen.includes(group.id)} />
          {group.name}
        </label>
      ))}
    </fieldset>
  );
}
export const chosenGroups = (form: FormData) => form.getAll("group").map(Number);

/// Changes the groups of a person or a bot.
export function GroupsDialog(props: {
  account: Account;
  groups: Group[];
  onClose: () => void;
  onChanged: () => void;
}) {
  const { account } = props;
  return (
    <Dialog
      title={t("Groups of {name}", { name: account.name })}
      action={t("Save")}
      onClose={props.onClose}
      onSubmit={async (form) => {
        const chosen = chosenGroups(form);
        const path = (id: number) => `/accounts/${account.id}/groups/${id}`;
        try {
          // Joining first: moving the last administrator to another group then works.
          for (const id of chosen.filter((id) => !account.groups.includes(id)))
            await call("PUT", path(id));
          // Only what could be unticked here: another administrator may have made a group since.
          const offered = props.groups.map((g) => g.id);
          for (const id of account.groups.filter((id) => offered.includes(id) && !chosen.includes(id)))
            await call("DELETE", path(id));
        } finally {
          props.onChanged(); // Some changes may have worked.
        }
      }}
    >
      <GroupChoice groups={props.groups} chosen={account.groups} />
    </Dialog>
  );
}

export function Accounts({ me }: { me: Me }) {
  const accounts = useData<Account[]>("/accounts");
  const groups = useData<Group[]>("/groups");
  const [filter, setFilter] = useState("");
  const { open, show, close } = useDialog();
  const { busy, error, run } = useAction();
  const mayManage = me.permissions.includes("manage_accounts");
  const mayGroup = me.permissions.includes("manage_permissions");
  const mayBan = me.permissions.includes("ban");
  const mayLimit = me.permissions.includes("manage_server");
  const { reload } = accounts;

  const limitScreens = (account: Account) =>
    show(
      <ScreenLimitDialog
        title={t("Screens of {name}", { name: account.name })}
        explanation={t("What the screens of this person may use, whatever their groups or the server allow.")}
        path={`/accounts/${account.id}/screen-limit`}
        kbps={account.screen_kbps}
        onClose={close}
        onChanged={reload}
      />,
    );

  const create = () =>
    show(
      <Dialog
        title={t("New account")}
        action={t("Create")}
        onClose={close}
        onSubmit={async (form) => {
          await call("POST", "/accounts", {
            name: textOf(form, "name").trim(),
            password: textOf(form, "password"),
            groups: chosenGroups(form),
          });
          reload();
        }}
      >
        <NameField />
        <Field label={t("Password")}
          hint={t("At least 8 characters. Pass it on, and let the person change it here.")}>
          {(a) => <input {...a} name="password" required minLength={8} autoComplete="off" />}
        </Field>
        {mayGroup && (
          <>
            <GroupChoice groups={groups.data ?? []} chosen={[]} />
            <p className="hint">
              {t("For another administrator of this page, choose the group Admin. Each administrator then has their own login and can set up an authenticator app under My account.")}
            </p>
          </>
        )}
      </Dialog>,
    );

  const changeGroups = (account: Account) =>
    show(
      <GroupsDialog
        account={account}
        groups={groups.data ?? []}
        onClose={close}
        onChanged={() => {
          reload();
          groups.reload();
        }}
      />,
    );

  const resetPassword = (account: Account) =>
    show(
      <Dialog
        title={t("New password for {name}", { name: account.name })}
        action={t("Save")}
        onClose={close}
        onSubmit={(form) =>
          call("PATCH", `/accounts/${account.id}`, { password: textOf(form, "password") })
        }
      >
        <p>{t("Anybody logged in to this page or connected with the old password is logged out.")}</p>
        <Field label={t("New password")}
          hint={t("At least 8 characters. Pass it on, and let the person change it here.")}>
          {(a) => <input {...a} name="password" required minLength={8} autoFocus autoComplete="off" />}
        </Field>
      </Dialog>,
    );

  const handOver = (account: Account, profiles: Account[]) =>
    show(
      <Dialog
        title={t("Hand over {name}", { name: account.name })}
        action={t("Hand over")}
        onClose={close}
        onSubmit={async (form) => {
          await call("POST", `/accounts/${account.id}/hand-over`, {
            profile_id: Number(textOf(form, "profile")),
          });
          reload();
        }}
      >
        <p>
          {t("Somebody who lost their profile, for example with a new computer, comes back as a new profile. Here the new profile gets the name, groups and bans of the old one. The new profile's own entry is removed, and the old key no longer works.")}
        </p>
        {profiles.length === 0 ? (
          <p className="quiet">
            {t("No other profile is there yet. Let the person connect once with the new computer.")}
          </p>
        ) : (
          <Field label={t("New profile")}
            hint={t("Compare the fingerprint with the one the person sees in the settings of their client.")}>
            {(a) => (
              <select {...a} name="profile" required defaultValue="">
                {/* Nobody is given away by a click too many: it cannot be undone. */}
                <option value="" disabled>{t("Choose a profile")}</option>
                {profiles.map((p) => (
                  <option key={p.id} value={p.id}>
                    {p.name} · {p.fingerprint}
                  </option>
                ))}
              </select>
            )}
          </Field>
        )}
      </Dialog>,
    );

  const ban = (account: Account) =>
    show(
      <BanDialog name={account.name} onClose={close}
        onBan={(ban) => call("POST", "/bans", { account_id: account.id, ...ban })} />,
    );

  const remove = (account: Account) =>
    show(
      <Dialog
        title={t("Delete the account {name}?", { name: account.name })}
        action={t("Delete")}
        danger
        onClose={close}
        onSubmit={async () => {
          await call("DELETE", `/accounts/${account.id}`);
          reload();
        }}
      >
        <p>{t("Its permissions are lost, and others can then use the name. If it is banned, the ban ends as well.")}</p>
      </Dialog>,
    );

  const resetTwoFactor = (account: Account) =>
    show(
      <Dialog
        title={t("Turn off the authenticator app of {name}?", { name: account.name })}
        action={t("Turn off")}
        danger
        onClose={close}
        onSubmit={async () => {
          await call("DELETE", `/accounts/${account.id}/two-factor`);
          reload();
        }}
      >
        <p>
          {t("For somebody who lost their phone. They then log in with the password alone and can set up the app again. Anybody logged in to this page with the account is logged out.")}
        </p>
      </Dialog>,
    );

  const toggle = (account: Account) =>
    run(async () => {
      await call("PATCH", `/accounts/${account.id}`, { disabled: !account.disabled });
      reload();
    });

  return (
    <Page
      title={t("Accounts")}
      action={
        mayManage && (
          <button className="primary" onClick={create}>
            {t("New account")}
          </button>
        )
      }
    >
      {open}
      <ErrorNote>{error ?? groups.error}</ErrorNote>
      <p className="quiet">
        {t("People in the voice client come with a profile and are listed here on their first visit. Give them groups to give them rights.")}
      </p>
      <Loaded from={accounts}>
        {(accounts) => {
          const wanted = filter.trim().toLowerCase();
          const shown = accounts
            .filter((a) => !a.bot && (a.name.toLowerCase().includes(wanted) ||
              (a.fingerprint ?? "").toLowerCase().includes(wanted)))
            .sort((a, b) => a.name.localeCompare(b.name));
          const names = new Map(groups.data?.map((g) => [g.id, g.name]));
          const profiles = accounts.filter((a) => a.fingerprint);
          const seen = (time: number | null) =>
            time === null ? "" : new Date(time * 1000).toLocaleString(undefined,
              { dateStyle: "short", timeStyle: "short" });
          return (
            <>
              <Field label={t("Filter")}>
                {(a) => (
                  <input {...a} type="search" value={filter}
                    onChange={(e) => setFilter(e.target.value)} />
                )}
              </Field>
              {shown.length === 0 && <p className="quiet">{t("No accounts match.")}</p>}
              <div className="scroll">
                <table>
                  <thead>
                    <tr>
                      <th>{t("Name")}</th>
                      <th>{t("Profile")}</th>
                      <th>{t("Groups")}</th>
                      <th>{t("Last seen")}</th>
                      <th>{t("Screen")}</th>
                      <th>{t("Status")}</th>
                      <th>{t("Actions")}</th>
                    </tr>
                  </thead>
                  <tbody>
                    {shown.map((account) => (
                      <tr key={account.id}>
                        <th scope="row">{account.name}</th>
                        <td>{account.fingerprint ? <code>{account.fingerprint}</code> : t("Password account")}</td>
                        <td>{account.groups.map((id) => names.get(id)).join(", ")}</td>
                        <td>{seen(account.last_seen)}</td>
                        <td>{screenLimitText(account.screen_kbps)}</td>
                        <td>
                          {account.disabled ? t("Disabled") : t("Active")}
                          {account.two_factor && <span className="tag">{t("App")}</span>}
                        </td>
                        <td className="actions">
                          {mayGroup && (
                            <button disabled={!groups.data} onClick={() => changeGroups(account)}>
                              {t("Change groups")}
                            </button>
                          )}
                          {mayLimit && (
                            <button onClick={() => limitScreens(account)}>{t("Screen limit")}</button>
                          )}
                          {mayManage && (
                            <>
                              {account.fingerprint ? (
                                <button onClick={() => handOver(account,
                                  profiles.filter((p) => p.id !== account.id))}>
                                  {t("Hand over")}
                                </button>
                              ) : account.id !== me.id && (
                                // The own one needs the old password, see "Change password".
                                <button onClick={() => resetPassword(account)}>{t("Reset password")}</button>
                              )}
                              {account.two_factor && account.id !== me.id && (
                                <button onClick={() => resetTwoFactor(account)}>{t("Turn off app")}</button>
                              )}
                              {/* Whoever disables their own cannot take it back. */}
                              {account.id !== me.id && (
                                <button disabled={busy} onClick={() => void toggle(account)}>
                                  {account.disabled ? t("Enable") : t("Disable")}
                                </button>
                              )}
                            </>
                          )}
                          {mayBan && account.id !== me.id && (
                            <button onClick={() => ban(account)}>{t("Ban")}</button>
                          )}
                          {mayManage && (
                            <button onClick={() => remove(account)}>{t("Delete")}</button>
                          )}
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            </>
          );
        }}
      </Loaded>
    </Page>
  );
}

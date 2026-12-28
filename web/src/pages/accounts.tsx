import { Fragment, type ReactNode, useId, useState } from "react";
import { type Account, type Group, type Me, call, useData } from "../api";
import { t } from "../i18n";
import {
  Dialog, ErrorNote, Field, Loaded, NameField, Names, Page, TickBox, TickedBar, textOf, useAction, useDialog, useTicked,
} from "../ui";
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
  title: string;
  onClose: () => void;
  onBan: (ban: { reason: string; minutes: number | null }) => Promise<unknown>;
  children?: ReactNode;
}) {
  return (
    <Dialog
      title={props.title}
      action={t("Ban")}
      danger
      onClose={props.onClose}
      onSubmit={async (form) => {
        await props.onBan({ reason: textOf(form, "reason"), minutes: Number(textOf(form, "minutes")) || null });
      }}
    >
      {props.children}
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

/// Puts several people into groups or takes them out. As they may be in different ones, only what is
/// chosen here changes.
function ManyGroupsDialog(props: {
  accounts: Account[];
  groups: Group[];
  onClose: () => void;
  onSave: (add: number[], remove: number[]) => Promise<void>;
}) {
  const { accounts, groups } = props;
  const id = useId();
  return (
    <Dialog
      title={t("Groups of these accounts")}
      action={t("Save")}
      onClose={props.onClose}
      onSubmit={(form) => {
        const chosen = (change: string) =>
          groups.map((g) => g.id).filter((group) => textOf(form, `group-${group}`) === change);
        return props.onSave(chosen("add"), chosen("remove"));
      }}
    >
      <Names of={accounts} />
      <div className="group-changes">
        {groups.map((group) => (
          <Fragment key={group.id}>
            <label htmlFor={`${id}-${group.id}`}>
              {group.name}
              <span className="tag">
                {t("{count} of {max}", {
                  count: accounts.filter((a) => a.groups.includes(group.id)).length, max: accounts.length,
                })}
              </span>
            </label>
            <select id={`${id}-${group.id}`} name={`group-${group.id}`} defaultValue="">
              <option value="">{t("Leave as it is")}</option>
              <option value="add">{t("Add")}</option>
              <option value="remove">{t("Remove")}</option>
            </select>
          </Fragment>
        ))}
      </div>
    </Dialog>
  );
}

export function Accounts({ me }: { me: Me }) {
  const accounts = useData<Account[]>("/accounts");
  const groups = useData<Group[]>("/groups");
  const [filter, setFilter] = useState("");
  const { open, show, close } = useDialog();
  const { busy, error, run } = useAction();
  const ticked = useTicked();
  const mayManage = me.permissions.includes("manage_accounts");
  const mayGroup = me.permissions.includes("manage_permissions");
  const mayBan = me.permissions.includes("ban");
  const mayLimit = me.permissions.includes("manage_server");
  const { reload } = accounts;

  // Dialogs about one account, or about several at once.
  const only = (people: Account[]) => (people.length === 1 ? people[0] : undefined);
  const names = (people: Account[]) => !only(people) && <Names of={people} />;
  const withEach = (people: Account[]) => {
    const each = ticked.forEach(people);
    return (action: (account: Account) => Promise<unknown>) => each(action).finally(reload);
  };

  const limitScreens = (people: Account[]) => {
    const one = only(people);
    const each = withEach(people);
    const limits = new Set(people.map((a) => a.screen_kbps));
    show(
      <ScreenLimitDialog
        title={one ? t("Screens of {name}", { name: one.name }) : t("Screens of these people")}
        explanation={one
          ? t("What the screens of this person may use, whatever their groups or the server allow.")
          : t("What the screen of each of them may use, whatever their groups or the server allow.")}
        kbps={limits.size === 1 ? people[0]!.screen_kbps : null}
        onClose={close}
        onSave={(limit) => each((account) => call("PUT", `/accounts/${account.id}/screen-limit`, limit))}
      >
        {names(people)}
      </ScreenLimitDialog>,
    );
  };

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

  const changeManyGroups = (people: Account[]) => {
    const each = withEach(people);
    // Kept up to date, as only a part may have worked before trying again.
    const groupsOf = new Map(people.map((a) => [a.id, new Set(a.groups)]));
    show(
      <ManyGroupsDialog
        accounts={people}
        groups={groups.data ?? []}
        onClose={close}
        onSave={(add, remove) =>
          each(async (account) => {
            const path = (id: number) => `/accounts/${account.id}/groups/${id}`;
            const current = groupsOf.get(account.id)!;
            for (const id of add.filter((id) => !current.has(id))) {
              await call("PUT", path(id));
              current.add(id);
            }
            for (const id of remove.filter((id) => current.has(id))) {
              await call("DELETE", path(id));
              current.delete(id);
            }
          }).finally(groups.reload)}
      />,
    );
  };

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

  const ban = (people: Account[]) => {
    const one = only(people);
    const each = withEach(people);
    show(
      <BanDialog title={one ? t("Ban {name}", { name: one.name }) : t("Ban these people")} onClose={close}
        onBan={(ban) => each((account) => call("POST", "/bans", { account_id: account.id, ...ban }))}>
        {names(people)}
      </BanDialog>,
    );
  };

  const remove = (people: Account[]) => {
    const one = only(people);
    const each = withEach(people);
    show(
      <Dialog
        title={one ? t("Delete the account {name}?", { name: one.name }) : t("Delete these accounts?")}
        action={t("Delete")}
        danger
        onClose={close}
        onSubmit={() => each((account) => call("DELETE", `/accounts/${account.id}`))}
      >
        {names(people)}
        <p>
          {one
            ? t("Its permissions are lost, and others can then use the name. If it is banned, the ban ends as well.")
            : t("Their permissions are lost, and others can then use the names. If one of them is banned, the ban ends as well.")}
        </p>
      </Dialog>,
    );
  };

  const setDisabled = (people: Account[], disabled: boolean) => {
    const each = withEach(people);
    show(
      <Dialog
        title={disabled ? t("Disable these accounts?") : t("Enable these accounts?")}
        action={disabled ? t("Disable") : t("Enable")}
        danger={disabled}
        onClose={close}
        onSubmit={() => each((account) => call("PATCH", `/accounts/${account.id}`, { disabled }))}
      >
        <Names of={people} />
        <p>
          {disabled
            ? t("Whoever of them is connected is disconnected, and nobody of them gets in until the account is enabled again.")
            : t("Afterwards they can log in again.")}
        </p>
      </Dialog>,
    );
  };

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
          // Whoever disables, bans or deletes everybody does not mean themselves.
          const others = shown.filter((a) => a.id !== me.id);
          // Also those the filter hides now, so that several searches can lead to one selection.
          const chosen = accounts.filter((a) => ticked.ticked.has(a.id));
          const active = chosen.filter((a) => !a.disabled);
          const disabled = chosen.filter((a) => a.disabled);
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
              {others.length > 0 && (
                <label className="check">
                  <TickBox of={ticked} ids={others.map((a) => a.id)} />
                  {t("Select all that are shown")}
                </label>
              )}
              <div>
                <div className="scroll">
                  <table>
                    <thead>
                      <tr>
                        <th><span className="hidden">{t("Selected")}</span></th>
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
                          <td>
                            {account.id !== me.id && (
                              <TickBox of={ticked} ids={[account.id]} label={t("Select {name}", { name: account.name })} />
                            )}
                          </td>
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
                              <button onClick={() => limitScreens([account])}>{t("Screen limit")}</button>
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
                              <button onClick={() => ban([account])}>{t("Ban")}</button>
                            )}
                            {mayManage && (
                              <button onClick={() => remove([account])}>{t("Delete")}</button>
                            )}
                          </td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>
                <TickedBar of={ticked} count={chosen.length}>
                  {mayGroup && (
                    <button disabled={!groups.data} onClick={() => changeManyGroups(chosen)}>{t("Change groups")}</button>
                  )}
                  {mayLimit && <button onClick={() => limitScreens(chosen)}>{t("Screen limit")}</button>}
                  {mayManage && active.length > 0 && (
                    <button onClick={() => setDisabled(active, true)}>{t("Disable")}</button>
                  )}
                  {mayManage && disabled.length > 0 && (
                    <button onClick={() => setDisabled(disabled, false)}>{t("Enable")}</button>
                  )}
                  {mayBan && <button onClick={() => ban(chosen)}>{t("Ban")}</button>}
                  {mayManage && <button className="danger" onClick={() => remove(chosen)}>{t("Delete")}</button>}
                </TickedBar>
              </div>
            </>
          );
        }}
      </Loaded>
    </Page>
  );
}

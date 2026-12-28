import { type Account, type Group, type Me, call, useData } from "../api";
import { t } from "../i18n";
import { Dialog, ErrorNote, Loaded, NameField, Page, textOf, useDialog } from "../ui";
import { ChannelIcon, IconDialog } from "./channel_icon";
import { ScreenLimitDialog, screenLimitText } from "./screen_limit";

export function Groups({ me }: { me: Me }) {
  const groups = useData<Group[]>("/groups");
  const accounts = useData<Account[]>("/accounts");
  const { open, show, close } = useDialog();
  const mayLimit = me.permissions.includes("manage_server");

  const limitScreens = (group: Group) =>
    show(
      <ScreenLimitDialog
        title={t("Screens of {name}", { name: group.name })}
        explanation={t("What the screens of members may use instead of the server's limit. With several groups the highest counts, and a person's own limit comes first.")}
        kbps={group.screen_kbps}
        onClose={close}
        onSave={async (limit) => {
          await call("PUT", `/groups/${group.id}/screen-limit`, limit);
          groups.reload();
        }}
      />,
    );

  const chooseIcon = (group: Group) =>
    show(<IconDialog of={group} path={`/groups/${group.id}/icon`} onClose={close} onSaved={groups.reload} />);

  const edit = (group?: Group) =>
    show(
      <Dialog
        title={group ? t("Rename {name}", { name: group.name }) : t("New group")}
        action={group ? t("Rename") : t("Create")}
        onClose={close}
        onSubmit={async (form) => {
          const body = { name: textOf(form, "name").trim() };
          await (group ? call("PATCH", `/groups/${group.id}`, body) : call("POST", "/groups", body));
          groups.reload();
        }}
      >
        <NameField value={group?.name} />
      </Dialog>,
    );

  const remove = (group: Group) =>
    show(
      <Dialog
        title={t("Delete the group {name}?", { name: group.name })}
        action={t("Delete")}
        danger
        onClose={close}
        onSubmit={async () => {
          await call("DELETE", `/groups/${group.id}`);
          groups.reload();
          accounts.reload();
        }}
      >
        <p>
          {t("Members lose the permissions they have through it. Denied permissions of the group are lifted as well.")}
        </p>
      </Dialog>,
    );

  return (
    <Page
      title={t("Groups")}
      action={
        <button className="primary" onClick={() => edit()}>
          {t("New group")}
        </button>
      }
    >
      {open}
      <ErrorNote>{accounts.error}</ErrorNote>
      <Loaded from={groups}>
        {(groups) => (
          <div className="scroll">
            <table>
              <thead>
                <tr>
                  <th>{t("Name")}</th>
                  <th>{t("Members")}</th>
                  <th>{t("Screen")}</th>
                  <th>{t("Actions")}</th>
                </tr>
              </thead>
              <tbody>
                {groups.map((group) => (
                  <tr key={group.id}>
                    <th scope="row">
                      <ChannelIcon icon={group.icon} />
                      {group.name}
                    </th>
                    <td>
                      {accounts.data
                        ?.filter((a) => a.groups.includes(group.id))
                        .map((a) => a.name)
                        .join(", ")}
                    </td>
                    <td>{screenLimitText(group.screen_kbps)}</td>
                    <td className="actions">
                      <a className="button" href="#permissions"
                        onClick={() => sessionStorage.setItem("subject", `group:${group.id}`)}>
                        {t("Permissions")}
                      </a>
                      {mayLimit && (
                        <button onClick={() => limitScreens(group)}>{t("Screen limit")}</button>
                      )}
                      <button title={t("Shown next to the names of its members")} onClick={() => chooseIcon(group)}>
                        {t("Icon")}
                      </button>
                      <button onClick={() => edit(group)}>{t("Rename")}</button>
                      <button onClick={() => remove(group)}>{t("Delete")}</button>
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
        )}
      </Loaded>
    </Page>
  );
}

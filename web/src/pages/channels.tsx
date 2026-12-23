import { type Account, type Channel, type Group, type Me, type Rule, call, useData } from "../api";
import { indent, nested, pathOf, subtree } from "../channels";
import { t } from "../i18n";
import { Dialog, ErrorNote, Field, Loaded, Page, textOf, useAction, useDialog } from "../ui";
import { AccessDialog, restrictedText } from "./channel_access";
import { channelDialogs } from "./channel_dialogs";
import { ChannelIcon } from "./channel_icon";

export function Channels({ me }: { me: Me }) {
  const channels = useData<Channel[]>("/channels");
  const { open, show, close } = useDialog();
  const { busy, error, run } = useAction();
  const mayManage = me.permissions.includes("manage_channels");
  const mayRule = me.permissions.includes("manage_permissions");
  const { reload } = channels;
  // Who gets into the restricted ones.
  const rules = useData<Rule[]>(mayRule ? "/rules" : null);
  const groups = useData<Group[]>(mayRule ? "/groups" : null);
  const accounts = useData<Account[]>(mayRule ? "/accounts" : null);
  const people = rules.data && groups.data && accounts.data
    && { rules: rules.data, groups: groups.data, accounts: accounts.data };

  const { create, rename, chooseIcon, remove } = channelDialogs(show, close, reload);

  const move = (all: Channel[], channel: Channel) => {
    const inside = subtree(all, channel.id);
    show(
      <Dialog
        title={t("Move {name}", { name: channel.name })}
        action={t("Move")}
        onClose={close}
        onSubmit={async (form) => {
          const parent = textOf(form, "parent");
          await call("PATCH", `/channels/${channel.id}`, { parent_id: parent ? Number(parent) : null });
          reload();
        }}
      >
        <Field label={t("Into")} hint={t("Afterwards the permissions of its new place count.")}>
          {(a) => (
            <select {...a} name="parent" defaultValue={channel.parent_id ?? ""} autoFocus>
              <option value="">{t("Top level")}</option>
              {nested(all)
                .filter(({ channel }) => !inside.includes(channel.id))
                .map(({ channel, depth }) => (
                  <option key={channel.id} value={channel.id}>
                    {"\u2003".repeat(depth) + channel.name}
                  </option>
                ))}
            </select>
          )}
        </Field>
      </Dialog>,
    );
  };

  const setAfk = async (channel: Channel, afk: boolean) => {
    await call("PATCH", `/channels/${channel.id}`, { afk });
    reload();
  };

  const changeAccess = (all: Channel[], channel: Channel) =>
    people && show(
      <AccessDialog channel={channel} first={channel === all[0]} people={people} onClose={close}
        around={channel.parent_id === null ? undefined : pathOf(all, channel.parent_id)}
        onSaved={() => {
          reload();
          rules.reload();
        }} />,
    );

  return (
    <Page
      title={t("Channels")}
      action={
        mayManage && (
          <button className="primary" onClick={() => create()}>
            {t("New channel")}
          </button>
        )
      }
    >
      {open}
      <ErrorNote>{error ?? rules.error ?? groups.error ?? accounts.error}</ErrorNote>
      <Loaded from={channels}>
        {(channels) => (
          <div className="scroll">
            <table>
              <thead>
                <tr>
                  <th>{t("Name")}</th>
                  <th>{t("Access")}</th>
                  <th>{t("Actions")}</th>
                </tr>
              </thead>
              <tbody>
                {nested(channels).map(({ channel, depth }) => (
                  <tr key={channel.id}>
                    <th scope="row" className="nested" style={indent(depth)}>
                      <ChannelIcon icon={channel.icon} />
                      {channel.name}
                      {channel === channels[0] && <span className="tag">{t("Users arrive here")}</span>}
                      {channel.afk && <span className="tag">{t("People who are away go here")}</span>}
                    </th>
                    <td>
                      {!channel.inherit
                        ? t("Private: only its own permissions apply")
                        : channel.restricted
                          ? restrictedText(channel, people)
                          : channel.parent_id === null
                            ? t("Server-wide permissions apply")
                            : t("Permissions of {name} apply", {
                                name: pathOf(channels, channel.parent_id),
                              })}
                    </td>
                    <td className="actions">
                      {mayRule && (
                        <>
                          <a className="button" href="#permissions"
                            onClick={() => sessionStorage.setItem("place", String(channel.id))}>
                            {t("Permissions")}
                          </a>
                          <button disabled={!people} onClick={() => changeAccess(channels, channel)}>
                            {t("Access")}
                          </button>
                        </>
                      )}
                      {mayRule && channel !== channels[0] && (
                        <button onClick={() => move(channels, channel)}>{t("Move")}</button>
                      )}
                      {channel.manageable && (
                        <>
                          <button onClick={() => create(channel)}>{t("New subchannel")}</button>
                          <button onClick={() => rename(channel)}>{t("Rename")}</button>
                          <button onClick={() => chooseIcon(channel)}>{t("Icon")}</button>
                          {channel !== channels[0] && (
                            <button disabled={busy} onClick={() => void run(() => setAfk(channel, !channel.afk))}>
                              {channel.afk ? t("Stop using for people who are away") : t("Use for people who are away")}
                            </button>
                          )}
                          {channel !== channels[0] && (
                            <button onClick={() => remove(channels, channel)}>{t("Delete")}</button>
                          )}
                        </>
                      )}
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

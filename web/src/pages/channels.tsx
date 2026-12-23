import { type Channel, type Me, call, useData } from "../api";
import { indent, nested, pathOf, subtree } from "../channels";
import { t } from "../i18n";
import { Dialog, ErrorNote, Field, Loaded, Page, textOf, useAction, useDialog } from "../ui";
import { channelDialogs } from "./channel_dialogs";
import { ChannelIcon } from "./channel_icon";

export function Channels({ me }: { me: Me }) {
  const channels = useData<Channel[]>("/channels");
  const { open, show, close } = useDialog();
  const { busy, error, run } = useAction();
  const mayManage = me.permissions.includes("manage_channels");
  const mayRule = me.permissions.includes("manage_permissions");
  const { reload } = channels;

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

  const setInherit = async (channel: Channel, inherit: boolean) => {
    await call("PATCH", `/channels/${channel.id}`, { inherit });
    reload();
  };

  const makePrivate = (channel: Channel) =>
    show(
      <Dialog
        title={t("Make {name} private?", { name: channel.name })}
        action={t("Make private")}
        onClose={close}
        onSubmit={() => setInherit(channel, false)}
      >
        <p>
          {t("Afterwards only people with a permission for this channel can join, and admins. Set it up under Permissions.")}
        </p>
      </Dialog>,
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
      <ErrorNote>{error}</ErrorNote>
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
                          ? t("Restricted: only some groups can join")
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
                          {channel.inherit ? (
                            <button onClick={() => makePrivate(channel)}>{t("Make private")}</button>
                          ) : (
                            <button disabled={busy}
                              onClick={() => void run(() => setInherit(channel, true))}>
                              {t("Make public")}
                            </button>
                          )}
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

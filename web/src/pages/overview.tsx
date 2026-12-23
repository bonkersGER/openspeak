import { type Status, useData } from "../api";
import { indent, nested } from "../channels";
import { durationText, t } from "../i18n";
import { locale } from "../language";
import { Badges, CopyButton, Loaded, Page } from "../ui";
import { ChannelIcon } from "./channel_icon";
import { Load } from "./load";

/// Opens the desktop client, which joins this server: the address the browser used, whether it
/// is encrypted, and the key of the certificate the server made for itself, which the client
/// then trusts without asking. Browsers leave out the usual port, but OpenSpeak has another one.
export function joinLink(fingerprint?: string | null): string {
  const https = location.protocol === "https:";
  const port = location.port || (https ? "443" : "80");
  const plain = https ? "" : "?tls=0";
  return `openspeak://${location.hostname}:${port}${plain}${fingerprint ? `#${fingerprint}` : ""}`;
}

export function Overview() {
  const status = useData<Status>("/status", 3);
  return (
    <Loaded from={status}>
      {(status) => (
        <Page title={status.name}>
          <dl className="facts">
            <div>
              <dt>{t("People online")}</dt>
              <dd>{t("{count} of {max}", { count: status.users.length, max: status.max_users })}</dd>
            </div>
            <div>
              <dt>{t("Running for")}</dt>
              <dd>{durationText(status.uptime)}</dd>
            </div>
            <div
              title={t("Longest time the server needed to pass on a voice packet since it started")}
            >
              <dt>{t("Slowest voice packet")}</dt>
              <dd>
                {status.slowest_forward_micros
                  ? `${(status.slowest_forward_micros / 1000).toLocaleString(locale, { maximumFractionDigits: 2 })} ms`
                  : "–"}
              </dd>
            </div>
            <div>
              <dt>{t("Version")}</dt>
              <dd>{status.version}</dd>
            </div>
            <div title={t("Opens OpenSpeak on this computer, which joins the server. Send it to others to invite them.")}>
              <dt>{t("Link to join")}</dt>
              <dd>
                <a href={joinLink(status.fingerprint)}>{joinLink(status.fingerprint)}</a>{" "}
                <CopyButton text={joinLink(status.fingerprint)} />
              </dd>
            </div>
            {status.web_client && (
              <div title={t("Whoever opens this address can talk along without installing anything.")}>
                <dt>{t("To join in the browser")}</dt>
                <dd>
                  {/* On its own: a page opened from here would get a copy of the login otherwise. */}
                  <a href="/talk/" target="_blank" rel="noopener noreferrer">{`${location.origin}/`}</a>{" "}
                  <CopyButton text={`${location.origin}/`} />
                </dd>
              </div>
            )}
          </dl>
          <Load />
          <h2>{t("Channels")}</h2>
          <ul className="channels">
            {nested(status.channels).map(({ channel, depth }) => {
              const users = status.users.filter((u) => u.channel_id === channel.id);
              return (
                <li key={channel.id} className="nested" style={indent(depth)}>
                  <h2>
                    <ChannelIcon icon={channel.icon} />
                    {channel.name}
                    {channel.temporary && <span className="tag">{t("temporary")}</span>}
                  </h2>
                  {users.length === 0 && <p className="quiet">{t("Nobody is here")}</p>}
                  <ul>
                    {users.map((user) => (
                      <li key={user.session_id}>
                        {user.nickname}
                        <Badges user={user} />
                        {(user.deafened || user.muted) && (
                          <span className="tag">
                            {user.deafened ? t("sound off") : t("microphone off")}
                          </span>
                        )}
                      </li>
                    ))}
                  </ul>
                </li>
              );
            })}
          </ul>
        </Page>
      )}
    </Loaded>
  );
}

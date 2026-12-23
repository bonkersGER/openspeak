import { type Ban, call, useData } from "../api";
import { dateText, t } from "../i18n";
import { ErrorNote, Loaded, Page, useAction } from "../ui";

export function Bans() {
  const bans = useData<Ban[]>("/bans");
  const { busy, error, run } = useAction();
  const lift = (ban: Ban) =>
    run(async () => {
      await call("DELETE", `/bans/${ban.id}`);
      bans.reload();
    });
  return (
    <Page title={t("Bans")}>
      <p className="quiet">{t("A ban holds the profile of a person, whatever name they use. It does not hold somebody who comes back with a new profile. Ban in the voice client or under Accounts.")}</p>
      <ErrorNote>{error}</ErrorNote>
      <Loaded from={bans}>
        {(bans) => {
          // The server keeps expired ones in its list until the next change.
          const active = bans.filter((b) => !b.expires_at || b.expires_at * 1000 > Date.now());
          if (active.length === 0) return <p>{t("Nobody is banned.")}</p>;
          return (
            <div className="scroll">
              <table>
                <thead>
                  <tr>
                    <th>{t("Name")}</th>
                    <th>{t("Applies")}</th>
                    <th>{t("Reason")}</th>
                    <th>{t("Until")}</th>
                    <th>{t("Actions")}</th>
                  </tr>
                </thead>
                <tbody>
                  {active.map((ban) => (
                    <tr key={ban.id}>
                      <th scope="row">{ban.name}</th>
                      <td>{ban.account_id ? t("Account") : ban.ip}</td>
                      <td>{ban.reason}</td>
                      <td>{ban.expires_at ? dateText(ban.expires_at) : t("Forever")}</td>
                      <td className="actions">
                        <button disabled={busy} onClick={() => void lift(ban)}>
                          {t("Lift ban")}
                        </button>
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          );
        }}
      </Loaded>
    </Page>
  );
}

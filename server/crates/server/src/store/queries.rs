// Queries for both databases: included once for PostgreSQL and once for SQLite, each with its
// own `Conn` and the constants for what is written differently.

/// Id, name, whether it inherits, whether it is restricted, parent, whether it is for those who are
/// away, icon, hash of the password.
type ChannelRow = (i32, String, bool, bool, Option<i32>, bool, Option<String>, Option<String>);

pub(super) async fn load(db: &mut Conn) -> Result<Access, sqlx::Error> {
    let channels: Vec<ChannelRow> = sqlx::query_as(
        "SELECT id, name, inherit, restricted, parent_id, afk, icon, password_hash FROM channel",
    )
    .fetch_all(&mut *db)
    .await?;
    let groups: Vec<(i32, String, Option<String>)> =
        sqlx::query_as("SELECT id, name, icon FROM user_group").fetch_all(&mut *db).await?;
    type AccountRow =
        (i32, String, bool, i32, bool, Option<Vec<u8>>, Option<Vec<u8>>, bool, bool);
    let accounts: Vec<AccountRow> = sqlx::query_as(
        "SELECT id, name, disabled, password_version, bot, key_hash, public_key,
            totp_secret IS NOT NULL, bound_login
         FROM account",
    )
    .fetch_all(&mut *db)
    .await?;
    let mut memberships = BTreeMap::<i32, BTreeSet<GroupId>>::new();
    let members: Vec<(i32, i32)> =
        sqlx::query_as("SELECT account_id, group_id FROM membership")
            .fetch_all(&mut *db)
            .await?;
    for (account, group) in members {
        memberships.entry(account).or_default().insert(group.cast_unsigned());
    }
    type RuleRow = (Option<i32>, Option<i32>, Option<i32>, String, bool);
    let rules: Vec<RuleRow> = sqlx::query_as(
        "SELECT group_id, account_id, channel_id, permission, allow FROM permission_rule
         ORDER BY group_id NULLS FIRST, account_id NULLS FIRST, channel_id NULLS FIRST, permission",
    )
    .fetch_all(&mut *db)
    .await?;
    type BanRow = (i32, String, Option<i32>, Option<String>, String, Option<i64>);
    let bans: Vec<BanRow> = sqlx::query_as(BANS).fetch_all(&mut *db).await?;
    let server_name: Option<String> =
        sqlx::query_scalar("SELECT value FROM setting WHERE name = 'server_name'")
            .fetch_optional(&mut *db)
            .await?;
    let mut rate = async |name: &str| -> Result<Option<Rate>, sqlx::Error> {
        let text: Option<String> = sqlx::query_scalar("SELECT value FROM setting WHERE name = $1")
            .bind(name)
            .fetch_optional(&mut *db)
            .await?;
        Ok(text.as_deref().and_then(Rate::from_setting))
    };
    let message_rate = rate("flood.messages").await?;
    let channel_rate = rate("flood.channels").await?;
    let max_users: Option<String> =
        sqlx::query_scalar("SELECT value FROM setting WHERE name = 'max_users'")
            .fetch_optional(&mut *db)
            .await?;
    let max_screen_kbps: Option<String> =
        sqlx::query_scalar("SELECT value FROM setting WHERE name = 'max_screen_kbps'")
            .fetch_optional(&mut *db)
            .await?;
    let server_password: Option<String> =
        sqlx::query_scalar("SELECT value FROM setting WHERE name = 'password_hash'")
            .fetch_optional(&mut *db)
            .await?;
    let web_client: Option<String> =
        sqlx::query_scalar("SELECT value FROM setting WHERE name = 'web_client'")
            .fetch_optional(&mut *db)
            .await?;
    let screen_limits: Vec<(String, String)> =
        sqlx::query_as("SELECT name, value FROM setting WHERE name LIKE 'screen_kbps.%'")
            .fetch_all(&mut *db)
            .await?;
    let silenced: BTreeSet<String> = settings_with(&mut *db, SILENCED).await?.into_keys().collect();
    let mut group_screen_kbps = BTreeMap::new();
    let mut account_screen_kbps = BTreeMap::new();
    for (name, value) in screen_limits {
        let Ok(kbps) = value.parse::<u32>() else { continue };
        match screen_limit_of(&name) {
            Some(Subject::Group(id)) => group_screen_kbps.insert(id, kbps),
            Some(Subject::Account(id)) => account_screen_kbps.insert(id, kbps),
            _ => None,
        };
    }

    Ok(Access {
        channels: channels
            .into_iter()
            .map(|(id, name, inherit, restricted, parent, afk, icon, password_hash)| {
                let channel = StoredChannel {
                    name,
                    inherit,
                    restricted,
                    parent: parent.map(i32::cast_unsigned),
                    afk,
                    icon,
                    password_hash,
                };
                (id.cast_unsigned(), channel)
            })
            .collect(),
        group_icons: groups
            .iter()
            .filter_map(|(id, _, icon)| Some((id.cast_unsigned(), icon.clone()?)))
            .collect(),
        groups: groups.into_iter().map(|(id, name, _)| (id.cast_unsigned(), name)).collect(),
        accounts: accounts
            .into_iter()
            .map(|row| {
                let (id, name, disabled, password_version, bot, key_hash, public_key, ..) = row;
                let (.., two_factor, bound_login) = row;
                let groups = memberships.remove(&id).unwrap_or_default();
                let screen_kbps = account_screen_kbps.get(&id.cast_unsigned()).copied();
                let account = Account {
                    name,
                    disabled,
                    password_version,
                    groups,
                    bot,
                    key_hash,
                    public_key,
                    screen_kbps,
                    two_factor,
                    bound_login,
                    silenced: silenced.contains(&silenced_name(id.cast_unsigned())),
                };
                (id.cast_unsigned(), account)
            })
            .collect::<BTreeMap<_, _>>(),
        rules: rules
            .into_iter()
            .map(|(group, account, channel, permission, allow)| {
                Ok(Rule {
                    subject: match (group, account) {
                        (Some(id), _) => Subject::Group(id.cast_unsigned()),
                        (_, Some(id)) => Subject::Account(id.cast_unsigned()),
                        _ => Subject::Everyone,
                    },
                    channel_id: channel.map(i32::cast_unsigned),
                    // Not skipped if unknown: it might be one that denies something.
                    permission: serde_json::from_value(Value::String(permission))
                        .map_err(|e| sqlx::Error::Decode(e.into()))?,
                    allow,
                })
            })
            .collect::<Result<_, sqlx::Error>>()?,
        bans: bans
            .into_iter()
            .map(|(id, name, account, ip, reason, expires_at)| Ban {
                id: id.cast_unsigned(),
                name,
                account_id: account.map(i32::cast_unsigned),
                ip,
                reason,
                expires_at,
            })
            .collect(),
        server_name,
        server_password,
        web_client: web_client.map(|v| v == "on"),
        max_users: max_users.and_then(|v| v.parse().ok()),
        max_screen_kbps: max_screen_kbps.and_then(|v| v.parse().ok()),
        group_screen_kbps,
        message_rate,
        channel_rate,
    })
}

/// The name in `setting` of the screen limit of a group or account.
fn screen_limit_name(subject: &Subject) -> Option<String> {
    match subject {
        Subject::Group(id) => Some(format!("screen_kbps.group.{id}")),
        Subject::Account(id) => Some(format!("screen_kbps.account.{id}")),
        Subject::Everyone => None,
    }
}

fn screen_limit_of(name: &str) -> Option<Subject> {
    let rest = name.strip_prefix("screen_kbps.")?;
    if let Some(id) = rest.strip_prefix("group.") {
        return Some(Subject::Group(id.parse().ok()?));
    }
    Some(Subject::Account(rest.strip_prefix("account.")?.parse().ok()?))
}

/// Those muted by a moderator have a setting that starts with this and ends with their id.
const SILENCED: &str = "silenced.account.";

fn silenced_name(account: AccountId) -> String {
    format!("{SILENCED}{account}")
}

/// Forgets the settings of a group or account that goes away.
async fn forget_settings(db: &mut Conn, subject: Subject) -> Result<(), sqlx::Error> {
    if let Some(name) = screen_limit_name(&subject) {
        unset(&mut *db, name).await?;
    }
    if let Subject::Account(id) = subject {
        unset(db, silenced_name(id)).await?;
    }
    Ok(())
}

/// Removes a setting. That it is not there is fine: the result is the same.
async fn unset(db: &mut Conn, name: String) -> Result<(), sqlx::Error> {
    sqlx::query("DELETE FROM setting WHERE name = $1").bind(name).execute(db).await?;
    Ok(())
}

/// Stores a setting, for [`apply`].
async fn set(db: &mut Conn, name: &str, value: String) -> Result<Option<u32>, Refusal> {
    put_settings(db, &[(name, value)]).await?;
    Ok(None)
}

pub(super) async fn apply(db: &mut Conn, change: &Change) -> Result<Option<u32>, Refusal> {
    let created = |id: i32| Ok(Some(id.cast_unsigned()));
    let query = match change {
        Change::CreateAccount { name, password_hash, groups } => {
            let id: i32 = sqlx::query_scalar(
                "INSERT INTO account (name, name_key, password_hash) VALUES ($1, $2, $3)
                 RETURNING id",
            )
            .bind(name)
            .bind(name_key(name))
            .bind(password_hash)
            .fetch_one(&mut *db)
            .await?;
            for group in groups {
                sqlx::query("INSERT INTO membership (account_id, group_id) VALUES ($1, $2)")
                    .bind(id)
                    .bind(group.cast_signed())
                    .execute(&mut *db)
                    .await?;
            }
            return created(id);
        }
        Change::CreateBot { name, key_hash, groups } => {
            // "!" is no valid hash, so no password matches.
            let id: i32 = sqlx::query_scalar(
                "INSERT INTO account (name, name_key, password_hash, bot, key_hash)
                 VALUES ($1, $2, '!', true, $3) RETURNING id",
            )
            .bind(name)
            .bind(name_key(name))
            .bind(key_hash)
            .fetch_one(&mut *db)
            .await?;
            for group in groups {
                sqlx::query("INSERT INTO membership (account_id, group_id) VALUES ($1, $2)")
                    .bind(id)
                    .bind(group.cast_signed())
                    .execute(&mut *db)
                    .await?;
            }
            return created(id);
        }
        Change::CreateGroup { name } => {
            let id = sqlx::query_scalar(
                "INSERT INTO user_group (name, name_key) VALUES ($1, $2) RETURNING id",
            )
            .bind(name)
            .bind(name_key(name))
            .fetch_one(db)
            .await?;
            return created(id);
        }
        Change::CreateChannel { name, parent_id } => {
            let id = sqlx::query_scalar(
                "INSERT INTO channel (name, parent_id) VALUES ($1, $2) RETURNING id",
            )
            .bind(name)
            .bind(parent_id.map(u32::cast_signed))
            .fetch_one(db)
            .await?;
            return created(id);
        }
        Change::Ban { name, account_id, ip, reason, minutes } => {
            let id = sqlx::query_scalar(NEW_BAN)
            .bind(name)
            .bind(account_id.map(u32::cast_signed))
            .bind(ip)
            .bind(reason)
            .bind(minutes.map(f64::from))
            .fetch_one(db)
            .await?;
            return created(id);
        }
        Change::Kick { .. }
        | Change::Move { .. }
        | Change::LockTwoFactor { .. }
        | Change::LogIn { .. }
        | Change::Announce { .. }
        | Change::DownloadBackup {}
        | Change::Restore { .. } => return Ok(None),
        Change::Mute { account_id, muted, .. } => {
            let Some(name) = account_id.map(silenced_name) else { return Err(NOT_FOUND) };
            if *muted {
                return set(db, &name, "1".to_owned()).await;
            }
            unset(db, name).await?;
            return Ok(None);
        }
        Change::SetServerName { name } => {
            return set(db, "server_name", name.clone()).await;
        }
        // Empty rather than missing, which would mean the one of the command line.
        Change::SetServerPassword { hash } => {
            return set(db, "password_hash", hash.clone().unwrap_or_default()).await;
        }
        Change::SetWebClient { enabled } => {
            return set(db, "web_client", if *enabled { "on" } else { "off" }.to_owned()).await;
        }
        Change::SetMessageRate { rate } => {
            return set(db, "flood.messages", rate.to_setting()).await;
        }
        Change::SetChannelRate { rate } => {
            return set(db, "flood.channels", rate.to_setting()).await;
        }
        Change::SetMaxUsers { max_users } => {
            return set(db, "max_users", max_users.to_string()).await;
        }
        Change::SetMaxScreenKbps { max_screen_kbps } => {
            return set(db, "max_screen_kbps", max_screen_kbps.to_string()).await;
        }
        Change::SetScreenLimit { subject, screen_kbps } => {
            let Some(name) = screen_limit_name(subject) else { return Err(NOT_FOUND) };
            match screen_kbps {
                Some(kbps) => return set(db, &name, kbps.to_string()).await,
                None => {
                    unset(db, name).await?;
                    return Ok(None);
                }
            }
        }

        Change::SetPassword { account_id, password_hash } => {
            sqlx::query("UPDATE account SET password_hash = $2, password_version = password_version + 1 WHERE id = $1")
                .bind(account_id.cast_signed())
                .bind(password_hash)
        }
        // Like a new password, it ends all logins with the password.
        Change::SetTwoFactor { account_id, secret } => {
            sqlx::query(
                "UPDATE account SET totp_secret = $2, password_version = password_version + 1
                 WHERE id = $1",
            )
            .bind(account_id.cast_signed())
            .bind(secret)
        }
        Change::RenewBotKey { account_id, key_hash } => {
            sqlx::query("UPDATE account SET key_hash = $2 WHERE id = $1 AND bot")
                .bind(account_id.cast_signed())
                .bind(key_hash)
        }
        Change::SetDisabled { account_id, disabled } => {
            // Logins to the web interface end for good, not only until it is enabled again.
            sqlx::query(
                "UPDATE account SET disabled = $2, password_version = password_version + 1
                 WHERE id = $1",
            )
                .bind(account_id.cast_signed())
                .bind(disabled)
        }
        Change::DeleteAccount { account_id } => {
            forget_settings(&mut *db, Subject::Account(*account_id)).await?;
            sqlx::query("DELETE FROM account WHERE id = $1").bind(account_id.cast_signed())
        }
        Change::HandOver { account_id, profile_id } => {
            let profile: Option<(Option<Vec<u8>>, bool)> =
                sqlx::query_as("SELECT public_key, bound_login FROM account WHERE id = $1")
                    .bind(profile_id.cast_signed())
                    .fetch_optional(&mut *db)
                    .await?;
            let Some((Some(key), bound)) = profile else { return Err(NOT_FOUND) };
            forget_settings(&mut *db, Subject::Account(*profile_id)).await?;
            // First, as keys are unique.
            sqlx::query("DELETE FROM account WHERE id = $1")
                .bind(profile_id.cast_signed())
                .execute(&mut *db)
                .await?;
            let name_key: String = key.iter().map(|b| format!("{b:02x}")).collect();
            sqlx::query("UPDATE account SET public_key = $2, name_key = $3, bound_login = $4 WHERE id = $1")
                .bind(account_id.cast_signed())
                .bind(key)
                .bind(format!("#{name_key}"))
                .bind(bound)
        }
        // Updating counts as a changed row even if the account is in the group already.
        Change::SetMembership { account_id, group_id, member: true } => sqlx::query(
            "INSERT INTO membership (account_id, group_id) VALUES ($1, $2)
             ON CONFLICT (account_id, group_id) DO UPDATE SET group_id = excluded.group_id",
        )
        .bind(account_id.cast_signed())
        .bind(group_id.cast_signed()),
        Change::SetMembership { account_id, group_id, member: false } => {
            sqlx::query("DELETE FROM membership WHERE account_id = $1 AND group_id = $2")
                .bind(account_id.cast_signed())
                .bind(group_id.cast_signed())
        }
        Change::RenameGroup { group_id, name } => {
            sqlx::query("UPDATE user_group SET name = $2, name_key = $3 WHERE id = $1")
                .bind(group_id.cast_signed())
                .bind(name)
                .bind(name_key(name))
        }
        Change::DeleteGroup { group_id } => {
            forget_settings(&mut *db, Subject::Group(*group_id)).await?;
            sqlx::query("DELETE FROM user_group WHERE id = $1").bind(group_id.cast_signed())
        }
        Change::RenameChannel { channel_id, name } => {
            sqlx::query("UPDATE channel SET name = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(name)
        }
        Change::SetInherit { channel_id, inherit } => {
            sqlx::query(
                "UPDATE channel SET inherit = $2, restricted = FALSE, password_hash = NULL
                 WHERE id = $1",
            )
            .bind(channel_id.cast_signed())
            .bind(inherit)
        }
        Change::SetAccess { channel_id, access, groups, password } => {
            let channel = channel_id.cast_signed();
            sqlx::query("UPDATE channel SET inherit = $2, restricted = $3 WHERE id = $1")
                .bind(channel)
                .bind(*access != ChannelAccess::Private)
                .bind(*access == ChannelAccess::Restricted)
                .execute(&mut *db)
                .await?;
            let password = match access {
                ChannelAccess::Restricted => password.as_deref(),
                ChannelAccess::Open | ChannelAccess::Private => Some(""),
            };
            if let Some(hash) = password {
                sqlx::query("UPDATE channel SET password_hash = $2 WHERE id = $1")
                    .bind(channel)
                    .bind(Some(hash).filter(|hash| !hash.is_empty()))
                    .execute(&mut *db)
                    .await?;
            }
            if *access != ChannelAccess::Restricted {
                return Ok(None);
            }
            // Whatever a rule for everybody was for, this takes its place. Groups that are denied
            // stay so, unless they are among the chosen ones.
            sqlx::query(
                "DELETE FROM permission_rule WHERE channel_id = $1 AND permission = $2
                     AND account_id IS NULL AND (group_id IS NULL OR allow)",
            )
            .bind(channel)
            .bind(Permission::Join.name())
            .execute(&mut *db)
            .await?;
            for group in groups {
                for statement in [
                    "DELETE FROM permission_rule
                     WHERE channel_id = $1 AND permission = $2 AND group_id = $3",
                    "INSERT INTO permission_rule (channel_id, permission, group_id, allow)
                     VALUES ($1, $2, $3, TRUE)",
                ] {
                    sqlx::query(statement)
                        .bind(channel)
                        .bind(Permission::Join.name())
                        .bind(group.cast_signed())
                        .execute(&mut *db)
                        .await?;
                }
            }
            return Ok(None);
        }
        Change::SetAfk { channel_id, afk } => {
            // Apart, as the unique index is checked row by row.
            if *afk {
                sqlx::query("UPDATE channel SET afk = false WHERE afk AND id <> $1")
                    .bind(channel_id.cast_signed())
                    .execute(&mut *db)
                    .await?;
            }
            sqlx::query("UPDATE channel SET afk = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(*afk)
        }
        Change::SetIcon { channel_id, png } => {
            let hash = match png {
                Some(png) => Some(put_icon(&mut *db, png).await?),
                None => None,
            };
            sqlx::query("UPDATE channel SET icon = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(hash)
        }
        Change::SetGroupIcon { group_id, png } => {
            let hash = match png {
                Some(png) => Some(put_icon(&mut *db, png).await?),
                None => None,
            };
            sqlx::query("UPDATE user_group SET icon = $2 WHERE id = $1")
                .bind(group_id.cast_signed())
                .bind(hash)
        }
        Change::SetParent { channel_id, parent_id } => {
            sqlx::query("UPDATE channel SET parent_id = $2 WHERE id = $1")
                .bind(channel_id.cast_signed())
                .bind(parent_id.map(u32::cast_signed))
        }
        Change::DeleteChannel { channel_id } => {
            sqlx::query("DELETE FROM channel WHERE id = $1").bind(channel_id.cast_signed())
        }
        Change::Unban { ban_id } => {
            sqlx::query("DELETE FROM ban WHERE id = $1").bind(ban_id.cast_signed())
        }
        Change::SetRule { subject, channel_id, permission, allow } => {
            let (group, account) = match subject {
                Subject::Everyone => (None, None),
                Subject::Group(id) => (Some(id.cast_signed()), None),
                Subject::Account(id) => (None, Some(id.cast_signed())),
            };
            let channel = channel_id.map(u32::cast_signed);
            // Replaced instead of updated: a conflict with missing values is not the same
            // in both databases.
            let removed = sqlx::query(
                "DELETE FROM permission_rule
                 WHERE group_id IS NOT DISTINCT FROM $1 AND account_id IS NOT DISTINCT FROM $2
                     AND channel_id IS NOT DISTINCT FROM $3 AND permission = $4",
            )
            .bind(group)
            .bind(account)
            .bind(channel)
            .bind(permission.name())
            .execute(&mut *db)
            .await?;
            let Some(allow) = allow else {
                return if removed.rows_affected() == 0 { Err(NOT_FOUND) } else { Ok(None) };
            };
            sqlx::query(
                "INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
                 VALUES ($1, $2, $3, $4, $5)",
            )
            .bind(group)
            .bind(account)
            .bind(channel)
            .bind(permission.name())
            .bind(*allow)
        }
    };
    if query.execute(&mut *db).await?.rows_affected() == 0 {
        return Err(NOT_FOUND);
    }
    if matches!(
        change,
        Change::SetIcon { .. }
            | Change::DeleteChannel { .. }
            | Change::SetGroupIcon { .. }
            | Change::DeleteGroup { .. }
    ) {
        sqlx::query(
            "DELETE FROM channel_icon
             WHERE hash NOT IN (SELECT icon FROM channel WHERE icon IS NOT NULL)
                 AND hash NOT IN (SELECT icon FROM user_group WHERE icon IS NOT NULL)",
        )
        .execute(db)
        .await?;
    }
    Ok(None)
}

pub(super) async fn record(
    db: &mut Conn,
    actor: Actor,
    change: &Change,
    access: &Access,
) -> Result<(), sqlx::Error> {
    let (actor_id, actor) = match actor {
        Actor::Console => (None, "server console".to_owned()),
        Actor::Guest => (None, "guest".to_owned()),
        Actor::Account(id) => (Some(id.cast_signed()), account_name(access, id)),
    };
    let entry = serde_json::to_value(change).unwrap_or_default();
    sqlx::query(
        "INSERT INTO audit_log (actor_id, actor, action, target, details)
         VALUES ($1, $2, $3, $4, $5)",
    )
    .bind(actor_id)
    .bind(actor)
    .bind(entry["action"].as_str())
    .bind(target(change, access))
    .bind(Json(&entry["details"]))
    .execute(db)
    .await?;
    Ok(())
}

/// Creates `names` if there are no channels at all, `afk_channel` among them for those who are
/// away.
pub(super) async fn first_channels(
    db: &mut Conn,
    names: &[String],
    afk_channel: Option<&str>,
) -> Result<(), sqlx::Error> {
    if !load(&mut *db).await?.channels.is_empty() {
        return Ok(());
    }
    let mut afk = afk_channel;
    for name in names {
        // Only one of them, even if the name comes twice.
        let is_afk = afk == Some(name.as_str());
        if is_afk {
            afk = None;
        }
        sqlx::query("INSERT INTO channel (name, afk) VALUES ($1, $2)")
            .bind(name)
            .bind(is_afk)
            .execute(&mut *db)
            .await?;
    }
    Ok(())
}

pub(super) async fn password_hash(
    db: &mut Conn,
    account: AccountId,
) -> Result<Option<(String, i32)>, sqlx::Error> {
    sqlx::query_as("SELECT password_hash, password_version FROM account WHERE id = $1")
        .bind(account.cast_signed())
        .fetch_optional(db)
        .await
}

pub(super) async fn totp_secret(
    db: &mut Conn,
    account: AccountId,
) -> Result<Option<Vec<u8>>, sqlx::Error> {
    let secret = sqlx::query_scalar("SELECT totp_secret FROM account WHERE id = $1")
        .bind(account.cast_signed())
        .fetch_optional(db)
        .await?;
    Ok(secret.flatten())
}

/// Keeps a picture, once however many channels and groups have it, and returns its hash.
async fn put_icon(db: &mut Conn, png: &[u8]) -> Result<String, sqlx::Error> {
    let hash = icon::hash(png);
    sqlx::query("INSERT INTO channel_icon (hash, png) VALUES ($1, $2) ON CONFLICT DO NOTHING")
        .bind(&hash)
        .bind(png)
        .execute(db)
        .await?;
    Ok(hash)
}

pub(super) async fn icon(db: &mut Conn, hash: &str) -> Result<Option<Vec<u8>>, sqlx::Error> {
    sqlx::query_scalar("SELECT png FROM channel_icon WHERE hash = $1")
        .bind(hash)
        .fetch_optional(db)
        .await
}

pub(super) async fn audit_log(
    db: &mut Conn,
    before: Option<i64>,
    limit: u32,
) -> Result<Vec<AuditEntry>, sqlx::Error> {
    type Row = (i64, i64, Option<i32>, String, String, String, Json<Value>);
    let rows: Vec<Row> =
        sqlx::query_as(AUDIT).bind(before).bind(i64::from(limit)).fetch_all(db).await?;
    let entry = |(id, at, actor_id, actor, action, target, Json(details)): Row| AuditEntry {
        id,
        at,
        actor_id,
        actor,
        action,
        target,
        details,
    };
    Ok(rows.into_iter().map(entry).collect())
}

/// Refuses who was disabled or banned while their request was still on its way.
fn still_welcome(actor: Actor, access: &Access) -> Result<(), Refusal> {
    let Actor::Account(id) = actor else { return Ok(()) };
    crate::hub::unwelcome(access, Some(id), None).map_or(Ok(()), Err)
}

/// All of a change but the transaction around it, which must keep out other changes.
pub(super) async fn change(
    db: &mut Conn,
    actor: Actor,
    change: &Change,
) -> Result<(Option<u32>, Access), Refusal> {
    let before = load(&mut *db).await?;
    still_welcome(actor, &before)?;
    // First, or the reasons would tell anybody which accounts there are and what they have.
    if !allowed(actor, change, &before) {
        return Err(DENIED);
    }
    check(change, &before)?;
    let id = apply(&mut *db, change).await?;
    let after = load(&mut *db).await?;
    if before.has_administrator() && !after.has_administrator() {
        return Err(refuse(
            ErrorCode::InvalidRequest,
            "afterwards nobody could manage permissions any more",
        ));
    }
    record(&mut *db, actor, change, &before).await?;
    Ok((id, after))
}

/// The settings whose names start with `prefix`.
pub(super) async fn settings_with(
    db: &mut Conn,
    prefix: &str,
) -> Result<std::collections::BTreeMap<String, String>, sqlx::Error> {
    let rows: Vec<(String, String)> =
        sqlx::query_as("SELECT name, value FROM setting WHERE substr(name, 1, length($1)) = $1")
            .bind(prefix)
            .fetch_all(db)
            .await?;
    Ok(rows.into_iter().collect())
}

/// Writes settings, replacing what is there.
pub(super) async fn put_settings(
    db: &mut Conn,
    values: &[(&str, String)],
) -> Result<(), sqlx::Error> {
    for (name, value) in values {
        sqlx::query(
            "INSERT INTO setting (name, value) VALUES ($1, $2)
             ON CONFLICT (name) DO UPDATE SET value = excluded.value",
        )
        .bind(name)
        .bind(value)
        .execute(&mut *db)
        .await?;
    }
    Ok(())
}

/// The id of this server, made up at the first start.
pub(super) async fn server_id(db: &mut Conn) -> Result<String, sqlx::Error> {
    let mut random = [0u8; 16];
    getrandom::fill(&mut random).map_err(|e| sqlx::Error::Protocol(e.to_string()))?;
    let made_up: String = random.iter().map(|b| format!("{b:02x}")).collect();
    sqlx::query("INSERT INTO setting (name, value) VALUES ('server_id', $1) ON CONFLICT (name) DO NOTHING")
        .bind(made_up)
        .execute(&mut *db)
        .await?;
    sqlx::query_scalar("SELECT value FROM setting WHERE name = 'server_id'").fetch_one(db).await
}

/// Finds the profile with this key, or creates it, and notes that it came with this name.
/// `bound`: it has proven which server it sees. Returns whether anything in [`load`] changed.
pub(super) async fn seen_profile(
    db: &mut Conn,
    public_key: &[u8],
    name: &str,
    bound: bool,
) -> Result<(AccountId, bool), sqlx::Error> {
    let known: Option<(i32, String, bool)> =
        sqlx::query_as("SELECT id, name, bound_login FROM account WHERE public_key = $1")
            .bind(public_key)
            .fetch_optional(&mut *db)
            .await?;
    if let Some((id, before, was_bound)) = known {
        sqlx::query(SEEN).bind(id).bind(name).execute(&mut *db).await?;
        if bound && !was_bound {
            set_bound_login(db, id).await?;
        }
        return Ok((id.cast_unsigned(), before != name || (bound && !was_bound)));
    }
    let key: String = public_key.iter().map(|b| format!("{b:02x}")).collect();
    let id: i32 = sqlx::query_scalar(NEW_PROFILE)
        .bind(name)
        .bind(format!("#{key}"))
        .bind(public_key)
        .fetch_one(&mut *db)
        .await?;
    if bound {
        set_bound_login(db, id).await?;
    }
    Ok((id.cast_unsigned(), true))
}

async fn set_bound_login(db: &mut Conn, id: i32) -> Result<(), sqlx::Error> {
    sqlx::query("UPDATE account SET bound_login = TRUE WHERE id = $1").bind(id).execute(db).await?;
    Ok(())
}

/// When each profile was last there, in seconds since 1970.
pub(super) async fn last_seen(db: &mut Conn) -> Result<BTreeMap<AccountId, i64>, sqlx::Error> {
    let rows: Vec<(i32, i64)> = sqlx::query_as(LAST_SEEN).fetch_all(db).await?;
    Ok(rows.into_iter().map(|(id, at)| (id.cast_unsigned(), at)).collect())
}

pub(super) async fn backup(db: &mut Conn) -> Result<Backup, sqlx::Error> {
    let created_at: i64 = sqlx::query_scalar(NOW).fetch_one(&mut *db).await?;
    let settings: Vec<(String, String)> =
        sqlx::query_as("SELECT name, value FROM setting").fetch_all(&mut *db).await?;
    let groups: Vec<(i32, String, String, Option<String>)> =
        sqlx::query_as("SELECT id, name, name_key, icon FROM user_group ORDER BY id")
            .fetch_all(&mut *db)
            .await?;
    let members: Vec<(i32, i32)> =
        sqlx::query_as("SELECT account_id, group_id FROM membership ORDER BY group_id")
            .fetch_all(&mut *db)
            .await?;
    type AccountRow = (
        i32,
        String,
        String,
        String,
        i32,
        bool,
        i64,
        bool,
        Option<Vec<u8>>,
        Option<Vec<u8>>,
        Option<i64>,
    );
    let accounts: Vec<AccountRow> = sqlx::query_as(BACKUP_ACCOUNTS).fetch_all(&mut *db).await?;
    let secrets: BTreeMap<i32, Vec<u8>> =
        sqlx::query_as("SELECT id, totp_secret FROM account WHERE totp_secret IS NOT NULL")
            .fetch_all(&mut *db)
            .await?
            .into_iter()
            .collect();
    let bound: BTreeSet<i32> = sqlx::query_scalar("SELECT id FROM account WHERE bound_login")
        .fetch_all(&mut *db)
        .await?
        .into_iter()
        .collect();
    let channels: Vec<ChannelRow> = sqlx::query_as(
        "SELECT id, name, inherit, restricted, parent_id, afk, icon, password_hash
         FROM channel ORDER BY id",
    )
    .fetch_all(&mut *db)
    .await?;
    let icons: BTreeMap<String, Vec<u8>> =
        sqlx::query_as("SELECT hash, png FROM channel_icon")
            .fetch_all(&mut *db)
            .await?
            .into_iter()
            .collect();
    type RuleRow = (Option<i32>, Option<i32>, Option<i32>, String, bool);
    let rules: Vec<RuleRow> = sqlx::query_as(
        "SELECT group_id, account_id, channel_id, permission, allow FROM permission_rule",
    )
    .fetch_all(&mut *db)
    .await?;
    type BanRow = (i32, String, Option<i32>, Option<String>, String, i64, Option<i64>);
    let bans: Vec<BanRow> = sqlx::query_as(BACKUP_BANS).fetch_all(&mut *db).await?;
    type AuditRow = (i64, i64, Option<i32>, String, String, String, Json<Value>);
    let audit: Vec<AuditRow> = sqlx::query_as(BACKUP_AUDIT).fetch_all(&mut *db).await?;

    Ok(Backup {
        openspeak_backup: if channels.iter().any(|(_, _, _, restricted, ..)| *restricted) {
            2
        } else {
            1
        },
        created_at,
        permissions: Some(Permission::ALL.map(Permission::name).to_vec()),
        settings: settings.into_iter().collect(),
        groups: groups
            .into_iter()
            .map(|(id, name, name_key, icon)| BackupGroup {
                id,
                name,
                name_key,
                icon: encode_bytes(icon.and_then(|hash| icons.get(&hash).cloned())),
            })
            .collect(),
        accounts: accounts
            .into_iter()
            .map(|(id, name, name_key, password_hash, password_version, disabled, created_at, bot,
                   key_hash, public_key, last_seen)| BackupAccount {
                id,
                name,
                name_key,
                password_hash,
                password_version,
                disabled,
                created_at,
                bot,
                key_hash: encode_bytes(key_hash),
                public_key: encode_bytes(public_key),
                last_seen,
                groups: members.iter().filter(|(a, _)| *a == id).map(|(_, g)| *g).collect(),
                totp_secret: encode_bytes(secrets.get(&id).cloned()),
                bound_login: bound.contains(&id),
            })
            .collect(),
        channels: channels
            .into_iter()
            .map(|(id, name, inherit, restricted, parent_id, afk, icon, password_hash)| BackupChannel {
                id,
                name,
                inherit,
                restricted,
                password_hash,
                parent_id,
                afk,
                icon: encode_bytes(icon.and_then(|hash| icons.get(&hash).cloned())),
            })
            .collect(),
        rules: rules
            .into_iter()
            .map(|(group_id, account_id, channel_id, permission, allow)| BackupRule {
                group_id,
                account_id,
                channel_id,
                permission,
                allow,
            })
            .collect(),
        bans: bans
            .into_iter()
            .map(|(id, name, account_id, ip, reason, created_at, expires_at)| BackupBan {
                id,
                name,
                account_id,
                ip,
                reason,
                created_at,
                expires_at,
            })
            .collect(),
        audit_log: audit
            .into_iter()
            .map(|(id, at, actor_id, actor, action, target, Json(details))| BackupAudit {
                id,
                at,
                actor_id,
                actor,
                action,
                target,
                details,
            })
            .collect(),
    })
}

/// Keeps a picture from a backup and returns its hash.
async fn restore_icon(db: &mut Conn, icon: Option<&String>) -> Result<Option<String>, Refusal> {
    let Some(png) = decode_bytes(icon)? else { return Ok(None) };
    if !icon::valid(&png) {
        return Err(refuse(ErrorCode::InvalidRequest, "the backup is damaged"));
    }
    Ok(Some(put_icon(db, &png).await?))
}

/// Replaces everything with the backup. Refuses one after which nobody could manage
/// permissions, or without channels, and notes the restore in the restored audit log.
pub(super) async fn restore(
    db: &mut Conn,
    actor: Actor,
    backup: &Backup,
    change: &Change,
) -> Result<Access, Refusal> {
    let before = load(&mut *db).await?;
    still_welcome(actor, &before)?;
    if !allowed(actor, change, &before) {
        return Err(DENIED);
    }
    for statement in [
        "DELETE FROM membership",
        "DELETE FROM permission_rule",
        "DELETE FROM ban",
        "DELETE FROM account",
        "DELETE FROM user_group",
        "DELETE FROM channel",
        "DELETE FROM channel_icon",
        "DELETE FROM audit_log",
        "DELETE FROM setting",
    ] {
        sqlx::query(statement).execute(&mut *db).await?;
    }
    for g in &backup.groups {
        sqlx::query(RESTORE_GROUP)
            .bind(g.id)
            .bind(&g.name)
            .bind(&g.name_key)
            .execute(&mut *db)
            .await?;
        if let Some(hash) = restore_icon(&mut *db, g.icon.as_ref()).await? {
            sqlx::query("UPDATE user_group SET icon = $2 WHERE id = $1")
                .bind(g.id)
                .bind(hash)
                .execute(&mut *db)
                .await?;
        }
    }
    for a in &backup.accounts {
        sqlx::query(RESTORE_ACCOUNT)
            .bind(a.id)
            .bind(&a.name)
            .bind(&a.name_key)
            .bind(&a.password_hash)
            .bind(a.password_version)
            .bind(a.disabled)
            .bind(a.created_at)
            .bind(a.bot)
            .bind(decode_bytes(a.key_hash.as_ref())?)
            .bind(decode_bytes(a.public_key.as_ref())?)
            .bind(a.last_seen)
            .execute(&mut *db)
            .await?;
        if let Some(secret) = decode_bytes(a.totp_secret.as_ref())? {
            sqlx::query("UPDATE account SET totp_secret = $2 WHERE id = $1")
                .bind(a.id)
                .bind(secret)
                .execute(&mut *db)
                .await?;
        }
        if a.bound_login {
            set_bound_login(&mut *db, a.id).await?;
        }
        for group in &a.groups {
            sqlx::query("INSERT INTO membership (account_id, group_id) VALUES ($1, $2)")
                .bind(a.id)
                .bind(group)
                .execute(&mut *db)
                .await?;
        }
    }
    // Parents may come after their children, so they are set afterwards.
    for c in &backup.channels {
        sqlx::query(RESTORE_CHANNEL)
            .bind(c.id)
            .bind(&c.name)
            .bind(c.inherit)
            .bind(c.restricted)
            .bind(&c.password_hash)
            .bind(c.afk)
            .execute(&mut *db)
            .await?;
        if let Some(hash) = restore_icon(&mut *db, c.icon.as_ref()).await? {
            sqlx::query("UPDATE channel SET icon = $2 WHERE id = $1")
                .bind(c.id)
                .bind(hash)
                .execute(&mut *db)
                .await?;
        }
    }
    for c in backup.channels.iter().filter(|c| c.parent_id.is_some()) {
        sqlx::query("UPDATE channel SET parent_id = $2 WHERE id = $1")
            .bind(c.id)
            .bind(c.parent_id)
            .execute(&mut *db)
            .await?;
    }
    for r in &backup.rules {
        sqlx::query(
            "INSERT INTO permission_rule (group_id, account_id, channel_id, permission, allow)
             VALUES ($1, $2, $3, $4, $5)",
        )
        .bind(r.group_id)
        .bind(r.account_id)
        .bind(r.channel_id)
        .bind(&r.permission)
        .bind(r.allow)
        .execute(&mut *db)
        .await?;
    }
    for b in &backup.bans {
        sqlx::query(RESTORE_BAN)
            .bind(b.id)
            .bind(&b.name)
            .bind(b.account_id)
            .bind(&b.ip)
            .bind(&b.reason)
            .bind(b.created_at)
            .bind(b.expires_at)
            .execute(&mut *db)
            .await?;
    }
    for e in &backup.audit_log {
        sqlx::query(RESTORE_AUDIT)
            .bind(e.id)
            .bind(e.at)
            .bind(e.actor_id)
            .bind(&e.actor)
            .bind(&e.action)
            .bind(&e.target)
            .bind(Json(&e.details))
            .execute(&mut *db)
            .await?;
    }
    for (name, value) in &backup.settings {
        sqlx::query("INSERT INTO setting (name, value) VALUES ($1, $2)")
            .bind(name)
            .bind(value)
            .execute(&mut *db)
            .await?;
    }
    for statement in AFTER_RESTORE.iter().copied() {
        sqlx::query(statement).execute(&mut *db).await?;
    }

    let after = load(&mut *db).await.map_err(|e| {
        tracing::warn!("a backup that cannot be read: {e}");
        refuse(ErrorCode::InvalidRequest, "the backup is damaged")
    })?;
    if after.channels.is_empty() {
        return Err(refuse(ErrorCode::InvalidRequest, "the backup has no channels"));
    }
    if !after.has_administrator() {
        let message = "after this backup nobody could manage permissions";
        return Err(refuse(ErrorCode::InvalidRequest, message));
    }
    record(&mut *db, actor, change, &before).await?;
    Ok(after)
}

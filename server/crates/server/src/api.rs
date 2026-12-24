//! The HTTP API for administration, documented in `docs/api.md`.

use std::collections::BTreeSet;
use std::net::IpAddr;
use std::sync::Arc;
use std::sync::atomic::Ordering::Relaxed;
use std::time::Duration;

use axum::extract::rejection::{JsonRejection, PathRejection, QueryRejection};
use axum::extract::{DefaultBodyLimit, FromRequest, FromRequestParts, Request, State};
use axum::http::request::Parts;
use axum::http::{HeaderValue, StatusCode, header};
use axum::middleware::{map_request, map_response};
use axum::response::{IntoResponse, Response};
use axum::routing::{delete, get, patch, post, put};
use axum::{Json, Router};
use futures_util::{StreamExt, stream};
use openspeak_protocol::{AccountId, ChannelId, ErrorCode, Permission, SessionId};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use tokio::time::{Instant, timeout_at};

use crate::ClientIp;
use crate::access::{
    Access, Account, ChannelAccess, GroupId, MAX_SCREEN_KBPS, MIN_SCREEN_KBPS, Rate, StoredChannel,
    Subject,
};
use crate::icon_search::{Findings, IconSearch};
use crate::password;
use crate::refusal::{DENIED, NOT_FOUND, Refusal, refuse};
use crate::server::{Entrance, Server, new_bot_key};
use crate::store::{Actor, AuditEntry, Backup, Change};
use crate::text::{clean_message, clean_reason};
use crate::two_factor;

const MAX_AUDIT_ENTRIES: u32 = 200;
const MAX_BACKUP_BYTES: usize = 256 * 1024 * 1024;
/// For what somebody without a login may send.
const MAX_SMALL_BYTES: usize = 16 * 1024;
/// How long the body of a request may take to arrive. The largest ones are icons, of 45 KB.
const BODY_TIMEOUT: Duration = Duration::from_secs(15);

type Shared = State<Arc<Server>>;
type Result<T, E = Refusal> = std::result::Result<T, E>;
type Created = (StatusCode, Json<Value>);

pub fn routes() -> Router<Arc<Server>> {
    Router::new()
        .route("/login", post(login).layer(DefaultBodyLimit::max(MAX_SMALL_BYTES)).delete(logout))
        .route("/me", get(me))
        .route("/status", get(status))
        .route("/server", get(server_settings).patch(edit_server))
        .route("/announcements", post(announce))
        .route("/backup", post(backup).layer(DefaultBodyLimit::max(MAX_SMALL_BYTES)))
        .route("/sessions/{id}/move", post(move_session))
        .route("/sessions/{id}/kick", post(kick_session))
        .route("/sessions/{id}/ban", post(ban_session))
        .route("/sessions/{id}/mute", put(mute_session))
        .route("/stats", get(stats))
        .route("/me/password", put(change_own_password))
        .route(
            "/me/two-factor",
            post(new_two_factor).put(enable_two_factor).delete(disable_two_factor),
        )
        .route("/accounts", get(accounts).post(create_account))
        .route("/accounts/{id}", patch(edit_account).delete(delete_account))
        .route("/accounts/{id}/permissions", get(explain_permissions))
        .route("/accounts/{id}/hand-over", post(hand_over))
        .route("/accounts/{id}/groups/{group}", put(add_to_group).delete(remove_from_group))
        .route("/accounts/{id}/screen-limit", put(set_account_screen_limit))
        .route("/accounts/{id}/two-factor", delete(reset_two_factor))
        .route("/bots", post(create_bot))
        .route("/bots/{id}/key", post(renew_bot_key))
        .route("/groups", get(groups).post(create_group))
        .route("/groups/{id}", patch(rename_group).delete(delete_group))
        .route("/groups/{id}/icon", put(set_group_icon).delete(remove_group_icon))
        .route("/groups/{id}/screen-limit", put(set_group_screen_limit))
        .route("/channels", get(channels).post(create_channel))
        .route("/channels/{id}", patch(edit_channel).delete(delete_channel))
        .route("/channels/{id}/access", put(set_channel_access))
        .route("/channels/{id}/icon", put(set_icon).delete(remove_icon))
        .route("/icons/{hash}", get(icon))
        .route("/icon-search", get(search_icons))
        .route("/icon-search/picture", get(found_picture))
        .route("/rules", get(rules).put(set_rule))
        .route("/bans", get(bans).post(ban))
        .route("/bans/{id}", delete(unban))
        .route("/audit", get(audit))
        .layer(map_request(body_in_time))
        // A backup holds the whole audit log, which can be large. So it may also take its time, as
        // it is only read for those who may restore it.
        .route("/restore", post(restore).layer(DefaultBodyLimit::max(MAX_BACKUP_BYTES)))
        .layer(map_response(never_kept))
}

/// What bots use with their key. They may be anywhere, unlike those who manage the server.
pub fn for_bots() -> Router<Arc<Server>> {
    Router::new()
        .route("/messages", post(bot_message).layer(DefaultBodyLimit::max(MAX_SMALL_BYTES)))
        .layer(map_request(body_in_time))
        .layer(map_response(never_kept))
}

async fn never_kept(mut answer: Response) -> Response {
    let never = HeaderValue::from_static("no-store");
    answer.headers_mut().entry(header::CACHE_CONTROL).or_insert(never);
    answer
}

/// Gives up on the body of a request that does not arrive in time, or it would keep the connection
/// open for good.
async fn body_in_time(request: Request) -> Request {
    let until = Instant::now() + BODY_TIMEOUT;
    request.map(|body| {
        let chunks = stream::unfold(body.into_data_stream(), move |mut body| async move {
            let next = match timeout_at(until, body.next()).await {
                Ok(next) => next?,
                Err(late) => Err(axum::Error::new(late)),
            };
            Some((next, body))
        });
        axum::body::Body::from_stream(chunks)
    })
}

impl IntoResponse for Refusal {
    fn into_response(self) -> Response {
        let status = match self.code {
            ErrorCode::AuthenticationFailed
            | ErrorCode::NotAuthenticated
            | ErrorCode::TwoFactorRequired => StatusCode::UNAUTHORIZED,
            ErrorCode::PermissionDenied | ErrorCode::Banned => StatusCode::FORBIDDEN,
            ErrorCode::NotFound => StatusCode::NOT_FOUND,
            ErrorCode::NameTaken => StatusCode::CONFLICT,
            ErrorCode::TooManyAttempts | ErrorCode::TooManyMessages => {
                StatusCode::TOO_MANY_REQUESTS
            }
            ErrorCode::Unavailable => StatusCode::SERVICE_UNAVAILABLE,
            _ => StatusCode::BAD_REQUEST,
        };
        let body = json!({ "error": { "code": self.code, "message": self.message } });
        (status, Json(body)).into_response()
    }
}

// axum's extractors, wrapped so that their errors look like all others.

#[derive(FromRequest)]
#[from_request(via(axum::Json), rejection(Refusal))]
struct Body<T>(T);

#[derive(FromRequestParts)]
#[from_request(via(axum::extract::Path), rejection(Refusal))]
struct Path<T>(T);

#[derive(FromRequestParts)]
#[from_request(via(axum::extract::Query), rejection(Refusal))]
struct Query<T>(T);

macro_rules! invalid_request {
    ($($rejection:ty),*) => {$(
        impl From<$rejection> for Refusal {
            fn from(e: $rejection) -> Self {
                Self { code: ErrorCode::InvalidRequest, message: e.body_text().into() }
            }
        }
    )*};
}
invalid_request!(JsonRejection, PathRejection, QueryRejection);

/// The account that sent the request, taken from its token.
struct User(AccountId);

impl FromRequestParts<Arc<Server>> for User {
    type Rejection = Refusal;

    async fn from_request_parts(parts: &mut Parts, server: &Arc<Server>) -> Result<Self> {
        server.token_account(token(parts).unwrap_or_default()).map(Self)
    }
}

fn token(parts: &Parts) -> Option<&str> {
    parts.headers.get(header::AUTHORIZATION)?.to_str().ok()?.strip_prefix("Bearer ")
}

impl User {
    /// Reads from the current state if the account has one of the permissions.
    fn read<T>(
        &self,
        server: &Server,
        permissions: &[Permission],
        read: impl FnOnce(&Access) -> T,
    ) -> Result<T> {
        server.hub.with_access(|access| {
            if permissions.iter().any(|p| access.can(Some(self.0), *p, None)) {
                Ok(read(access))
            } else {
                Err(DENIED)
            }
        })
    }

    async fn change(&self, server: &Server, change: Change) -> Result<StatusCode> {
        server.change(Actor::Account(self.0), change).await?;
        Ok(StatusCode::NO_CONTENT)
    }

    async fn create(&self, server: &Server, change: Change) -> Result<Created> {
        let id = server.change(Actor::Account(self.0), change).await?;
        Ok((StatusCode::CREATED, Json(json!({ "id": id }))))
    }
}

#[derive(Deserialize)]
struct Login {
    name: String,
    password: String,
    /// From the authenticator app, for accounts that have one.
    #[serde(default)]
    code: Option<String>,
}

async fn login(
    State(server): Shared,
    ClientIp(ip): ClientIp,
    Body(body): Body<Login>,
) -> Result<Json<Value>> {
    let login = server.check_account(Entrance::Web, &body.name, &body.password, ip).await?;
    server.check_code(login.account, body.code.as_deref(), ip).await?;
    server.check_welcome(login.account)?;
    server.note_login(login.account, ip).await?;
    Ok(Json(json!({ "token": server.issue_token(login)? })))
}

async fn logout(State(server): Shared, _: User, parts: Parts) -> StatusCode {
    if let Some(token) = token(&parts) {
        server.revoke_token(token);
    }
    StatusCode::NO_CONTENT
}

async fn me(State(server): Shared, User(id): User) -> Json<Value> {
    Json(server.hub.with_access(|access| {
        json!({
            "id": id,
            "name": access.accounts.get(&id).map(|a| &a.name),
            "two_factor": access.accounts.get(&id).is_some_and(|a| a.two_factor),
            "permissions": access.permissions(Some(id), None),
            "channels": access.exceptions(Some(id)),
        })
    }))
}

/// What everyone connected to the voice server can see as well.
async fn status(State(server): Shared, _: User) -> Json<Value> {
    let (name, max_users, channels, users) = server.hub.overview();
    let slowest = server.hub.media().stats().forward_micros_max.load(Relaxed);
    Json(json!({
        "name": name,
        "version": env!("CARGO_PKG_VERSION"),
        "uptime": server.started.elapsed().as_secs(),
        "max_users": max_users,
        "channels": channels,
        "users": users,
        "slowest_forward_micros": slowest,
        // For links that let clients trust the certificate the server made for itself.
        "fingerprint": server.tls.as_ref().and_then(|tls| tls.fingerprint()),
        "web_client": server.web_client() == Some(true),
    }))
}

async fn server_settings(State(server): Shared, _: User) -> Json<Value> {
    let (name, max_users, ..) = server.hub.overview();
    let max_screen_kbps = server.hub.max_screen_kbps();
    let (message_rate, channel_rate) =
        server.hub.with_access(|a| (a.message_rate(), a.channel_rate()));
    Json(json!({
        "name": name,
        "max_users": max_users,
        "max_screen_kbps": max_screen_kbps,
        "message_rate": message_rate,
        "channel_rate": channel_rate,
        "password": server.has_password(),
        "icon_search": server.icon_search.is_some(),
        "web_client": server.web_client(),
    }))
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct EditServer {
    name: Option<String>,
    max_users: Option<u32>,
    max_screen_kbps: Option<u32>,
    message_rate: Option<Rate>,
    channel_rate: Option<Rate>,
    /// Empty for none.
    password: Option<String>,
    web_client: Option<bool>,
}

async fn edit_server(
    State(server): Shared,
    user: User,
    Body(edit): Body<EditServer>,
) -> Result<StatusCode> {
    let invalid = |message: &'static str| Refusal {
        code: ErrorCode::InvalidRequest,
        message: message.into(),
    };
    let fields = [
        edit.name.is_some(),
        edit.max_users.is_some(),
        edit.max_screen_kbps.is_some(),
        edit.message_rate.is_some(),
        edit.channel_rate.is_some(),
        edit.password.is_some(),
        edit.web_client.is_some(),
    ];
    if fields.into_iter().filter(|&f| f).count() != 1 {
        return Err(invalid(
            "one of name, max_users, max_screen_kbps, message_rate, channel_rate, password and \
             web_client, and only one",
        ));
    }
    match edit {
        EditServer { password: Some(password), .. } => {
            // Hashing takes a while, which is not for everybody to ask for.
            user.read(&server, &[Permission::ManageServer], |_| ())?;
            let hash = match password.as_str() {
                "" => None,
                password => Some(password::hash_shared(password).await?),
            };
            user.change(&server, Change::SetServerPassword { hash }).await
        }
        EditServer { web_client: Some(enabled), .. } => {
            if server.web_client().is_none() {
                return Err(invalid("the web client was turned off when the server started"));
            }
            user.change(&server, Change::SetWebClient { enabled }).await
        }
        EditServer { message_rate: Some(rate), .. } => {
            user.change(&server, Change::SetMessageRate { rate }).await
        }
        EditServer { channel_rate: Some(rate), .. } => {
            user.change(&server, Change::SetChannelRate { rate }).await
        }
        EditServer { name: Some(name), max_users: None, max_screen_kbps: None, .. } => {
            user.change(&server, Change::SetServerName { name: name.trim().into() }).await
        }
        EditServer { name: None, max_users: Some(max_users), max_screen_kbps: None, .. } => {
            if !(1..=10_000).contains(&max_users) {
                return Err(invalid("between 1 and 10000 may connect at once"));
            }
            user.change(&server, Change::SetMaxUsers { max_users }).await
        }
        EditServer {
            name: None, max_users: None, max_screen_kbps: Some(max_screen_kbps), ..
        } => {
            if server.hub.max_screen_kbps() == 0 {
                return Err(invalid("screens were turned off when the server started"));
            }
            if !(MIN_SCREEN_KBPS..=MAX_SCREEN_KBPS).contains(&max_screen_kbps) {
                return Err(invalid("a screen may use between 500 and 50000 kbit/s"));
            }
            user.change(&server, Change::SetMaxScreenKbps { max_screen_kbps }).await
        }
        _ => unreachable!("exactly one field was checked above"),
    }
}

#[derive(Deserialize)]
struct Announcement {
    text: String,
}

/// Tells everybody who is connected.
async fn announce(
    State(server): Shared,
    user: User,
    Body(Announcement { text }): Body<Announcement>,
) -> Result<Json<Value>> {
    let text = clean_message(&text).ok_or(Refusal {
        code: ErrorCode::InvalidRequest,
        message: "messages have 1 to 2000 characters".into(),
    })?;
    user.change(&server, Change::Announce {}).await?;
    Ok(Json(json!({ "people": server.hub.announce(&text) })))
}

/// Backups hold the secrets of every account and replace all permissions, so they are only for
/// those who can get any right anyway.
fn may_back_up(server: &Server, user: &User) -> Result<()> {
    user.read(server, &[Permission::ManageServer], |_| ())?;
    user.read(server, &[Permission::ManagePermissions], |_| ())
}

/// Asks whoever is logged in for the password again, and for a code if the account has an
/// authenticator app: a stolen token must not be enough to take over the account or the server.
async fn confirm(
    server: &Server,
    user: &User,
    password: &str,
    code: Option<&str>,
    ip: IpAddr,
) -> Result<()> {
    let name = account_name(server, user.0)?;
    server.check_account(Entrance::Web, &name, password, ip).await?;
    server.check_code(user.0, code, ip).await
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Download {
    password: String,
    code: Option<String>,
}

/// Everything in the database, to download.
async fn backup(
    State(server): Shared,
    user: User,
    ClientIp(ip): ClientIp,
    Body(body): Body<Download>,
) -> Result<Response> {
    may_back_up(&server, &user)?;
    confirm(&server, &user, &body.password, body.code.as_deref(), ip).await?;
    server.change(Actor::Account(user.0), Change::DownloadBackup {}).await?;
    let backup = server.store()?.backup().await?;
    let name = format!("attachment; filename=\"openspeak-backup-{}.json\"", backup.created_at);
    let mut response = Json(backup).into_response();
    if let Ok(value) = HeaderValue::from_str(&name) {
        response.headers_mut().insert(header::CONTENT_DISPOSITION, value);
    }
    Ok(response)
}

#[derive(Deserialize)]
struct Restore {
    password: String,
    code: Option<String>,
    backup: Backup,
}

async fn restore(
    State(server): Shared,
    user: User,
    ClientIp(ip): ClientIp,
    request: axum::extract::Request,
) -> Result<Json<Value>> {
    // Before the upload is read, which may be large, and the database is saved for it.
    may_back_up(&server, &user)?;
    let Body(body) = Body::<Restore>::from_request(request, &server).await?;
    confirm(&server, &user, &body.password, body.code.as_deref(), ip).await?;
    let saved_as = server.restore(Actor::Account(user.0), body.backup).await?;
    Ok(Json(json!({ "saved_as": saved_as })))
}

#[derive(Deserialize)]
struct MoveTo {
    channel_id: ChannelId,
}

/// The same as in the voice client, for somebody who is connected now.
async fn move_session(
    State(server): Shared,
    User(account): User,
    Path(session_id): Path<SessionId>,
    Body(MoveTo { channel_id }): Body<MoveTo>,
) -> Result<StatusCode> {
    server.move_as(Actor::Account(account), None, session_id, channel_id).await?;
    Ok(StatusCode::NO_CONTENT)
}

#[derive(Deserialize)]
struct KickSession {
    #[serde(default)]
    reason: String,
}

async fn kick_session(
    State(server): Shared,
    User(account): User,
    Path(session_id): Path<SessionId>,
    Body(KickSession { reason }): Body<KickSession>,
) -> Result<StatusCode> {
    server.kick_as(Actor::Account(account), session_id, &reason).await?;
    Ok(StatusCode::NO_CONTENT)
}

#[derive(Deserialize)]
struct BanSession {
    #[serde(default)]
    reason: String,
    /// Forever if missing.
    #[serde(default)]
    minutes: Option<u32>,
}

async fn ban_session(
    State(server): Shared,
    User(account): User,
    Path(session_id): Path<SessionId>,
    Body(BanSession { reason, minutes }): Body<BanSession>,
) -> Result<StatusCode> {
    server.ban_as(Actor::Account(account), session_id, &reason, minutes).await?;
    Ok(StatusCode::NO_CONTENT)
}

#[derive(Deserialize)]
struct MuteSession {
    muted: bool,
}

async fn mute_session(
    State(server): Shared,
    User(account): User,
    Path(session_id): Path<SessionId>,
    Body(MuteSession { muted }): Body<MuteSession>,
) -> Result<StatusCode> {
    server.mute_as(Actor::Account(account), session_id, muted).await?;
    Ok(StatusCode::NO_CONTENT)
}

/// The last hour of the server's load, for the overview.
async fn stats(State(server): Shared, _: User) -> Json<Value> {
    Json(json!({
        "interval": server.history.interval.as_secs_f64(),
        "samples": server.history.samples(),
    }))
}

#[derive(Deserialize)]
struct Place {
    channel_id: Option<ChannelId>,
}

/// Answers "why can they do this?" with the rule that decides, if there is one.
async fn explain_permissions(
    State(server): Shared,
    user: User,
    Path(account): Path<AccountId>,
    Query(Place { channel_id }): Query<Place>,
) -> Result<Json<Value>> {
    user.read(&server, &[Permission::ManagePermissions], |access| {
        if !access.accounts.contains_key(&account) {
            return Err(NOT_FOUND);
        }
        let explain = |permission: Permission| {
            let rule = access.decide(Some(account), permission, channel_id);
            let allowed = rule.is_some_and(|r| r.allow);
            json!({ "permission": permission, "allowed": allowed, "rule": rule })
        };
        let relevant = |p: &Permission| channel_id.is_none() || p.per_channel();
        Ok(Json(Permission::ALL.into_iter().filter(relevant).map(explain).collect()))
    })?
}

#[derive(Deserialize)]
struct NewPassword {
    old_password: String,
    password: String,
}

/// Ends all logins of the account, including this one.
async fn change_own_password(
    State(server): Shared,
    user: User,
    ClientIp(ip): ClientIp,
    Body(body): Body<NewPassword>,
) -> Result<StatusCode> {
    let name = account_name(&server, user.0)?;
    // A stolen token must not be enough to take over the account.
    server.check_account(Entrance::Web, &name, &body.old_password, ip).await?;
    let password_hash = password::hash(&body.password).await?;
    user.change(&server, Change::SetPassword { account_id: user.0, password_hash }).await
}

/// A new secret for an authenticator app, to show. Nothing is stored until a code from the
/// app confirms it at `PUT /me/two-factor`.
async fn new_two_factor(State(server): Shared, user: User) -> Result<Json<Value>> {
    let name = account_name(&server, user.0)?;
    let (server_name, ..) = server.hub.overview();
    let issuer = match server_name.trim() {
        "" => "OpenSpeak".to_owned(),
        name => name.to_owned(),
    };
    let secret = two_factor::new_secret()?;
    let uri = two_factor::uri(&issuer, &name, &secret);
    Ok(Json(json!({
        "secret": two_factor::encode(&secret),
        "uri": uri,
        "qr": two_factor::qr(&uri)?,
    })))
}

#[derive(Deserialize)]
struct EnableTwoFactor {
    password: String,
    /// As `POST /me/two-factor` gave it.
    secret: String,
    code: String,
}

/// Ends all logins of the account, including this one.
async fn enable_two_factor(
    State(server): Shared,
    user: User,
    ClientIp(ip): ClientIp,
    Body(body): Body<EnableTwoFactor>,
) -> Result<StatusCode> {
    let name = account_name(&server, user.0)?;
    // As for a new password: a stolen token must not be enough.
    server.check_account(Entrance::Web, &name, &body.password, ip).await?;
    let secret =
        two_factor::decode(&body.secret)
            .filter(|s| s.len() == two_factor::SECRET_BYTES)
            .ok_or(Refusal { code: ErrorCode::InvalidRequest, message: "invalid secret".into() })?;
    let Some(step) = two_factor::check(&secret, &body.code) else {
        let message = "wrong code; is the clock of the phone right?";
        return Err(Refusal { code: ErrorCode::AuthenticationFailed, message: message.into() });
    };
    let change = Change::SetTwoFactor { account_id: user.0, secret: Some(secret) };
    let answer = user.change(&server, change).await?;
    server.code_used(user.0, step);
    Ok(answer)
}

#[derive(Deserialize)]
struct DisableTwoFactor {
    password: String,
    code: String,
}

/// Ends all logins of the account, including this one.
async fn disable_two_factor(
    State(server): Shared,
    user: User,
    ClientIp(ip): ClientIp,
    Body(body): Body<DisableTwoFactor>,
) -> Result<StatusCode> {
    confirm(&server, &user, &body.password, Some(&body.code), ip).await?;
    user.change(&server, Change::SetTwoFactor { account_id: user.0, secret: None }).await
}

/// For somebody who lost their phone. Like a new password, so the same people may do it.
async fn reset_two_factor(
    State(server): Shared,
    user: User,
    Path(account_id): Path<AccountId>,
) -> Result<StatusCode> {
    if account_id == user.0 {
        return Err(Refusal {
            code: ErrorCode::InvalidRequest,
            message: "turn off your own with a code, at /me/two-factor".into(),
        });
    }
    user.change(&server, Change::SetTwoFactor { account_id, secret: None }).await
}

fn account_name(server: &Server, id: AccountId) -> Result<String> {
    server.hub.with_access(|a| a.accounts.get(&id).map(|a| a.name.clone())).ok_or(NOT_FOUND)
}

#[derive(Serialize)]
struct AccountInfo {
    id: AccountId,
    name: String,
    disabled: bool,
    groups: Vec<GroupId>,
    bot: bool,
    /// Of a profile's key; missing for accounts with a password and bots.
    fingerprint: Option<String>,
    /// When a profile was last there, in seconds since 1970.
    last_seen: Option<i64>,
    /// What its screens may use instead of what its groups or the server allow, in kbit/s.
    screen_kbps: Option<u32>,
    /// Logs in to the web interface with a code from an authenticator app as well.
    two_factor: bool,
}

async fn accounts(State(server): Shared, user: User) -> Result<Json<Vec<AccountInfo>>> {
    let needed = [Permission::ManageAccounts, Permission::ManagePermissions];
    let seen = server.store()?.last_seen().await?;
    let info = |(id, a): (&AccountId, &Account)| AccountInfo {
        id: *id,
        name: a.name.clone(),
        disabled: a.disabled,
        groups: a.groups.iter().copied().collect(),
        bot: a.bot,
        fingerprint: a.fingerprint(),
        last_seen: seen.get(id).copied(),
        screen_kbps: a.screen_kbps,
        two_factor: a.two_factor,
    };
    user.read(&server, &needed, |access| Json(access.accounts.iter().map(info).collect()))
}

#[derive(Deserialize)]
struct NewAccount {
    name: String,
    password: String,
    #[serde(default)]
    groups: Vec<GroupId>,
}

async fn create_account(
    State(server): Shared,
    user: User,
    Body(body): Body<NewAccount>,
) -> Result<Created> {
    // Checked again later; this keeps others from causing the work of hashing.
    user.read(&server, &[Permission::ManageAccounts], |_| ())?;
    let password_hash = password::hash(&body.password).await?;
    let change = Change::CreateAccount { name: body.name, password_hash, groups: body.groups };
    user.create(&server, change).await
}

#[derive(Deserialize)]
struct NewBot {
    name: String,
    #[serde(default)]
    groups: Vec<GroupId>,
}

/// Answers the key, which is not stored and cannot be shown again.
async fn create_bot(
    State(server): Shared,
    user: User,
    Body(body): Body<NewBot>,
) -> Result<Created> {
    let (key, key_hash) = new_bot_key()?;
    let change = Change::CreateBot { name: body.name, key_hash, groups: body.groups };
    let id = server.change(Actor::Account(user.0), change).await?;
    Ok((StatusCode::CREATED, Json(json!({ "id": id, "key": key }))))
}

/// The old key stops working at once.
async fn renew_bot_key(
    State(server): Shared,
    user: User,
    Path(account_id): Path<AccountId>,
) -> Result<Json<Value>> {
    let (key, key_hash) = new_bot_key()?;
    server.change(Actor::Account(user.0), Change::RenewBotKey { account_id, key_hash }).await?;
    Ok(Json(json!({ "key": key })))
}

#[derive(Deserialize)]
struct BotMessage {
    channel_id: Option<ChannelId>,
    session_id: Option<SessionId>,
    text: String,
}

/// The key of a bot that is let in, checked before anything it sends is read.
struct BotKey(String);

impl FromRequestParts<Arc<Server>> for BotKey {
    type Rejection = Response;

    async fn from_request_parts(
        parts: &mut Parts,
        server: &Arc<Server>,
    ) -> std::result::Result<Self, Response> {
        let ClientIp(ip) = ClientIp::from_request_parts(parts, server)
            .await
            .map_err(IntoResponse::into_response)?;
        let key = parts
            .headers
            .get(header::AUTHORIZATION)
            .and_then(|value| value.to_str().ok())
            .and_then(|value| value.strip_prefix("Bot "))
            .ok_or_else(|| {
                let message = "send the key as \"Authorization: Bot <key>\"".into();
                Refusal { code: ErrorCode::NotAuthenticated, message }.into_response()
            })?;
        server.check_bot(key, ip).map_err(IntoResponse::into_response)?;
        Ok(Self(key.to_owned()))
    }
}

/// For scripts: a bot writes without being connected. Authorized by its key, not by a login.
async fn bot_message(
    State(server): Shared,
    ClientIp(ip): ClientIp,
    BotKey(key): BotKey,
    Body(body): Body<BotMessage>,
) -> Result<StatusCode> {
    server.bot_message(&key, ip, body.channel_id, body.session_id, &body.text)?;
    Ok(StatusCode::NO_CONTENT)
}

/// Exactly one of them. Two would be two changes, of which only one might work.
#[derive(Deserialize)]
#[serde(rename_all = "snake_case")]
enum EditAccount {
    Password(String),
    Disabled(bool),
}

async fn edit_account(
    State(server): Shared,
    user: User,
    Path(account_id): Path<AccountId>,
    Body(body): Body<EditAccount>,
) -> Result<StatusCode> {
    user.read(&server, &[Permission::ManageAccounts], |_| ())?;
    let change = match body {
        // A stolen token must not be enough to take over the account, see change_own_password.
        EditAccount::Password(_) if account_id == user.0 => {
            return Err(Refusal {
                code: ErrorCode::InvalidRequest,
                message: "change your own password with the old one, at /me/password".into(),
            });
        }
        EditAccount::Password(password) => {
            let password_hash = password::hash(&password).await?;
            Change::SetPassword { account_id, password_hash }
        }
        EditAccount::Disabled(disabled) => Change::SetDisabled { account_id, disabled },
    };
    user.change(&server, change).await
}

#[derive(Deserialize)]
struct HandOver {
    profile_id: AccountId,
}

/// The account gets the key of the profile `profile_id`, which disappears.
async fn hand_over(
    State(server): Shared,
    user: User,
    Path(account_id): Path<AccountId>,
    Body(body): Body<HandOver>,
) -> Result<StatusCode> {
    user.change(&server, Change::HandOver { account_id, profile_id: body.profile_id }).await
}

async fn delete_account(
    State(server): Shared,
    user: User,
    Path(account_id): Path<AccountId>,
) -> Result<StatusCode> {
    user.change(&server, Change::DeleteAccount { account_id }).await
}

async fn add_to_group(
    State(server): Shared,
    user: User,
    Path((account_id, group_id)): Path<(AccountId, GroupId)>,
) -> Result<StatusCode> {
    user.change(&server, Change::SetMembership { account_id, group_id, member: true }).await
}

async fn remove_from_group(
    State(server): Shared,
    user: User,
    Path((account_id, group_id)): Path<(AccountId, GroupId)>,
) -> Result<StatusCode> {
    user.change(&server, Change::SetMembership { account_id, group_id, member: false }).await
}

#[derive(Deserialize)]
struct ScreenLimit {
    /// Missing or null removes the limit, and the one of the groups or the server applies.
    #[serde(default)]
    screen_kbps: Option<u32>,
}

async fn set_account_screen_limit(
    State(server): Shared,
    user: User,
    Path(account_id): Path<AccountId>,
    Body(ScreenLimit { screen_kbps }): Body<ScreenLimit>,
) -> Result<StatusCode> {
    let subject = Subject::Account(account_id);
    set_screen_limit(&server, user, subject, screen_kbps).await
}

async fn set_group_screen_limit(
    State(server): Shared,
    user: User,
    Path(group_id): Path<GroupId>,
    Body(ScreenLimit { screen_kbps }): Body<ScreenLimit>,
) -> Result<StatusCode> {
    set_screen_limit(&server, user, Subject::Group(group_id), screen_kbps).await
}

async fn set_screen_limit(
    server: &Server,
    user: User,
    subject: Subject,
    screen_kbps: Option<u32>,
) -> Result<StatusCode> {
    if server.hub.max_screen_kbps() == 0 {
        let message = "screens were turned off when the server started";
        return Err(Refusal { code: ErrorCode::InvalidRequest, message: message.into() });
    }
    user.change(server, Change::SetScreenLimit { subject, screen_kbps }).await
}

#[derive(Deserialize)]
struct Name {
    name: String,
}

async fn groups(State(server): Shared, user: User) -> Result<Json<Value>> {
    let needed = [Permission::ManageAccounts, Permission::ManagePermissions];
    user.read(&server, &needed, |access| {
        let info = |(id, name): (&GroupId, &String)| {
            json!({
                "id": id,
                "name": name,
                "screen_kbps": access.group_screen_kbps.get(id),
                "icon": access.group_icons.get(id),
            })
        };
        Json(access.groups.iter().map(info).collect())
    })
}

async fn create_group(
    State(server): Shared,
    user: User,
    Body(Name { name }): Body<Name>,
) -> Result<Created> {
    user.create(&server, Change::CreateGroup { name }).await
}

async fn rename_group(
    State(server): Shared,
    user: User,
    Path(group_id): Path<GroupId>,
    Body(Name { name }): Body<Name>,
) -> Result<StatusCode> {
    user.change(&server, Change::RenameGroup { group_id, name }).await
}

async fn delete_group(
    State(server): Shared,
    user: User,
    Path(group_id): Path<GroupId>,
) -> Result<StatusCode> {
    user.change(&server, Change::DeleteGroup { group_id }).await
}

/// Everyone connected sees the channels, so every account may list them.
async fn channels(State(server): Shared, user: User) -> Json<Value> {
    Json(server.hub.with_access(|access| {
        let info = |(id, c): (&ChannelId, &StoredChannel)| {
            json!({
                "id": id,
                "name": c.name,
                "inherit": c.inherit,
                "restricted": c.restricted,
                "password": c.password_hash.is_some(),
                "afk": c.afk,
                "parent_id": c.parent,
                "icon": c.icon,
                "manageable": access.can(Some(user.0), Permission::ManageChannels, Some(*id)),
            })
        };
        access.channels.iter().map(info).collect()
    }))
}

#[derive(Deserialize)]
struct NewChannel {
    name: String,
    #[serde(default)]
    parent_id: Option<ChannelId>,
}

async fn create_channel(
    State(server): Shared,
    user: User,
    Body(NewChannel { name, parent_id }): Body<NewChannel>,
) -> Result<Created> {
    user.create(&server, Change::CreateChannel { name, parent_id }).await
}

/// Exactly one of them, as for accounts.
#[derive(Deserialize)]
#[serde(rename_all = "snake_case")]
enum EditChannel {
    Name(String),
    Inherit(bool),
    Afk(bool),
    /// Null for the top level.
    ParentId(Option<ChannelId>),
}

async fn edit_channel(
    State(server): Shared,
    user: User,
    Path(channel_id): Path<ChannelId>,
    Body(body): Body<EditChannel>,
) -> Result<StatusCode> {
    let change = match body {
        EditChannel::Name(name) => Change::RenameChannel { channel_id, name },
        EditChannel::Inherit(inherit) => Change::SetInherit { channel_id, inherit },
        EditChannel::Afk(afk) => Change::SetAfk { channel_id, afk },
        EditChannel::ParentId(parent_id) => Change::SetParent { channel_id, parent_id },
    };
    user.change(&server, change).await
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct NewAccess {
    access: ChannelAccess,
    /// Those that get into a restricted channel, all others lose it.
    #[serde(default)]
    groups: BTreeSet<GroupId>,
    /// Lets others into a restricted channel. Empty for none, missing to keep it.
    password: Option<String>,
}

/// All at once, so that the channel is not open in between.
async fn set_channel_access(
    State(server): Shared,
    user: User,
    Path(channel_id): Path<ChannelId>,
    Body(NewAccess { access, groups, password }): Body<NewAccess>,
) -> Result<StatusCode> {
    // Hashing takes a while, which is not for everybody to ask for.
    user.read(&server, &[Permission::ManagePermissions], |_| ())?;
    let password = match password.as_deref() {
        None | Some("") => password,
        Some(new) => Some(password::hash_shared(new).await?),
    };
    user.change(&server, Change::SetAccess { channel_id, access, groups, password }).await
}

async fn delete_channel(
    State(server): Shared,
    user: User,
    Path(channel_id): Path<ChannelId>,
) -> Result<StatusCode> {
    user.change(&server, Change::DeleteChannel { channel_id }).await
}

#[derive(Deserialize)]
struct NewIcon {
    /// Base64.
    png: String,
}

impl NewIcon {
    fn decode(self) -> Result<Vec<u8>> {
        use base64::Engine;
        base64::engine::general_purpose::STANDARD.decode(self.png).map_err(|_| Refusal {
            code: ErrorCode::InvalidRequest,
            message: "the icon is not Base64".into(),
        })
    }
}

async fn set_icon(
    State(server): Shared,
    user: User,
    Path(channel_id): Path<ChannelId>,
    Body(icon): Body<NewIcon>,
) -> Result<StatusCode> {
    user.change(&server, Change::SetIcon { channel_id, png: Some(icon.decode()?) }).await
}

async fn remove_icon(
    State(server): Shared,
    user: User,
    Path(channel_id): Path<ChannelId>,
) -> Result<StatusCode> {
    user.change(&server, Change::SetIcon { channel_id, png: None }).await
}

async fn set_group_icon(
    State(server): Shared,
    user: User,
    Path(group_id): Path<GroupId>,
    Body(icon): Body<NewIcon>,
) -> Result<StatusCode> {
    user.change(&server, Change::SetGroupIcon { group_id, png: Some(icon.decode()?) }).await
}

async fn remove_group_icon(
    State(server): Shared,
    user: User,
    Path(group_id): Path<GroupId>,
) -> Result<StatusCode> {
    user.change(&server, Change::SetGroupIcon { group_id, png: None }).await
}

/// Without a login, so that the page can show it as an ordinary picture: only who was told its
/// hash can ask for it. What is behind a hash never changes.
async fn icon(State(server): Shared, Path(hash): Path<String>) -> Result<Response> {
    let headers = [
        (header::CONTENT_TYPE, "image/png"),
        (header::CACHE_CONTROL, "private, max-age=31536000, immutable"),
        (header::X_CONTENT_TYPE_OPTIONS, "nosniff"),
    ];
    Ok((headers, server.icon_png(&hash).await?).into_response())
}

/// Only for those who can use what they find, and unless it is turned off.
fn icon_search<'a>(server: &'a Server, user: &User) -> Result<&'a IconSearch> {
    let may = |access: &Access| {
        let can = |channel| access.can(Some(user.0), Permission::ManageChannels, channel);
        access.can(Some(user.0), Permission::ManagePermissions, None)
            || can(None)
            || access.channels.keys().any(|id| can(Some(*id)))
    };
    if !server.hub.with_access(may) {
        return Err(DENIED);
    }
    let off =
        refuse(ErrorCode::Unavailable, "the search for pictures is turned off on this server");
    server.icon_search.as_ref().ok_or(off)
}

#[derive(Deserialize)]
struct IconQuery {
    q: String,
}

async fn search_icons(
    State(server): Shared,
    user: User,
    Query(IconQuery { q }): Query<IconQuery>,
) -> Result<Json<Findings>> {
    Ok(Json(icon_search(&server, &user)?.search(user.0, &q).await?))
}

#[derive(Deserialize)]
struct PictureQuery {
    url: String,
}

async fn found_picture(
    State(server): Shared,
    user: User,
    Query(PictureQuery { url }): Query<PictureQuery>,
) -> Result<Response> {
    let (kind, bytes) = icon_search(&server, &user)?.picture(user.0, &url).await?;
    // It comes from elsewhere: nothing in it may run, should somebody open it as a page.
    let headers = [
        (header::CONTENT_TYPE, kind),
        (header::CONTENT_SECURITY_POLICY, "default-src 'none'; sandbox"),
        (header::X_CONTENT_TYPE_OPTIONS, "nosniff"),
    ];
    Ok((headers, bytes).into_response())
}

async fn rules(State(server): Shared, user: User) -> Result<Json<Value>> {
    user.read(&server, &[Permission::ManagePermissions], |access| Json(json!(access.rules)))
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct SetRule {
    subject: Subject,
    /// Server-wide if null. Has to be present like `allow`: forgetting either would
    /// change something else than intended.
    #[serde(deserialize_with = "Option::deserialize")]
    channel_id: Option<ChannelId>,
    permission: Permission,
    /// Null removes the rule.
    #[serde(deserialize_with = "Option::deserialize")]
    allow: Option<bool>,
}

async fn set_rule(
    State(server): Shared,
    user: User,
    Body(SetRule { subject, channel_id, permission, allow }): Body<SetRule>,
) -> Result<StatusCode> {
    user.change(&server, Change::SetRule { subject, channel_id, permission, allow }).await
}

async fn bans(State(server): Shared, user: User) -> Result<Json<Value>> {
    user.read(&server, &[Permission::Ban], |access| Json(json!(access.bans)))
}

#[derive(Deserialize)]
struct NewBan {
    account_id: AccountId,
    #[serde(default)]
    reason: String,
    minutes: Option<u32>,
}

/// For accounts that are not connected. Guests can only be banned while they are.
async fn ban(State(server): Shared, user: User, Body(body): Body<NewBan>) -> Result<Created> {
    let name = account_name(&server, body.account_id)?;
    let reason = clean_reason(&body.reason);
    user.create(&server, Change::ban(name, Some(body.account_id), None, reason, body.minutes)).await
}

async fn unban(State(server): Shared, user: User, Path(ban_id): Path<u32>) -> Result<StatusCode> {
    user.change(&server, Change::Unban { ban_id }).await
}

#[derive(Deserialize)]
struct AuditQuery {
    before: Option<i64>,
    limit: Option<u32>,
}

async fn audit(
    State(server): Shared,
    user: User,
    Query(AuditQuery { before, limit }): Query<AuditQuery>,
) -> Result<Json<Vec<AuditEntry>>> {
    user.read(&server, &[Permission::ViewAuditLog], |_| ())?;
    let limit = limit.unwrap_or(50).clamp(1, MAX_AUDIT_ENTRIES);
    Ok(Json(server.store()?.audit_log(before, limit).await?))
}

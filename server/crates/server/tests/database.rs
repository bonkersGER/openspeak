//! Accounts, permissions, moderation and the HTTP API, each against SQLite and, with the feature
//! `postgres`, PostgreSQL.
//!
//! SQLite always works. PostgreSQL needs the URL of a server in `OPENSPEAK_TEST_DATABASE_URL`,
//! with the right to create databases; `scripts/postgres.ps1` provides one. Every test uses a
//! database of its own.

mod common;

use std::net::SocketAddr;
use std::time::Duration;

use common::{
    Client, LOBBY, Signaling, TALK, assert_private, profile_key, say, start_server_config,
    start_server_with,
};
use openspeak_protocol::{ClientMessage, ErrorCode, PRIORITY_SPEECH, Permission, ServerMessage};
use openspeak_server::store::{Actor, Change, Store};
use openspeak_server::tls::Tls;
use openspeak_server::{password, two_factor};
use serde_json::{Value, json};
#[cfg(feature = "postgres")]
use sqlx::{Connection, PgConnection};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;

const PASSWORD: &str = "correct horse";

#[derive(Clone, Copy)]
enum Kind {
    Sqlite,
    Postgres,
}

/// Runs each test once for each database, in modules named after the test.
macro_rules! both {
    ($($test:ident),* $(,)?) => {$(
        mod $test {
            #[tokio::test]
            async fn sqlite() {
                super::$test(super::Kind::Sqlite).await;
            }

            #[cfg(feature = "postgres")]
            #[tokio::test]
            async fn postgres() {
                super::$test(super::Kind::Postgres).await;
            }
        }
    )*};
}

both!(
    names_of_accounts_are_protected,
    moderators_throw_out_guests_but_not_admins,
    moving_people_is_checked_and_recorded,
    whoever_gets_into_a_private_channel_moves_others_there,
    restricted_channels_are_for_some_groups,
    passwords_open_channels_until_they_change,
    whoever_knows_the_password_moves_others_there,
    passwords_of_channels_cannot_be_guessed,
    temporary_channels_have_passwords_of_their_own,
    changed_permissions_take_effect_at_once,
    nobody_can_raise_their_own_rights,
    subchannels_belong_to_the_channel_around_them,
    channels_survive_a_restart,
    channels_have_icons,
    the_search_for_icons_can_be_turned_off,
    changes_by_the_command_line_reach_a_running_server,
    a_new_certificate_key_reaches_a_running_server,
    one_channel_is_for_those_who_are_away,
    new_databases_get_the_afk_channel,
    bots_play_sound_to_their_channel,
    bots_log_in_with_keys,
    profiles_become_accounts,
    only_real_profiles_get_in,
    names_of_profiles_with_rights_are_protected,
    a_new_profile_takes_over_an_old_one,
    only_so_many_offers_are_kept,
    a_handed_over_profile_is_out_at_once,
    a_new_password_ends_connections_with_the_old_one,
    bans_do_not_go_away_with_the_account,
    nobody_loses_their_name_to_somebody_else,
    names_that_look_the_same_are_the_same,
    accounts_that_look_the_same_still_get_in,
    new_keys_are_no_way_to_more_rights,
    administrators_are_marked,
    groups_have_icons,
    the_web_interface_moderates_who_is_connected,
    how_many_may_connect_is_kept,
    the_limit_for_screens_is_kept_and_reaches_everyone,
    groups_and_profiles_have_screen_limits_of_their_own,
    the_server_gets_a_name_of_its_own,
    flooding_is_limited,
    the_server_password_is_changed_in_the_web_interface,
    joining_in_the_browser_can_be_turned_off,
    announcements_reach_everybody,
    a_backup_moves_to_the_other_database,
    broken_backups_change_nothing,
    backups_need_the_password_again,
    a_backup_may_take_its_time_to_arrive,
    older_backups_get_the_rules_of_new_permissions,
    refused_logins_leave_nothing_behind,
    whoever_says_which_server_they_see_has_to_go_on,
    being_muted_lasts_until_it_is_lifted,
    administrators_can_add_a_code_from_an_app,
    wrong_codes_lock_the_account_for_every_address,
    guessing_from_many_addresses_gets_slower_but_locks_nobody_out,
    logins_to_the_web_interface_are_in_the_audit_log,
    guessing_at_one_way_in_does_not_close_the_others,
);

struct Database {
    kind: Kind,
    /// The PostgreSQL server, or the folder of the SQLite file.
    server: String,
    name: String,
}

impl Database {
    async fn create(kind: Kind) -> Option<Self> {
        let mut random = [0; 8];
        getrandom::fill(&mut random).unwrap();
        let name = format!("openspeak_test_{:016x}", u64::from_ne_bytes(random));
        let server = match kind {
            Kind::Sqlite => {
                let folder = std::env::temp_dir().join(&name);
                std::fs::create_dir_all(&folder).unwrap();
                folder.to_string_lossy().replace('\\', "/")
            }
            #[cfg(not(feature = "postgres"))]
            Kind::Postgres => return None,
            #[cfg(feature = "postgres")]
            Kind::Postgres => {
                let Ok(server) = std::env::var("OPENSPEAK_TEST_DATABASE_URL") else {
                    eprintln!("skipped: OPENSPEAK_TEST_DATABASE_URL is not set");
                    return None;
                };
                server
            }
        };
        let this = Self { kind, server, name };
        if let Kind::Postgres = kind {
            this.run(format!("CREATE DATABASE {}", this.name)).await;
        }
        Some(this)
    }

    #[cfg(not(feature = "postgres"))]
    async fn run(&self, _: String) {
        unreachable!("no PostgreSQL in this build")
    }

    #[cfg(feature = "postgres")]
    async fn run(&self, sql: String) {
        let mut db = PgConnection::connect(&self.server).await.unwrap();
        sqlx::raw_sql(sqlx::AssertSqlSafe(sql)).execute(&mut db).await.unwrap();
    }

    async fn open(&self) -> Store {
        let channels = ["Lobby".to_owned(), "Talk".to_owned()];
        Store::open(&self.url(), &channels, None).await.unwrap()
    }

    fn url(&self) -> String {
        match self.kind {
            Kind::Sqlite => format!("sqlite://{}/test.db", self.server),
            Kind::Postgres => {
                let (base, _) = self.server.rsplit_once('/').unwrap();
                format!("{base}/{}", self.name)
            }
        }
    }

    async fn drop(self) {
        match self.kind {
            // Servers of the test may still have the file open; the folder is temporary anyway.
            Kind::Sqlite => drop(std::fs::remove_dir_all(&self.server)),
            Kind::Postgres => self.run(format!("DROP DATABASE {} WITH (FORCE)", self.name)).await,
        }
    }
}

/// Creates an account the way the command line does.
async fn account(store: &Store, name: &str, group: Option<&str>) -> u32 {
    let access = store.load().await.unwrap();
    let groups = access.groups.iter().filter(|(_, g)| Some(g.as_str()) == group);
    let change = Change::CreateAccount {
        name: name.into(),
        password_hash: password::hash(PASSWORD).await.unwrap(),
        groups: groups.map(|(id, _)| *id).collect(),
    };
    store.change(Actor::Console, &change).await.unwrap().0.unwrap()
}

async fn enter(server: SocketAddr, name: &str) -> Client {
    let mut ws = Signaling::open(server).await;
    let welcome = ws.account_login(name, PASSWORD).await;
    Client::start(ws, welcome).await
}

/// Somebody connected without voice. The server ends a voice connection that nobody looks after
/// for some seconds, as happens here while others log in, which takes long without optimization.
struct Quiet {
    id: openspeak_protocol::SessionId,
    ws: Signaling,
}

async fn enter_quietly(server: SocketAddr, name: &str) -> Quiet {
    let mut ws = Signaling::open(server).await;
    let welcome = ws.account_login(name, PASSWORD).await;
    let ServerMessage::Welcome { session_id: id, .. } = welcome else {
        panic!("not welcome: {welcome:?}");
    };
    Quiet { id, ws }
}

/// Just enough of HTTP to use the API.
struct Api {
    server: SocketAddr,
    token: String,
}

impl Api {
    async fn login(server: SocketAddr, name: &str) -> Self {
        let mut api = Self { server, token: String::new() };
        let body = json!({ "name": name, "password": PASSWORD });
        let (status, answer) = api.call("POST", "/login", body).await;
        assert_eq!(status, 200, "{answer}");
        api.token = answer["token"].as_str().unwrap().to_owned();
        api
    }

    async fn call(&self, method: &str, path: &str, body: Value) -> (u16, Value) {
        let body = if body.is_null() { String::new() } else { body.to_string() };
        let request = format!(
            "{method} /api/v1{path} HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\
             Authorization: Bearer {}\r\nContent-Type: application/json\r\n\
             Content-Length: {}\r\n\r\n{body}",
            self.token,
            body.len()
        );
        let mut tcp = TcpStream::connect(self.server).await.unwrap();
        tcp.write_all(request.as_bytes()).await.unwrap();
        let mut answer = String::new();
        tcp.read_to_string(&mut answer).await.unwrap();
        let (head, body) = answer.split_once("\r\n\r\n").unwrap();
        let status = head.split(' ').nth(1).unwrap().parse().unwrap();
        (status, serde_json::from_str(body).unwrap_or(Value::Null))
    }

    async fn get(&self, path: &str) -> Value {
        let (status, answer) = self.call("GET", path, Value::Null).await;
        assert_eq!(status, 200, "{path}: {answer}");
        answer
    }

    async fn ok(&self, method: &str, path: &str, body: Value) -> Value {
        let (status, answer) = self.call(method, path, body).await;
        assert!((200..300).contains(&status), "{method} {path}: {status} {answer}");
        answer
    }

    /// Returns the error code of a request that must fail.
    async fn err(&self, method: &str, path: &str, body: Value) -> String {
        let (status, answer) = self.call(method, path, body).await;
        assert!(status >= 400, "{method} {path} must not work: {status} {answer}");
        answer["error"]["code"].as_str().unwrap_or_default().to_owned()
    }

    async fn backup(&self) -> Value {
        self.ok("POST", "/backup", json!({ "password": PASSWORD })).await
    }

    async fn restore(&self, backup: Value) -> Value {
        self.ok("POST", "/restore", with_password_and(backup)).await
    }

    async fn rule(&self, subject: Value, channel: Option<u32>, permission: &str, allow: Value) {
        let body = json!({
            "subject": subject, "channel_id": channel, "permission": permission, "allow": allow,
        });
        self.ok("PUT", "/rules", body).await;
    }
}

fn with_password_and(backup: Value) -> Value {
    json!({ "password": PASSWORD, "backup": backup })
}

fn error_code(message: ServerMessage) -> ErrorCode {
    match message {
        ServerMessage::Error { code, .. } => code,
        other => panic!("expected an error, got {other:?}"),
    }
}

async fn names_of_accounts_are_protected(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    let id = account(&store, "Jörg", None).await;
    let server = start_server_with(Some("guests"), Some(store)).await;

    let mut guest = Signaling::open(server).await;
    let refused = error_code(guest.login("JÖRG", Some("guests")).await);
    assert_eq!(refused, ErrorCode::AccountRequired);
    // Without the server password, strangers do not learn which accounts exist.
    let mut stranger = Signaling::open(server).await;
    let refused = error_code(stranger.login("Jörg", None).await);
    assert_eq!(refused, ErrorCode::AuthenticationFailed);
    for (name, password) in [("Jörg", "wrong password"), ("Nobody", PASSWORD)] {
        let mut ws = Signaling::open(server).await;
        let refused = error_code(ws.account_login(name, password).await);
        assert_eq!(refused, ErrorCode::AuthenticationFailed);
    }

    let mut ws = Signaling::open(server).await;
    let ServerMessage::Welcome { users, .. } = ws.account_login("jörg", PASSWORD).await else {
        panic!("not let in");
    };
    assert_eq!((users[0].nickname.as_str(), users[0].account_id), ("Jörg", Some(id)));
    db.drop().await;
}

async fn moderators_throw_out_guests_but_not_admins(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let member = account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let mut admin = enter_quietly(server, "Admin").await;
    let mut moderator = enter_quietly(server, "Mod").await;
    let mut guest = Client::connect(server, "guest").await;

    let kick = |id| ClientMessage::Kick { session_id: id, reason: "too\nloud".into() };
    guest.ws.send(&kick(moderator.id)).await;
    assert_eq!(guest.ws.error().await, ErrorCode::PermissionDenied);
    moderator.ws.send(&kick(admin.id)).await;
    assert_eq!(moderator.ws.error().await, ErrorCode::PermissionDenied);

    moderator.ws.send(&kick(guest.id)).await;
    let kicked = |m| match m {
        ServerMessage::Error { code, message, .. } => Some((code, message)),
        _ => None,
    };
    assert_eq!(guest.ws.recv_until(kicked).await, (ErrorCode::Kicked, "tooloud".into()));
    assert_eq!(guest.ws.recv().await, None, "the connection must be closed");

    // A banned profile stays out, also under another name. Other profiles at
    // the same address are not affected.
    let mut guest = Client::connect(server, "guest").await;
    let ban = |id| ClientMessage::Ban { session_id: id, reason: String::new(), minutes: Some(5) };
    moderator.ws.send(&ban(guest.id)).await;
    assert_eq!(guest.ws.error().await, ErrorCode::Banned);
    let mut again = Signaling::open(server).await;
    let refused = again.profile_login("renamed", None, &profile_key("guest")).await;
    assert_eq!(error_code(refused), ErrorCode::Banned);
    Client::connect(server, "other").await;
    let mut member_client = enter_quietly(server, "Member").await;

    // Lifting the ban by the HTTP API works at once.
    let api = Api::login(server, "Mod").await;
    let bans = api.get("/bans").await;
    assert_eq!(bans[0]["name"], "guest");
    api.ok("DELETE", &format!("/bans/{}", bans[0]["id"]), Value::Null).await;
    Client::connect(server, "guest").await;

    // Banning an account ends its connection and its access to the HTTP API.
    let member_api = Api::login(server, "Member").await;
    admin.ws.send(&ban(member_client.id)).await;
    assert_eq!(member_client.ws.error().await, ErrorCode::Banned);
    assert_eq!(member_api.err("GET", "/me", Value::Null).await, "banned");
    let mut again = Signaling::open(server).await;
    assert_eq!(error_code(again.account_login("Member", PASSWORD).await), ErrorCode::Banned);

    let log = api.get("/audit").await;
    let find = |action: &str| log.as_array().unwrap().iter().find(|e| e["action"] == action);
    let banned = find("ban").unwrap();
    assert_eq!((&banned["actor"], &banned["target"]), (&json!("Admin"), &json!("Member")));
    assert_eq!(banned["details"]["account_id"], member);
    assert_eq!(find("kick").unwrap()["details"]["reason"], "tooloud");
    assert_eq!(find("unban").unwrap()["actor"], "Mod");
    db.drop().await;
}

async fn moving_people_is_checked_and_recorded(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let id = account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let me = json!({ "kind": "account", "id": id });
    api.rule(me, Some(TALK), "join", json!(false)).await;
    let mut admin = enter_quietly(server, "Admin").await;
    let mut moderator = enter_quietly(server, "Mod").await;
    let mut guest = Signaling::open(server).await;
    let (guest_id, _) = welcome_of(guest.login("guest", None).await);

    // Moderators cannot get themselves in where they may not join, nor move those above them.
    let to = |session_id, channel_id| ClientMessage::MoveUser { session_id, channel_id };
    for who in [moderator.id, admin.id] {
        moderator.ws.send(&to(who, TALK)).await;
        assert_eq!(moderator.ws.error().await, ErrorCode::PermissionDenied);
    }
    guest.send(&to(guest_id, TALK)).await;
    assert_eq!(guest.error().await, ErrorCode::PermissionDenied);

    // They can move others there, and admins can move everybody.
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        ServerMessage::Error { code, .. } => panic!("{code:?}"),
        _ => None,
    };
    moderator.ws.send(&to(guest_id, TALK)).await;
    assert_eq!(guest.recv_until(moved).await, (guest_id, TALK));
    admin.ws.send(&to(moderator.id, TALK)).await;
    assert_eq!(guest.recv_until(moved).await, (moderator.id, TALK));
    // Out of there on their own, and nothing happens to those who are there already.
    moderator.ws.send(&to(moderator.id, LOBBY)).await;
    assert_eq!(guest.recv_until(moved).await, (moderator.id, LOBBY));
    moderator.ws.send(&to(guest_id, TALK)).await;
    // Temporary channels are recorded by their name.
    let den = ClientMessage::temporary_channel("Den", None);
    admin.ws.send(&den).await;
    let created = |m| match m {
        ServerMessage::ChannelCreated { channel } => Some(channel.id),
        _ => None,
    };
    let den = guest.recv_until(created).await;
    assert_eq!(guest.recv_until(moved).await, (admin.id, den));
    admin.ws.send(&to(guest_id, den)).await;
    assert_eq!(guest.recv_until(moved).await, (guest_id, den));

    let log = api.get("/audit").await;
    let moves: Vec<_> = log.as_array().unwrap().iter().filter(|e| e["action"] == "move").collect();
    let told: Vec<_> = moves
        .iter()
        .map(|e| [&e["actor"], &e["target"], &e["details"]["from"], &e["details"]["to"]])
        .collect();
    assert_eq!(
        json!(told),
        json!([
            ["Admin", "guest", "Talk", "Den"],
            ["Admin", "Mod", "Lobby", "Talk"],
            ["Mod", "guest", "Lobby", "Talk"],
        ])
    );
    db.drop().await;
}

async fn whoever_gets_into_a_private_channel_moves_others_there(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let id = account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let mut admin = enter_quietly(server, "Admin").await;
    let mut moderator = enter_quietly(server, "Mod").await;
    let mut guest = Signaling::open(server).await;
    let (guest_id, _) = welcome_of(guest.login("guest", None).await);
    let to = |session_id, channel_id| ClientMessage::MoveUser { session_id, channel_id };
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        ServerMessage::Error { code, .. } => panic!("{code:?}"),
        _ => None,
    };

    // Moderators may move people on the whole server, but not into what is closed to them.
    api.ok("PATCH", &format!("/channels/{TALK}"), json!({ "inherit": false })).await;
    moderator.ws.send(&to(guest_id, TALK)).await;
    assert_eq!(moderator.ws.error().await, ErrorCode::PermissionDenied);

    // Allowed to join, they may. Clients are told so, and let them drag people there.
    let me = json!({ "kind": "account", "id": id });
    api.rule(me.clone(), Some(TALK), "join", json!(true)).await;
    let there = |m| match m {
        ServerMessage::Permissions { channels, .. } => {
            channels.into_iter().find(|c| c.channel_id == TALK).map(|c| c.permissions)
        }
        _ => None,
    };
    while moderator.ws.recv_until(there).await != [Permission::Join, Permission::MoveUsers] {}
    for channel in [TALK, LOBBY, TALK] {
        moderator.ws.send(&to(guest_id, channel)).await;
        assert_eq!(guest.recv_until(moved).await, (guest_id, channel));
    }
    api.rule(me, Some(TALK), "join", Value::Null).await;
    moderator.ws.send(&to(guest_id, LOBBY)).await;
    assert_eq!(moderator.ws.error().await, ErrorCode::PermissionDenied);

    // Administrators get in without any rule, even where nobody may.
    api.rule(json!({ "kind": "everyone" }), Some(TALK), "join", json!(false)).await;
    admin.ws.send(&ClientMessage::join(TALK)).await;
    assert_eq!(guest.recv_until(moved).await, (admin.id, TALK));
    admin.ws.send(&to(guest_id, LOBBY)).await;
    assert_eq!(guest.recv_until(moved).await, (guest_id, LOBBY));
    db.drop().await;
}

async fn restricted_channels_are_for_some_groups(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let id = account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let member_api = Api::login(server, "Member").await;
    let mut group_ids = vec![];
    for name in ["Clan", "Guild"] {
        group_ids.push(api.ok("POST", "/groups", json!({ "name": name })).await["id"].clone());
    }
    let (clan, guild) = (&group_ids[0], &group_ids[1]);
    api.ok("PUT", &format!("/accounts/{id}/groups/{clan}"), Value::Null).await;
    let mut member = enter_quietly(server, "Member").await;
    let mut guest = Signaling::open(server).await;
    let (guest_id, _) = welcome_of(guest.login("guest", None).await);
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        ServerMessage::Error { code, .. } => panic!("{code:?}"),
        _ => None,
    };
    let join = |channel_id| ClientMessage::join(channel_id);
    let path = format!("/channels/{TALK}/access");
    let only = |groups: &[&Value]| json!({ "access": "restricted", "groups": groups });

    // Whoever is not in the group has to leave, even with a rule for everybody from before.
    let everyone = json!({ "kind": "everyone" });
    api.rule(everyone, Some(TALK), "join", json!(true)).await;
    guest.send(&join(TALK)).await;
    assert_eq!(guest.recv_until(moved).await, (guest_id, TALK));
    api.ok("PUT", &path, only(&[clan])).await;
    assert_eq!(guest.recv_until(moved).await, (guest_id, LOBBY));
    guest.send(&join(TALK)).await;
    assert_eq!(guest.error().await, ErrorCode::PermissionDenied);
    member.ws.send(&join(TALK)).await;
    assert_eq!(guest.recv_until(moved).await, (member.id, TALK));
    // One rule is enough: everything else is as on the whole server.
    let rules = api.get("/rules").await;
    let rules: Vec<_> =
        rules.as_array().unwrap().iter().filter(|r| r["channel_id"] == TALK).collect();
    let subject = json!({ "kind": "group", "id": clan });
    let rule =
        json!({ "subject": subject, "channel_id": TALK, "permission": "join", "allow": true });
    assert_eq!(rules, [&rule]);
    let why = api.get(&format!("/accounts/{id}/permissions?channel_id={TALK}")).await;
    for (at, permission, channel) in [(0, "join", json!(TALK)), (1, "speak", Value::Null)] {
        assert_eq!(
            (&why[at]["permission"], &why[at]["allowed"]),
            (&json!(permission), &json!(true))
        );
        assert_eq!(why[at]["rule"]["channel_id"], channel);
    }
    let log = api.get("/audit?limit=1").await;
    assert_eq!(
        (&log[0]["action"], &log[0]["target"]),
        (&json!("set_access"), &json!("Talk: Clan"))
    );
    assert_eq!(log[0]["details"]["access"], "restricted");

    // The same counts for what is inside.
    let den = json!({ "name": "Den", "parent_id": TALK });
    let den = api.ok("POST", "/channels", den).await["id"].as_u64().unwrap();
    let den = u32::try_from(den).unwrap();
    guest.send(&join(den)).await;
    assert_eq!(guest.error().await, ErrorCode::PermissionDenied);
    member.ws.send(&join(den)).await;
    assert_eq!(guest.recv_until(moved).await, (member.id, den));

    // What makes no sense is refused, and changes nothing.
    for (who, path, body, wanted) in [
        (&api, format!("/channels/{LOBBY}/access"), only(&[clan]), "invalid_request"),
        (&api, "/channels/99/access".into(), only(&[clan]), "not_found"),
        (&api, path.clone(), only(&[clan, &json!(99)]), "not_found"),
        (&api, path.clone(), json!({ "access": "open", "groups": [clan] }), "invalid_request"),
        (&api, path.clone(), json!({ "access": "closed" }), "invalid_request"),
        (&member_api, path.clone(), json!({ "access": "open" }), "permission_denied"),
    ] {
        assert_eq!(who.err("PUT", &path, body.clone()).await, wanted, "{path} {body}");
    }

    // Another group takes the place of the first. A group that was denied is let in when chosen.
    api.rule(json!({ "kind": "group", "id": guild }), Some(TALK), "join", json!(false)).await;
    api.ok("PUT", &path, only(&[guild])).await;
    assert_eq!(guest.recv_until(moved).await, (member.id, LOBBY));
    api.ok("PUT", &format!("/accounts/{id}/groups/{guild}"), Value::Null).await;
    member.ws.send(&join(TALK)).await;
    assert_eq!(guest.recv_until(moved).await, (member.id, TALK));

    // It stays so after a restart and in backups, which older servers must not take.
    let backup = api.backup().await;
    assert_eq!(backup["openspeak_backup"], 2);
    api.ok("PUT", &path, json!({ "access": "open" })).await;
    guest.send(&join(TALK)).await;
    assert_eq!(guest.recv_until(moved).await, (guest_id, TALK));
    assert_eq!(api.backup().await["openspeak_backup"], 1);
    api.restore(backup).await;
    for server in [server, start_server_with(None, Some(db.open().await)).await] {
        let api = Api::login(server, "Admin").await;
        let talk = &api.get("/channels").await[1];
        assert_eq!((&talk["restricted"], &talk["inherit"]), (&json!(true), &json!(true)));
        let mut guest = Signaling::open(server).await;
        welcome_of(guest.login("guest", None).await);
        guest.send(&join(TALK)).await;
        assert_eq!(guest.error().await, ErrorCode::PermissionDenied);
    }

    // Private is something else, and public again is open to everybody.
    let api = Api::login(server, "Admin").await;
    for (method, path, body, restricted, inherit) in [
        ("PUT", path.clone(), json!({ "access": "private" }), false, false),
        ("PUT", path, only(&[]), true, true),
        ("PATCH", format!("/channels/{TALK}"), json!({ "inherit": true }), false, true),
    ] {
        api.ok(method, &path, body).await;
        let talk = &api.get("/channels").await[1];
        let now = (&talk["restricted"], &talk["inherit"]);
        assert_eq!(now, (&json!(restricted), &json!(inherit)), "{method} {path}");
    }
    db.drop().await;
}

fn with_password(channel_id: u32, password: &str) -> ClientMessage {
    ClientMessage::Join { channel_id, password: Some(password.into()) }
}

/// The next move, unless something is refused before.
fn next_move(message: ServerMessage) -> Option<(u32, u32)> {
    match message {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        ServerMessage::Error { code, message, .. } => panic!("{code:?}: {message}"),
        _ => None,
    }
}

/// Lets everybody change channels as often as the test needs it.
async fn without_channel_rate(api: &Api) {
    api.ok("PATCH", "/server", json!({ "channel_rate": { "count": 0, "seconds": 1 } })).await;
}

async fn passwords_open_channels_until_they_change(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let id = account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    without_channel_rate(&api).await;
    let clan = api.ok("POST", "/groups", json!({ "name": "Clan" })).await["id"].clone();
    api.ok("PUT", &format!("/accounts/{id}/groups/{clan}"), Value::Null).await;
    let den = json!({ "name": "Den", "parent_id": TALK });
    let den = api.ok("POST", "/channels", den).await["id"].as_u64().unwrap();
    let den = u32::try_from(den).unwrap();
    let afk = api.ok("POST", "/channels", json!({ "name": "Away" })).await["id"].clone();
    api.ok("PATCH", &format!("/channels/{afk}"), json!({ "afk": true })).await;
    let mut guest = Signaling::open(server).await;
    let (guest_id, _) = welcome_of(guest.login("guest", None).await);
    let path = format!("/channels/{TALK}/access");
    let access = |password: &str| json!({ "access": "restricted", "password": password });

    // A new password throws nobody out. Clients learn of it, also for what is inside.
    guest.send(&ClientMessage::join(TALK)).await;
    assert_eq!(guest.recv_until(next_move).await, (guest_id, TALK));
    api.ok("PUT", &path, access("sesame")).await;
    for wanted in [TALK, den] {
        let locked = |m| match m {
            ServerMessage::ChannelChanged { channel } => Some((channel.id, channel.password)),
            _ => None,
        };
        assert_eq!(guest.recv_until(locked).await, (wanted, true));
    }
    guest.send(&ClientMessage::join(LOBBY)).await;
    assert_eq!(guest.recv_until(next_move).await, (guest_id, LOBBY));

    // Coming back needs it, and once is enough. It also opens what is inside.
    for wrong in [ClientMessage::join(TALK), with_password(TALK, ""), with_password(TALK, "Sesame")]
    {
        guest.send(&wrong).await;
        assert_eq!(guest.error().await, ErrorCode::ChannelPassword, "{wrong:?}");
    }
    guest.send(&with_password(den, "sesame")).await;
    let may_join = |m| match m {
        ServerMessage::Permissions { channels, .. } => {
            Some(channels.iter().all(|c| c.permissions.contains(&Permission::Join)))
        }
        ServerMessage::UserMoved { .. } => panic!("told too late what is allowed"),
        _ => None,
    };
    while !guest.recv_until(may_join).await {}
    assert_eq!(guest.recv_until(next_move).await, (guest_id, den));
    for channel in [LOBBY, TALK] {
        guest.send(&ClientMessage::join(channel)).await;
        assert_eq!(guest.recv_until(next_move).await, (guest_id, channel));
    }
    // So whoever was away comes back by themselves, and may make a channel inside.
    let away = |away| ClientMessage::SetState { muted: false, deafened: false, away };
    guest.send(&away(true)).await;
    assert_eq!(json!(guest.recv_until(next_move).await.1), afk);
    guest.send(&away(false)).await;
    assert_eq!(guest.recv_until(next_move).await, (guest_id, TALK));
    let tent = ClientMessage::temporary_channel("Tent", Some(TALK));
    guest.send(&tent).await;
    let created = |m| match m {
        ServerMessage::ChannelCreated { channel } => Some((channel.id, channel.password)),
        _ => None,
    };
    let (tent, locked) = guest.recv_until(created).await;
    assert!(locked);
    assert_eq!(guest.recv_until(next_move).await, (guest_id, tent));

    // Others still need it, and members of a chosen group never do. The password is kept when only
    // the groups change.
    api.ok("PUT", &path, json!({ "access": "restricted", "groups": [clan] })).await;
    let mut member = enter_quietly(server, "Member").await;
    member.ws.send(&ClientMessage::join(TALK)).await;
    assert_eq!(guest.recv_until(next_move).await, (member.id, TALK));
    let mut other = Signaling::open(server).await;
    let (other_id, _) = welcome_of(other.login("other", None).await);
    other.send(&ClientMessage::join(tent)).await;
    assert_eq!(other.error().await, ErrorCode::ChannelPassword);
    other.send(&with_password(tent, "sesame")).await;
    assert_eq!(other.recv_until(next_move).await, (other_id, tent));
    assert_eq!(guest.recv_until(next_move).await, (other_id, tent));

    // It never leaves the server, except in a backup.
    let talk = &api.get("/channels").await[1];
    assert_eq!((&talk["password"], &talk["restricted"]), (&json!(true), &json!(true)));
    for path in ["/channels", "/audit", "/status", "/rules"] {
        let text = api.get(path).await.to_string();
        assert!(!text.contains("argon2") && !text.contains("sesame"), "{path}: {text}");
    }
    let log = api.get("/audit?limit=2").await;
    assert_eq!(log[0]["details"].get("password"), None, "it stayed the same");
    assert_eq!(log[1]["details"]["password"], true);

    // Another password keeps those in who are there, but not for the next time.
    api.ok("PUT", &path, access("open up")).await;
    assert!(
        guest
            .recv_until(|m| match m {
                ServerMessage::Permissions { channels, .. } => {
                    Some(channels.iter().any(|c| !c.permissions.contains(&Permission::Join)))
                }
                ServerMessage::UserMoved { .. } => panic!("somebody had to go"),
                _ => None,
            })
            .await
    );
    guest.send(&ClientMessage::join(LOBBY)).await;
    let own = |m| next_move(m).filter(|(id, _)| *id == guest_id);
    assert_eq!(guest.recv_until(own).await, (guest_id, LOBBY));
    for old in [ClientMessage::join(TALK), with_password(TALK, "sesame")] {
        guest.send(&old).await;
        assert_eq!(guest.error().await, ErrorCode::ChannelPassword);
    }

    // Denied is denied, and the password does not help.
    let me = json!({ "kind": "everyone" });
    api.rule(me.clone(), Some(TALK), "join", json!(false)).await;
    guest.send(&with_password(TALK, "open up")).await;
    assert_eq!(guest.error().await, ErrorCode::PermissionDenied);
    api.rule(me, Some(TALK), "join", Value::Null).await;

    // Backups keep it, for this server and the next one.
    let backup = api.backup().await;
    assert_eq!(backup["openspeak_backup"], 2);
    api.ok("PUT", &path, json!({ "access": "open" })).await;
    assert_eq!(api.get("/channels").await[1]["password"], false);
    api.restore(backup).await;
    for server in [server, start_server_with(None, Some(db.open().await)).await] {
        let mut guest = Signaling::open(server).await;
        let (guest_id, _) = welcome_of(guest.login("guest", None).await);
        guest.send(&ClientMessage::join(TALK)).await;
        assert_eq!(guest.error().await, ErrorCode::ChannelPassword);
        guest.send(&with_password(TALK, "open up")).await;
        assert_eq!(guest.recv_until(next_move).await, (guest_id, TALK));
    }

    // Without it, only the groups are left, and whoever came in with it is out.
    let api = Api::login(server, "Admin").await;
    let mut guest = Signaling::open(server).await;
    let (guest_id, _) = welcome_of(guest.login("guest", None).await);
    guest.send(&with_password(TALK, "open up")).await;
    assert_eq!(guest.recv_until(next_move).await, (guest_id, TALK));
    api.ok("PUT", &path, access("")).await;
    assert_eq!(guest.recv_until(next_move).await, (guest_id, LOBBY));
    guest.send(&with_password(TALK, "open up")).await;
    assert_eq!(guest.error().await, ErrorCode::PermissionDenied);

    // Nonsense is refused.
    let member = Api::login(server, "Member").await;
    for (who, body, wanted) in [
        (&api, access("abc"), "invalid_request"),
        (&api, access(" sesame"), "invalid_request"),
        (&api, json!({ "access": "open", "password": "sesame" }), "invalid_request"),
        (&api, json!({ "access": "private", "password": "sesame" }), "invalid_request"),
        (&member, access("sesame"), "permission_denied"),
    ] {
        assert_eq!(who.err("PUT", &path, body.clone()).await, wanted, "{body}");
    }
    db.drop().await;
}

async fn whoever_knows_the_password_moves_others_there(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    without_channel_rate(&api).await;
    let mut moderator = enter_quietly(server, "Mod").await;
    let mut guest = Signaling::open(server).await;
    let (guest_id, _) = welcome_of(guest.login("guest", None).await);
    let to = |session_id, channel_id| ClientMessage::MoveUser { session_id, channel_id };
    let path = format!("/channels/{TALK}/access");
    api.ok("PUT", &path, json!({ "access": "restricted", "password": "sesame" })).await;

    // Not before they have entered it.
    moderator.ws.send(&to(guest_id, TALK)).await;
    assert_eq!(moderator.ws.error().await, ErrorCode::PermissionDenied);
    moderator.ws.send(&with_password(TALK, "sesame")).await;
    assert_eq!(guest.recv_until(next_move).await, (moderator.id, TALK));
    // In and out, and who is moved needs neither the password nor a right.
    for channel in [TALK, LOBBY, TALK] {
        moderator.ws.send(&to(guest_id, channel)).await;
        assert_eq!(guest.recv_until(next_move).await, (guest_id, channel));
    }
    let log = api.get("/audit?limit=1").await;
    assert_eq!(
        [&log[0]["actor"], &log[0]["action"], &log[0]["details"]["to"]],
        [&json!("Mod"), &json!("move"), &json!("Talk")]
    );
    // Their own way back needs it, although they were there.
    guest.send(&ClientMessage::join(LOBBY)).await;
    assert_eq!(guest.recv_until(next_move).await, (guest_id, LOBBY));
    guest.send(&ClientMessage::join(TALK)).await;
    assert_eq!(guest.error().await, ErrorCode::ChannelPassword);

    // Another connection of the same person has not entered it, nor has the web interface.
    let web = Api::login(server, "Mod").await;
    let body = json!({ "channel_id": TALK });
    let path_of_guest = format!("/sessions/{guest_id}/move");
    let (status, answer) = web.call("POST", &path_of_guest, body.clone()).await;
    assert_eq!((status, &answer["error"]["code"]), (403, &json!("permission_denied")));
    assert!(answer["error"]["message"].as_str().unwrap().contains("password"), "{answer}");
    api.ok("POST", &path_of_guest, body).await;
    assert_eq!(guest.recv_until(next_move).await, (guest_id, TALK));

    // A new password ends it.
    api.ok("PUT", &path, json!({ "access": "restricted", "password": "open up" })).await;
    moderator.ws.send(&to(guest_id, LOBBY)).await;
    assert_eq!(moderator.ws.error().await, ErrorCode::PermissionDenied);
    db.drop().await;
}

async fn temporary_channels_have_passwords_of_their_own(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let boss_account = account(&store, "Boss", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    without_channel_rate(&api).await;
    let path = format!("/channels/{TALK}/access");
    api.ok("PUT", &path, json!({ "access": "restricted", "password": "sesame" })).await;
    let mut host = Signaling::open(server).await;
    let (host_id, _) = welcome_of(host.login("host", None).await);
    let mut guest = Signaling::open(server).await;
    let (guest_id, _) = welcome_of(guest.login("guest", None).await);
    let mut moderator = enter_quietly(server, "Mod").await;
    let mut boss = enter_quietly(server, "Boss").await;
    let tent = ClientMessage::CreateChannel {
        name: "Tent".into(),
        temporary: true,
        parent_id: Some(TALK),
        password: Some("canvas".into()),
    };
    let own = |id| move |m| next_move(m).filter(|(who, _)| *who == id);

    // It takes being allowed to where the channel is, whatever its own password.
    host.send(&tent).await;
    assert_eq!(host.error().await, ErrorCode::PermissionDenied);
    host.send(&with_password(TALK, "sesame")).await;
    host.send(&tent).await;
    let created = |m| match m {
        ServerMessage::ChannelCreated { channel } => Some((channel.id, channel.password)),
        _ => None,
    };
    let (tent, locked) = host.recv_until(created).await;
    assert!(locked);
    assert_eq!(host.recv_until(own(host_id)).await.1, tent);
    // So others need both, the one from the outside first.
    for (password, wanted) in [("canvas", false), ("sesame", true)] {
        guest.send(&with_password(tent, password)).await;
        let outside = |m| match m {
            // Without an entry, what is allowed on the whole server is allowed there.
            ServerMessage::Permissions { channels, .. } => {
                let there = channels.iter().find(|c| c.channel_id == TALK);
                Some(Ok(there.is_none_or(|c| c.permissions.contains(&Permission::Join))))
            }
            ServerMessage::Error { code, .. } => Some(Err(code)),
            _ => None,
        };
        let mut opened = false;
        let code = loop {
            match guest.recv_until(outside).await {
                Ok(now) => opened = now,
                Err(code) => break code,
            }
        };
        assert_eq!((code, opened), (ErrorCode::ChannelPassword, wanted), "{password}");
    }
    guest.send(&with_password(tent, "canvas")).await;
    assert_eq!(guest.recv_until(own(guest_id)).await.1, tent);

    // Whoever may move people needs it as well, and the web interface does not know of it.
    let to = |session_id, channel_id| ClientMessage::MoveUser { session_id, channel_id };
    moderator.ws.send(&with_password(TALK, "sesame")).await;
    assert_eq!(moderator.ws.recv_until(own(moderator.id)).await.1, TALK);
    moderator.ws.send(&to(guest_id, TALK)).await;
    assert_eq!(moderator.ws.error().await, ErrorCode::PermissionDenied);
    moderator.ws.send(&with_password(tent, "canvas")).await;
    assert_eq!(moderator.ws.recv_until(own(moderator.id)).await.1, tent);
    for channel in [TALK, tent] {
        moderator.ws.send(&to(guest_id, channel)).await;
        assert_eq!(guest.recv_until(own(guest_id)).await.1, channel);
    }
    let web = Api::login(server, "Mod").await;
    let (move_guest, there) =
        (format!("/sessions/{guest_id}/move"), json!({ "channel_id": LOBBY }));
    let (status, answer) = web.call("POST", &move_guest, there.clone()).await;
    assert_eq!(status, 403);
    assert!(answer["error"]["message"].as_str().unwrap().contains("password"), "{answer}");

    // Administrators get in and move people without it.
    boss.ws.send(&ClientMessage::join(tent)).await;
    assert_eq!(boss.ws.recv_until(own(boss.id)).await.1, tent);
    api.ok("POST", &move_guest, there).await;
    assert_eq!(guest.recv_until(own(guest_id)).await.1, LOBBY);
    let status = api.get("/status").await.to_string();
    assert!(!status.contains("argon2") && !status.contains("canvas"), "{status}");
    // Until they are none any more. The others stay, and those who know the password still do.
    let admins = api.get("/groups").await;
    let admins = admins.as_array().unwrap().iter().find(|g| g["name"] == "Admin").unwrap();
    let path = format!("/accounts/{boss_account}/groups/{}", admins["id"]);
    api.ok("DELETE", &path, Value::Null).await;
    assert_eq!(boss.ws.recv_until(own(boss.id)).await.1, LOBBY);
    boss.ws.send(&with_password(tent, "canvas")).await;
    assert_eq!(boss.ws.error().await, ErrorCode::ChannelPassword, "that of Talk is missing");
    guest.send(&ClientMessage::join(tent)).await;
    assert_eq!(guest.recv_until(own(guest_id)).await.1, tent);

    // Who is kept out of the channel around it does not get in at all.
    let me = json!({ "kind": "everyone" });
    api.rule(me, Some(TALK), "join", json!(false)).await;
    assert_eq!(guest.recv_until(own(guest_id)).await.1, LOBBY);
    guest.send(&with_password(tent, "canvas")).await;
    assert!(matches!(guest.error().await, ErrorCode::PermissionDenied | ErrorCode::UnknownChannel));
    db.drop().await;
}

async fn passwords_of_channels_cannot_be_guessed(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    without_channel_rate(&api).await;
    let path = format!("/channels/{TALK}/access");
    api.ok("PUT", &path, json!({ "access": "restricted", "password": "sesame" })).await;
    let mut guest = Signaling::open(server).await;
    welcome_of(guest.login("guest", None).await);

    // Asking without one costs nothing, and the right one in between forgives nothing.
    for _ in 0..12 {
        guest.send(&ClientMessage::join(TALK)).await;
        assert_eq!(guest.error().await, ErrorCode::ChannelPassword);
    }
    let mut knows = Signaling::open(server).await;
    let (knows_id, _) = welcome_of(knows.login("knows", None).await);
    for n in 0..10 {
        guest.send(&with_password(TALK, "a guess")).await;
        assert_eq!(guest.error().await, ErrorCode::ChannelPassword);
        if n == 5 {
            knows.send(&with_password(TALK, "sesame")).await;
            assert_eq!(knows.recv_until(next_move).await, (knows_id, TALK));
        }
    }
    guest.send(&with_password(TALK, "sesame")).await;
    assert_eq!(guest.error().await, ErrorCode::TooManyAttempts);

    // Whoever is in already is not concerned, and neither is logging in.
    for channel in [LOBBY, TALK] {
        knows.send(&ClientMessage::join(channel)).await;
        assert_eq!(knows.recv_until(next_move).await, (knows_id, channel));
    }
    Api::login(server, "Admin").await;
    enter_quietly(server, "Admin").await;
    db.drop().await;
}

async fn changed_permissions_take_effect_at_once(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let id = account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let mut member = enter(server, "Member").await;
    let mut guest = Client::connect(server, "guest").await;

    let talk = format!("/channels/{TALK}");
    api.ok("PATCH", &talk, json!({ "inherit": false })).await;
    member.ws.send(&ClientMessage::join(TALK)).await;
    assert_eq!(member.ws.error().await, ErrorCode::PermissionDenied);

    let me = json!({ "kind": "account", "id": id });
    api.rule(me.clone(), Some(TALK), "join", json!(true)).await;
    let allowed = |m| match m {
        ServerMessage::Permissions { channels, .. } if !channels.is_empty() => {
            Some(channels[0].permissions.clone())
        }
        _ => None,
    };
    assert_eq!(member.ws.recv_until(allowed).await, [Permission::Join]);
    member.join(TALK).await;
    guest.ws.send(&ClientMessage::join(TALK)).await;
    assert_eq!(guest.ws.error().await, ErrorCode::PermissionDenied);

    // The HTTP API tells which rule decides.
    let why = api.get(&format!("/accounts/{id}/permissions?channel_id={TALK}")).await;
    assert_eq!(why[0]["permission"], "join");
    assert_eq!(why[0]["rule"]["subject"], me);
    assert_eq!(why[1], json!({ "permission": "speak", "allowed": false, "rule": null }));
    let status = api.get("/status").await;
    let nicknames: Vec<_> = status["users"].as_array().unwrap().iter().collect();
    assert_eq!(
        (&nicknames[0]["nickname"], &nicknames[0]["channel_id"]),
        (&json!("Member"), &json!(TALK))
    );

    // Taking the permission away also takes the member out.
    api.rule(me.clone(), Some(TALK), "join", Value::Null).await;
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        _ => None,
    };
    assert_eq!(member.ws.recv_until(moved).await, (member.id, LOBBY));

    // Forbidding to speak silences the member in the middle of a conversation.
    assert_eq!(say(&mut member, b"one", [&mut guest]).await[0].len(), 1);
    api.rule(me.clone(), None, "speak", json!(false)).await;
    member.run_for(Duration::from_millis(50)).await;
    assert_eq!(say(&mut member, b"two", [&mut guest]).await, [vec![]]);
    api.rule(me.clone(), None, "speak", Value::Null).await;
    member.run_for(Duration::from_millis(50)).await;
    assert_eq!(say(&mut member, b"three", [&mut guest]).await[0].len(), 1);

    // Taking away the permission to share ends it.
    member.ws.send(&ClientMessage::SetSharing { sharing: true }).await;
    let sharing = |m| match m {
        ServerMessage::UserSharing { sharing, .. } => Some(sharing),
        _ => None,
    };
    assert!(guest.ws.recv_until(sharing).await);
    api.rule(me.clone(), Some(LOBBY), "share_screen", json!(false)).await;
    assert!(!guest.ws.recv_until(sharing).await);
    member.ws.send(&ClientMessage::SetSharing { sharing: true }).await;
    assert_eq!(member.ws.error().await, ErrorCode::PermissionDenied);

    // The same for whispering. A private channel needs its own rule, a person does not.
    assert_eq!(member.set_whisper(1, &[], &[TALK]).await, Some(ErrorCode::PermissionDenied));
    assert_eq!(member.set_whisper(1, &[guest.id], &[]).await, None);
    member.whisper = Some(1);
    assert_eq!(say(&mut member, b"one", [&mut guest]).await[0].len(), 1);
    for (rule, heard) in [(json!(false), 0), (Value::Null, 1)] {
        api.rule(me.clone(), None, "whisper", rule).await;
        member.run_for(Duration::from_millis(50)).await;
        assert_eq!(say(&mut member, b"two", [&mut guest]).await[0].len(), heard);
    }

    // Speaking with priority needs a permission of its own. Without it, it is heard as usual.
    member.whisper = Some(PRIORITY_SPEECH);
    assert_eq!(say(&mut member, b"hear me", [&mut guest]).await[0].len(), 1);
    assert_eq!(guest.priorities, 0);
    api.rule(me.clone(), None, "priority_speaker", json!(true)).await;
    member.run_for(Duration::from_millis(50)).await;
    assert_eq!(say(&mut member, b"hear me", [&mut guest]).await[0].len(), 1);
    assert_eq!(guest.priorities, 1);
    // The mark is no whisper id.
    let refused = member.set_whisper(PRIORITY_SPEECH, &[guest.id], &[]).await;
    assert_eq!(refused, Some(ErrorCode::InvalidRequest));
    db.drop().await;
}

async fn nobody_can_raise_their_own_rights(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    let admin_id = account(&store, "Admin", Some("Admin")).await;
    let helper_id = account(&store, "Helper", None).await;
    account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let admin = Api::login(server, "Admin").await;
    let helper = json!({ "kind": "account", "id": helper_id });
    admin.rule(helper, None, "manage_accounts", json!(true)).await;
    let helper = Api::login(server, "Helper").await;
    let member = Api::login(server, "Member").await;
    let anonymous = Api { server, token: String::new() };

    // Whoever has no rights gets nothing.
    for path in ["/accounts", "/groups", "/rules", "/bans", "/audit"] {
        assert_eq!(member.err("GET", path, Value::Null).await, "permission_denied", "{path}");
        assert_eq!(anonymous.err("GET", path, Value::Null).await, "not_authenticated", "{path}");
    }

    // Managing accounts is not a way to become an administrator.
    let groups = helper.get("/groups").await;
    let admins = groups.as_array().unwrap().iter().find(|g| g["name"] == "Admin").unwrap();
    let admins = &admins["id"];
    let join_admins = format!("/accounts/{helper_id}/groups/{admins}");
    let admin_account = format!("/accounts/{admin_id}");
    let new = json!({ "name": "Friend", "password": PASSWORD, "groups": [admins] });
    let rule = json!({
        "subject": { "kind": "everyone" }, "channel_id": null,
        "permission": "manage_permissions", "allow": true,
    });
    for (method, path, body) in [
        ("PUT", join_admins.as_str(), Value::Null),
        ("PATCH", &admin_account, json!({ "password": "taken over" })),
        ("PATCH", &admin_account, json!({ "disabled": true })),
        ("DELETE", &admin_account, Value::Null),
        ("POST", "/accounts", new),
        ("PUT", "/rules", rule),
    ] {
        assert_eq!(helper.err(method, path, body).await, "permission_denied", "{method} {path}");
    }
    let friend = json!({ "name": "Friend", "password": PASSWORD });
    let friend = helper.ok("POST", "/accounts", friend.clone()).await["id"].clone();
    let again = json!({ "name": "FRIEND", "password": PASSWORD });
    assert_eq!(helper.err("POST", "/accounts", again).await, "name_taken");
    helper.ok("PATCH", &format!("/accounts/{friend}"), json!({ "password": "new password" })).await;
    // Whoever is disabled has to log in again once enabled.
    helper.ok("PATCH", &format!("/accounts/{friend}"), json!({ "password": PASSWORD })).await;
    let theirs = Api::login(server, "Friend").await;
    theirs.ok("GET", "/me", Value::Null).await;
    for disabled in [true, false] {
        helper.ok("PATCH", &format!("/accounts/{friend}"), json!({ "disabled": disabled })).await;
    }
    assert_eq!(theirs.err("GET", "/me", Value::Null).await, "not_authenticated");
    Api::login(server, "Friend").await.ok("GET", "/me", Value::Null).await;
    // Their own only with the old one, so that a stolen token is not enough.
    let own = format!("/accounts/{helper_id}");
    let code = helper.err("PATCH", &own, json!({ "password": "taken over" })).await;
    assert_eq!(code, "invalid_request");

    // The last administrator cannot lock everybody out.
    let leave = format!("/accounts/{admin_id}/groups/{admins}");
    assert_eq!(admin.err("DELETE", &leave, Value::Null).await, "invalid_request");
    assert_eq!(admin.err("DELETE", &admin_account, Value::Null).await, "invalid_request");

    // Incomplete requests are refused, not guessed.
    let everyone = json!({ "kind": "everyone" });
    for body in [
        json!({ "subject": everyone, "channel_id": null, "permission": "join" }),
        json!({ "subject": everyone, "permission": "join", "allow": false }),
        json!({ "subject": everyone, "channel_id": 1, "permission": "kick", "allow": true }),
        json!({ "subject": everyone, "channel_id": null, "permission": "fly", "allow": true }),
    ] {
        assert_eq!(admin.err("PUT", "/rules", body).await, "invalid_request");
    }

    // A new password ends existing logins, and needs the old one.
    let wrong = json!({ "old_password": "wrong", "password": "another password" });
    assert_eq!(member.err("PUT", "/me/password", wrong).await, "authentication_failed");
    let right = json!({ "old_password": PASSWORD, "password": "another password" });
    member.ok("PUT", "/me/password", right).await;
    assert_eq!(member.err("GET", "/me", Value::Null).await, "not_authenticated");

    let log = admin.get("/audit?limit=200").await.to_string();
    for action in ["create_account", "set_password", "set_rule"] {
        assert!(log.contains(action), "{action} is missing: {log}");
    }
    assert!(!log.contains("argon2") && !log.contains("another password"), "{log}");
    db.drop().await;
}

#[cfg(feature = "postgres")]
#[tokio::test]
async fn permissions_added_later_start_out_like_speaking() {
    // About the migrations of PostgreSQL. SQLite started with all of them in one.
    let Some(db) = Database::create(Kind::Postgres).await else { return };
    // The state before text messages existed.
    let mut old = sqlx::migrate!("migrations/postgres");
    old.migrations = old.migrations[..1].to_vec().into();
    let pool = sqlx::PgPool::connect(&db.url()).await.unwrap();
    old.run(&pool).await.unwrap();
    sqlx::raw_sql(
        "INSERT INTO channel (name, inherit) VALUES ('Lobby', true), ('Private', false);
         INSERT INTO account (name, name_key, password_hash) VALUES ('Muted', 'muted', ''),
             ('Member', 'member', '');
         INSERT INTO permission_rule (account_id, channel_id, permission, allow)
         VALUES (1, NULL, 'speak', false), (2, 2, 'speak', true)",
    )
    .execute(&pool)
    .await
    .unwrap();
    pool.close().await;

    let access = db.open().await.load().await.unwrap();
    for (account, channel, allowed) in [
        (None, None, true),
        (None, Some(2), false),
        (Some(1), None, false),
        (Some(2), None, true),
        (Some(2), Some(2), true),
    ] {
        for permission in [Permission::Write, Permission::Whisper, Permission::ShareScreen] {
            let may = access.can(account, permission, channel);
            assert_eq!(may, allowed, "{account:?} in {channel:?}: {permission:?}");
        }
    }
    db.drop().await;
}

async fn subchannels_belong_to_the_channel_around_them(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let id = account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let member_api = Api::login(server, "Member").await;
    let mut member = enter(server, "Member").await;
    let mut guest = Client::connect(server, "guest").await;

    let create = async |name: &str, parent: u32| {
        let body = json!({ "name": name, "parent_id": parent });
        u32::try_from(api.ok("POST", "/channels", body).await["id"].as_u64().unwrap()).unwrap()
    };
    let patch = async |channel: u32, body: Value| {
        api.ok("PATCH", &format!("/channels/{channel}"), body).await;
    };
    let games = create("Games", TALK).await;
    let chess = create("Chess", games).await;
    let created = |m| match m {
        ServerMessage::ChannelCreated { channel } if channel.id == chess => channel.parent_id,
        _ => None,
    };
    assert_eq!(guest.ws.recv_until(created).await, games);

    // Talk becomes private, and so does everything in it. One rule opens all of it.
    let me = json!({ "kind": "account", "id": id });
    patch(TALK, json!({ "inherit": false })).await;
    for permission in ["join", "speak"] {
        api.rule(me.clone(), Some(TALK), permission, json!(true)).await;
    }
    guest.ws.send(&ClientMessage::join(chess)).await;
    assert_eq!(guest.ws.error().await, ErrorCode::PermissionDenied);
    member.join(chess).await;
    let why = api.get(&format!("/accounts/{id}/permissions?channel_id={chess}")).await;
    assert_eq!((&why[0]["allowed"], &why[0]["rule"]["channel_id"]), (&json!(true), &json!(TALK)));

    // The same goes for temporary channels in it, for those who can get in.
    let den = |parent_id| ClientMessage::temporary_channel("Den", parent_id);
    guest.ws.send(&den(Some(chess))).await;
    assert_eq!(guest.ws.error().await, ErrorCode::PermissionDenied);
    member.ws.send(&den(Some(chess))).await;
    let den_id = guest
        .ws
        .recv_until(|m| match m {
            ServerMessage::ChannelCreated { channel } if channel.temporary => {
                assert_eq!(channel.parent_id, Some(chess));
                Some(channel.id)
            }
            _ => None,
        })
        .await;
    guest.ws.send(&ClientMessage::join(den_id)).await;
    assert_eq!(guest.ws.error().await, ErrorCode::PermissionDenied);
    guest.ws.send(&den(Some(den_id))).await;
    assert_eq!(guest.ws.error().await, ErrorCode::InvalidRequest);

    // Forbidding something further up counts for whoever is inside.
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        _ => None,
    };
    while member.ws.recv_until(moved).await != (member.id, den_id) {}
    api.rule(me.clone(), Some(TALK), "join", json!(false)).await;
    assert_eq!(member.ws.recv_until(moved).await, (member.id, LOBBY));
    api.rule(me.clone(), Some(TALK), "join", json!(true)).await;

    // Outside of Talk, its restrictions are gone.
    patch(games, json!({ "parent_id": null })).await;
    guest.join(chess).await;
    for (channel, parent, wanted) in [
        (games, json!(games), "invalid_request"),
        (games, json!(chess), "invalid_request"),
        (games, json!(99), "not_found"),
        (LOBBY, json!(games), "invalid_request"),
    ] {
        let path = format!("/channels/{channel}");
        let code = api.err("PATCH", &path, json!({ "parent_id": parent })).await;
        assert_eq!(code, wanted, "{channel} into {parent}");
    }
    let mut deepest = chess;
    for level in 3..=5 {
        deepest = create(&format!("Level {level}"), deepest).await;
    }
    let too_deep = json!({ "name": "Level 6", "parent_id": deepest });
    assert_eq!(api.err("POST", "/channels", too_deep).await, "invalid_request");
    let too_deep = json!({ "parent_id": TALK });
    let code = api.err("PATCH", &format!("/channels/{games}"), too_deep).await;
    assert_eq!(code, "invalid_request", "what is inside counts, too");

    // Managing a channel includes what is in it, except for private channels.
    let path = format!("/channels/{games}");
    assert_eq!(member_api.err("DELETE", &path, Value::Null).await, "permission_denied");
    api.rule(me, Some(games), "manage_channels", json!(true)).await;
    let body = json!({ "name": "By member", "parent_id": chess });
    member_api.ok("POST", "/channels", body.clone()).await;
    let body = json!({ "name": "By member", "parent_id": TALK });
    assert_eq!(member_api.err("POST", "/channels", body).await, "permission_denied");
    let body = json!({ "parent_id": null });
    let code = member_api.err("PATCH", &format!("/channels/{chess}"), body).await;
    assert_eq!(code, "permission_denied", "moving changes who can get in");
    patch(chess, json!({ "inherit": false })).await;
    assert_eq!(member_api.err("DELETE", &path, Value::Null).await, "permission_denied");
    patch(chess, json!({ "inherit": true })).await;

    // Deleting takes everything inside with it, and moves people out first.
    guest.join(LOBBY).await;
    guest.join(chess).await;
    member_api.ok("DELETE", &path, Value::Null).await;
    assert_eq!(guest.ws.recv_until(moved).await, (guest.id, LOBBY));
    let left = api.get("/channels").await;
    let names: Vec<_> = left.as_array().unwrap().iter().map(|c| &c["name"]).collect();
    assert_eq!(names, ["Lobby", "Talk"]);
    let log = api.get("/audit?limit=1").await;
    let target = "Games, Chess, Level 3, Level 4, Level 5, By member";
    assert_eq!(log[0]["target"], target);
    db.drop().await;
}

async fn channels_survive_a_restart(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let mut moderator = enter(server, "Mod").await;
    let mut guest = Client::connect(server, "guest").await;

    let create = ClientMessage::CreateChannel {
        name: "Games".into(),
        temporary: false,
        parent_id: None,
        password: None,
    };
    moderator.ws.send(&create).await;
    let created = |m| match m {
        ServerMessage::ChannelCreated { channel } => Some(channel),
        _ => None,
    };
    let games = guest.ws.recv_until(created).await;
    assert_eq!((games.name.as_str(), games.temporary), ("Games", false));
    let api = Api::login(server, "Mod").await;
    api.ok("PATCH", &format!("/channels/{}", games.id), json!({ "name": "Play" })).await;
    let changed = |m| match m {
        ServerMessage::ChannelChanged { channel } => Some(channel.name),
        _ => None,
    };
    assert_eq!(guest.ws.recv_until(changed).await, "Play");

    // Users are moved before their channel disappears.
    guest.join(TALK).await;
    moderator.ws.send(&ClientMessage::DeleteChannel { channel_id: TALK }).await;
    let mut seen = vec![];
    while !matches!(seen.last(), Some(ServerMessage::ChannelRemoved { channel_id: TALK })) {
        seen.push(guest.ws.recv().await.unwrap());
    }
    let moved = ServerMessage::UserMoved { session_id: guest.id, channel_id: LOBBY };
    assert!(seen.contains(&moved), "{seen:?}");
    moderator.ws.send(&ClientMessage::DeleteChannel { channel_id: LOBBY }).await;
    assert_eq!(moderator.ws.error().await, ErrorCode::InvalidRequest);

    // A second server on the same database stands for a restarted one.
    let restarted = start_server_with(None, Some(db.open().await)).await;
    let mut ws = Signaling::open(restarted).await;
    let ServerMessage::Welcome { channels, .. } = ws.login("a", None).await else {
        panic!("not let in");
    };
    let names: Vec<_> = channels.iter().map(|c| c.name.as_str()).collect();
    assert_eq!(names, ["Lobby", "Play"]);
    db.drop().await;
}

/// As much of a PNG file of 64 x 64 pixels as the server looks at, in Base64.
fn icon(content: u8) -> String {
    use base64::Engine;
    let part = |kind: &[u8; 4], content: &[u8]| {
        let length = u32::try_from(content.len()).unwrap().to_be_bytes();
        [&length[..], kind, content, &[0; 4]].concat()
    };
    let header = [0, 0, 0, 64, 0, 0, 0, 64, 8, 6, 0, 0, 0];
    let start = b"\x89PNG\r\n\x1a\n".to_vec();
    let parts = [part(b"IHDR", &header), part(b"IDAT", &[content]), part(b"IEND", &[])].concat();
    base64::engine::general_purpose::STANDARD.encode([start, parts].concat())
}

async fn channels_have_icons(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Nobody", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let nobody = Api::login(server, "Nobody").await;
    let mut guest = Signaling::open(server).await;
    guest.login("guest", None).await;

    let path = format!("/channels/{TALK}/icon");
    let (red, blue) = (json!({ "png": icon(1) }), json!({ "png": icon(2) }));
    assert_eq!(nobody.err("PUT", &path, red.clone()).await, "permission_denied");
    assert_eq!(nobody.err("DELETE", &path, Value::Null).await, "permission_denied");
    for q in ["/icon-search?q=sword", "/icon-search/picture?url=https://thumb.wikimedia.org/a.png"]
    {
        assert_eq!(nobody.err("GET", q, Value::Null).await, "permission_denied");
    }
    let elsewhere = "/icon-search/picture?url=http://127.0.0.1/";
    assert_eq!(api.err("GET", elsewhere, Value::Null).await, "invalid_request");
    for bad in ["?", "", "PHN2Zy8+"] {
        assert_eq!(api.err("PUT", &path, json!({ "png": bad })).await, "invalid_request");
    }
    assert_eq!(api.err("PUT", "/channels/99/icon", red.clone()).await, "not_found");

    // Everybody learns its name and can then ask for it, but gets it only once.
    let changed = |m| match m {
        ServerMessage::ChannelChanged { channel } => Some(channel.icon),
        _ => None,
    };
    api.ok("PUT", &path, red.clone()).await;
    let first = guest.recv_until(changed).await.unwrap();
    let ask = ClientMessage::GetChannelIcons {
        icons: vec!["unknown".into(), first.clone(), first.clone()],
    };
    guest.send(&ask).await;
    guest.send(&ask).await;
    guest.send(&ClientMessage::Ping { id: 7 }).await;
    let mut pictures = vec![];
    guest
        .recv_until(|m| match m {
            ServerMessage::ChannelIcon { icon, png } => {
                pictures.push((icon, png));
                None
            }
            ServerMessage::Pong { id: 7 } => Some(()),
            _ => None,
        })
        .await;
    assert_eq!(pictures, [(first.clone(), icon(1))]);

    // Two channels with the same picture, of which one gets another.
    api.ok("PUT", &format!("/channels/{LOBBY}/icon"), red).await;
    api.ok("PUT", &path, blue).await;
    let channels = api.get("/channels").await;
    let second = channels[1]["icon"].as_str().unwrap().to_owned();
    assert_eq!(channels[0]["icon"], json!(first));
    assert_ne!(second, first);

    // The backup takes them along, and the pictures in use are the only ones there.
    let backup = api.backup().await;
    assert_eq!(backup["channels"][0]["icon"], json!(icon(1)));
    assert_eq!(backup["channels"][1]["icon"], json!(icon(2)));
    api.ok("DELETE", &path, Value::Null).await;
    assert_eq!(api.get("/channels").await[1]["icon"], Value::Null);
    let mut damaged = backup.clone();
    damaged["channels"][0]["icon"] = json!("PHN2Zy8+");
    assert_eq!(api.err("POST", "/restore", with_password_and(damaged)).await, "invalid_request");
    let log = api.get("/audit?limit=1").await;
    assert_eq!(log[0]["action"], "set_icon");
    assert_eq!(log[0]["target"], "Talk");
    assert_eq!(log[0]["details"], json!({ "channel_id": TALK, "icon": false }));

    api.restore(backup).await;
    let again = db.open().await;
    assert!(again.icon(&first).await.unwrap().is_some());
    assert!(again.icon(&second).await.unwrap().is_some());
    let delete = Change::DeleteChannel { channel_id: TALK };
    again.change(Actor::Console, &delete).await.unwrap();
    assert!(again.icon(&second).await.unwrap().is_none(), "nobody uses it any more");
    assert!(again.icon(&first).await.unwrap().is_some());
    db.drop().await;
}

async fn the_search_for_icons_can_be_turned_off(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Nobody", None).await;
    let on = start_server_with(None, Some(db.open().await)).await;
    assert_eq!(Api::login(on, "Admin").await.get("/server").await["icon_search"], true);

    let server = start_server_config(None, Some(store), |c| c.icon_search = false).await;
    let api = Api::login(server, "Admin").await;
    let nobody = Api::login(server, "Nobody").await;
    assert_eq!(api.get("/server").await["icon_search"], false);
    for q in ["/icon-search?q=sword", "/icon-search/picture?url=https://thumb.wikimedia.org/a.png"]
    {
        assert_eq!(api.err("GET", q, Value::Null).await, "unavailable");
        assert_eq!(nobody.err("GET", q, Value::Null).await, "permission_denied");
    }
    // Icons from files are not affected.
    api.ok("PUT", &format!("/channels/{TALK}/icon"), json!({ "png": icon(1) })).await;
    db.drop().await;
}

async fn changes_by_the_command_line_reach_a_running_server(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let server = start_server_with(None, Some(db.open().await)).await;
    let mut guest = Signaling::open(server).await;
    guest.login("guest", None).await;

    let other_process = db.open().await;
    let change = Change::CreateChannel { name: "News".into(), parent_id: None };
    other_process.change(Actor::Console, &change).await.unwrap();
    let created = |m| match m {
        ServerMessage::ChannelCreated { channel } => Some(channel.name),
        _ => None,
    };
    assert_eq!(guest.recv_until(created).await, "News");

    // A password reset there also ends logins here.
    let account_id = account(&other_process, "Member", None).await;
    tokio::time::sleep(Duration::from_secs(1)).await;
    let api = Api::login(server, "Member").await;
    let password_hash = password::hash("new password").await.unwrap();
    let change = Change::SetPassword { account_id, password_hash };
    other_process.change(Actor::Console, &change).await.unwrap();
    let deadline = std::time::Instant::now() + Duration::from_secs(5);
    while api.call("GET", "/me", Value::Null).await.0 == 200 {
        assert!(std::time::Instant::now() < deadline, "the old login still works");
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    db.drop().await;
}

async fn a_new_certificate_key_reaches_a_running_server(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    let old = store.tls_identity().await.unwrap();
    let tls = Tls::new(&old, true).await.unwrap();
    let used = tls.clone();
    let server = start_server_config(None, Some(store), |config| config.tls = Some(tls)).await;
    let mut guest = Signaling::open(server).await;
    let server_id = guest.server_id.clone();
    let (_, users) = welcome_of(guest.login("guest", None).await);

    let other_process = db.open().await;
    let new = other_process.new_tls_identity().await.unwrap();
    assert_ne!(new.fingerprint(), old.fingerprint());
    // Kept from now on, not only until the next start.
    assert_eq!(other_process.tls_identity().await.unwrap().certificate, new.certificate);
    let deadline = std::time::Instant::now() + Duration::from_secs(5);
    while used.fingerprint() != Some(new.fingerprint()) {
        assert!(std::time::Instant::now() < deadline, "the server still has the old key");
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    // Profiles sign the key they see.
    assert!(used.shows(&new.fingerprint()));

    // Whoever is there stays, and everybody is the same person as before.
    guest.send(&ClientMessage::join(99)).await;
    assert_eq!(guest.error().await, ErrorCode::UnknownChannel);
    drop(guest);
    let mut again = Signaling::open(server).await;
    assert_eq!(again.server_id, server_id);
    let (_, back) = welcome_of(again.login("guest", None).await);
    assert_eq!(back[0].account_id, users[0].account_id);
    db.drop().await;
}

#[tokio::test]
async fn the_command_for_a_new_certificate_key_asks_first() {
    let db = Database::create(Kind::Sqlite).await.unwrap();
    let store = db.open().await;
    let old = store.tls_identity().await.unwrap().fingerprint();
    let run = |options: &[&str]| {
        let output = std::process::Command::new(env!("CARGO_BIN_EXE_openspeak-server"))
            .args(["new-certificate-key", "--database-url", &db.url()])
            .args(options)
            .env("OPENSPEAK_ADVERTISE_IP", "192.0.2.7")
            .output()
            .unwrap();
        let text = [output.stdout, output.stderr].concat();
        (output.status.success(), String::from_utf8(text).unwrap())
    };
    let (done, said) = run(&[]);
    assert!(!done && said.contains("nothing has changed yet"), "{said}");
    assert_eq!(store.tls_identity().await.unwrap().fingerprint(), old);

    let (done, said) = run(&["--yes"]);
    let new = store.tls_identity().await.unwrap().fingerprint();
    assert!(done, "{said}");
    assert_ne!(new, old);
    assert!(said.contains(&format!("openspeak://192.0.2.7:9870#{new}")), "{said}");
    db.drop().await;
}

async fn one_channel_is_for_those_who_are_away(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Mod", Some("Moderator")).await;
    account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let mut guest = Client::connect(server, "guest").await;
    let api = Api::login(server, "Mod").await;
    let afk = |channels: Value| -> Vec<u64> {
        let channels = channels.as_array().unwrap().iter();
        channels.filter(|c| c["afk"] == json!(true)).map(|c| c["id"].as_u64().unwrap()).collect()
    };
    assert_eq!(afk(api.get("/channels").await), [] as [u64; 0]);

    let mark = json!({ "afk": true });
    let code = Api::login(server, "Member").await.err("PATCH", "/channels/2", mark.clone()).await;
    assert_eq!(code, "permission_denied");
    assert_eq!(
        api.err("PATCH", &format!("/channels/{LOBBY}"), mark.clone()).await,
        "invalid_request"
    );
    api.ok("PATCH", &format!("/channels/{TALK}"), mark.clone()).await;
    let changed = |m| match m {
        ServerMessage::ChannelChanged { channel } => Some((channel.id, channel.afk)),
        _ => None,
    };
    assert_eq!(guest.ws.recv_until(changed).await, (TALK, true));
    assert_eq!(afk(api.get("/channels").await), [u64::from(TALK)]);

    // Guests who are away go there.
    guest.ws.send(&ClientMessage::SetState { muted: false, deafened: false, away: true }).await;
    let me = guest.id;
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } if session_id == me => Some(channel_id),
        _ => None,
    };
    assert_eq!(guest.ws.recv_until(moved).await, TALK);

    // Another one takes over.
    let games: u32 = {
        let created = api.ok("POST", "/channels", json!({ "name": "Games" })).await;
        created["id"].as_u64().unwrap().try_into().unwrap()
    };
    api.ok("PATCH", &format!("/channels/{games}"), mark).await;
    assert_eq!(afk(api.get("/channels").await), [u64::from(games)]);
    api.ok("PATCH", &format!("/channels/{games}"), json!({ "afk": false })).await;
    assert_eq!(afk(api.get("/channels").await), [] as [u64; 0]);
    db.drop().await;
}

async fn new_databases_get_the_afk_channel(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let channels = ["Lobby".to_owned(), "Talk".to_owned(), "AFK".to_owned()];
    let store = Store::open(&db.url(), &channels, Some("AFK")).await.unwrap();
    assert_eq!(store.load().await.unwrap().afk_channel(), Some(3));
    db.drop().await;
}

/// Like the HTTP API helper, but with a bot's key instead of a login.
async fn bot_message(server: SocketAddr, key: &str, body: Value) -> (u16, Value) {
    let body = body.to_string();
    let request = format!(
        "POST /api/v1/messages HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\
         Authorization: Bot {key}\r\nContent-Type: application/json\r\n\
         Content-Length: {}\r\n\r\n{body}",
        body.len()
    );
    let mut tcp = TcpStream::connect(server).await.unwrap();
    tcp.write_all(request.as_bytes()).await.unwrap();
    let mut answer = String::new();
    tcp.read_to_string(&mut answer).await.unwrap();
    let (head, body) = answer.split_once("\r\n\r\n").unwrap();
    let status = head.split(' ').nth(1).unwrap().parse().unwrap();
    (status, serde_json::from_str(body).unwrap_or(Value::Null))
}

async fn bots_play_sound_to_their_channel(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let created = api.ok("POST", "/bots", json!({ "name": "Radio" })).await;
    let (id, key) = (created["id"].as_u64().unwrap(), created["key"].as_str().unwrap().to_owned());
    let mut bot = Signaling::open(server).await;
    let ServerMessage::Welcome { session_id: bot_id, .. } = bot.bot_login(&key).await else {
        panic!("the key must work");
    };
    let mut listener = Client::connect(server, "listener").await;
    let mut elsewhere = Client::connect(server, "elsewhere").await;
    elsewhere.join(TALK).await;

    // 20 ms frames of CELT, told apart by their last byte. Sent at once, they are played at
    // their pace, which takes 200 ms.
    let frame = |n: u8| vec![0xf8, 0xff, n];
    for n in 0..10 {
        bot.send_sound(&frame(n)).await;
    }
    listener.run_for(Duration::from_millis(80)).await;
    assert!(listener.heard.len() < 10, "{} too early", listener.heard.len());
    listener.run_for(Duration::from_millis(400)).await;
    let heard = std::mem::take(&mut listener.heard);
    assert_eq!(heard, (0..10).map(|n| (bot_id, frame(n))).collect::<Vec<_>>());
    elsewhere.run_for(Duration::from_millis(10)).await;
    assert!(elsewhere.heard.is_empty(), "only the bot's channel hears it");

    // What is not Opus is dropped, and only bots send sound this way.
    bot.send_sound(&[]).await;
    bot.send_sound(&[0xfb, 0x00]).await;
    bot.send_sound(&frame(42)).await;
    listener.run_for(Duration::from_millis(200)).await;
    assert_eq!(std::mem::take(&mut listener.heard), [(bot_id, frame(42))]);
    elsewhere.ws.send_sound(&frame(1)).await;
    assert_eq!(elsewhere.ws.error().await, ErrorCode::BadMessage);

    // Nor does a flood keep others from being heard, or the bot afterwards.
    for _ in 0..20_000 {
        bot.send_sound(&[0; 2000]).await;
        bot.send_sound(&[]).await;
    }
    elsewhere.join(LOBBY).await;
    elsewhere.speak(b"still here");
    let from = elsewhere.id;
    elsewhere.run_for(Duration::from_millis(50)).await;
    listener.run_for(Duration::from_millis(500)).await;
    assert_eq!(std::mem::take(&mut listener.heard), [(from, b"still here".to_vec())]);
    elsewhere.join(TALK).await;

    // Not without the permission to speak.
    let bot_subject = json!({ "kind": "account", "id": id });
    api.rule(bot_subject, None, "speak", json!(false)).await;
    bot.send_sound(&frame(7)).await;
    listener.run_for(Duration::from_millis(200)).await;
    assert!(listener.heard.is_empty());
    db.drop().await;
}

async fn bots_log_in_with_keys(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let mut admin = enter(server, "Admin").await;

    // Only those who manage accounts create bots, and the key is shown once.
    let member_api = Api::login(server, "Member").await;
    assert_eq!(
        member_api.err("POST", "/bots", json!({ "name": "Nope" })).await,
        "permission_denied"
    );
    let created = api.ok("POST", "/bots", json!({ "name": "Helper" })).await;
    let (id, key) = (created["id"].as_u64().unwrap(), created["key"].as_str().unwrap().to_owned());
    assert!(key.starts_with("osbot_") && key.len() == 70, "{key}");
    let accounts = api.get("/accounts").await;
    let helper = accounts.as_array().unwrap().iter().find(|a| a["id"] == id).unwrap();
    assert_eq!(helper["bot"], true);

    // In with the key, marked as a bot, under its own name whatever the nickname says.
    let mut bot = Signaling::open(server).await;
    let ServerMessage::Welcome { session_id: bot_id, users, .. } = bot.bot_login(&key).await else {
        panic!("the key must work");
    };
    assert!(users.iter().any(|u| u.session_id == bot_id && u.bot && u.nickname == "Helper"));
    let joined = |m| match m {
        ServerMessage::UserJoined { user } => Some(user),
        _ => None,
    };
    let seen = admin.ws.recv_until(joined).await;
    assert!(seen.bot && seen.session_id == bot_id);

    // Never with a password, neither on the voice server nor in the HTTP API.
    let mut again = Signaling::open(server).await;
    let refused = again.account_login("Helper", PASSWORD).await;
    assert_eq!(error_code(refused), ErrorCode::AuthenticationFailed);
    let login = Api { server, token: String::new() };
    let (status, _) =
        login.call("POST", "/login", json!({ "name": "Helper", "password": "!" })).await;
    assert_eq!(status, 401);
    let set_password = json!({ "password": "a long password" });
    assert_eq!(api.err("PATCH", &format!("/accounts/{id}"), set_password).await, "invalid_request");

    // Never away, never sharing a screen, never sending files.
    bot.send(&ClientMessage::SetState { muted: true, deafened: false, away: true }).await;
    let state = |m| match m {
        ServerMessage::UserState { session_id, muted, away, .. } if session_id == bot_id => {
            Some((muted, away))
        }
        _ => None,
    };
    assert_eq!(admin.ws.recv_until(state).await, (true, false));
    bot.send(&ClientMessage::SetSharing { sharing: true }).await;
    assert_eq!(bot.error().await, ErrorCode::PermissionDenied);
    let offer = ClientMessage::OfferFile {
        channel_id: Some(LOBBY),
        session_id: None,
        name: "a".into(),
        size: 1,
        token: 1,
        folder: false,
    };
    bot.send(&offer).await;
    assert_eq!(bot.error().await, ErrorCode::PermissionDenied);

    // Writing like everybody else, and through the HTTP API from its session while connected.
    let text = |m| match m {
        ServerMessage::ChannelMessage { from, text, bot_name, .. } => Some((from, text, bot_name)),
        _ => None,
    };
    bot.send(&ClientMessage::SendChannelMessage { channel_id: LOBBY, text: "hello".into() }).await;
    assert_eq!(admin.ws.recv_until(text).await, (bot_id, "hello".into(), None));
    let (status, _) =
        bot_message(server, &key, json!({ "channel_id": LOBBY, "text": "built" })).await;
    assert_eq!(status, 204);
    assert_eq!(admin.ws.recv_until(text).await, (bot_id, "built".into(), None));
    let private = json!({ "session_id": admin.id, "text": "psst" });
    assert_eq!(bot_message(server, &key, private).await.0, 204);
    let private = |m| match m {
        ServerMessage::PrivateMessage { from, to, text, .. } => Some((from, to, text)),
        _ => None,
    };
    assert_eq!(admin.ws.recv_until(private).await, (bot_id, admin.id, "psst".into()));

    // Without being connected, the message comes from its name.
    drop(bot);
    let left = |m| {
        matches!(m, ServerMessage::UserLeft { session_id } if session_id == bot_id).then_some(())
    };
    admin.ws.recv_until(left).await;
    let (status, _) =
        bot_message(server, &key, json!({ "channel_id": TALK, "text": "away" })).await;
    assert_eq!(status, 204, "any channel the bot may write to");
    admin.join(TALK).await;
    assert_eq!(
        bot_message(server, &key, json!({ "channel_id": TALK, "text": "done" })).await.0,
        204
    );
    assert_eq!(admin.ws.recv_until(text).await, (0, "done".into(), Some("Helper".into())));
    assert_eq!(
        bot_message(server, "osbot_wrong", json!({ "channel_id": TALK, "text": "x" })).await.0,
        401
    );
    assert_eq!(bot_message(server, &key, json!({ "channel_id": 999, "text": "x" })).await.0, 400);
    let mut statuses = Vec::new();
    for _ in 0..12 {
        statuses
            .push(bot_message(server, &key, json!({ "channel_id": TALK, "text": "x" })).await.0);
    }
    assert!(statuses.contains(&429), "{statuses:?}");

    // A new key ends the old one, also for whoever is connected with it, and a disabled bot
    // stays out.
    let mut connected = Signaling::open(server).await;
    assert!(matches!(connected.bot_login(&key).await, ServerMessage::Welcome { .. }));
    let renewed = api.ok("POST", &format!("/bots/{id}/key"), Value::Null).await;
    let new_key = renewed["key"].as_str().unwrap();
    assert_eq!(connected.error().await, ErrorCode::AuthenticationFailed);
    let mut old = Signaling::open(server).await;
    assert_eq!(error_code(old.bot_login(&key).await), ErrorCode::AuthenticationFailed);
    let mut new = Signaling::open(server).await;
    assert!(matches!(new.bot_login(new_key).await, ServerMessage::Welcome { .. }));
    // Unlike people, bots do not replace each other: they connect again by themselves.
    let mut second = Signaling::open(server).await;
    assert_eq!(error_code(second.bot_login(new_key).await), ErrorCode::NicknameInUse);
    api.ok("PATCH", &format!("/accounts/{id}"), json!({ "disabled": true })).await;
    let mut disabled = Signaling::open(server).await;
    assert_eq!(error_code(disabled.bot_login(new_key).await), ErrorCode::Banned);
    assert_eq!(
        member_api.err("POST", &format!("/bots/{id}/key"), Value::Null).await,
        "permission_denied"
    );

    let log = api.get("/audit").await;
    let actions: Vec<_> = log.as_array().unwrap().iter().map(|e| e["action"].clone()).collect();
    assert!(actions.contains(&json!("create_bot")) && actions.contains(&json!("renew_bot_key")));
    assert!(!log.to_string().contains("key_hash"), "the key stays secret: {log}");
    db.drop().await;
}

#[tokio::test]
async fn the_first_start_creates_an_administrator() {
    let mut random = [0; 8];
    getrandom::fill(&mut random).unwrap();
    let folder =
        std::env::temp_dir().join(format!("openspeak_first_{:016x}", u64::from_ne_bytes(random)));
    std::fs::create_dir_all(&folder).unwrap();
    let port = std::net::TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port();
    let server = SocketAddr::from(([127, 0, 0, 1], port));

    let mut first = std::process::Command::new(env!("CARGO_BIN_EXE_openspeak-server"))
        .current_dir(&folder)
        .env_remove("OPENSPEAK_DATABASE_URL")
        .args(["--listen", &server.to_string(), "--media-port", "0", "--no-files"])
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::null())
        .spawn()
        .unwrap();
    let mut shown = String::new();
    {
        use std::io::BufRead;
        let mut stdout = std::io::BufReader::new(first.stdout.as_mut().unwrap());
        while !shown.contains("change it there") {
            assert_ne!(stdout.read_line(&mut shown).unwrap(), 0, "the server ended: {shown}");
        }
    }
    assert!(folder.join("openspeak.db").exists(), "the database is next to it");
    let password = shown
        .lines()
        .find_map(|line| line.trim().strip_prefix("Password: "))
        .expect("a password is shown")
        .to_owned();
    assert!(password.len() >= 20, "{password}");

    // Listening may take a moment after the password was shown.
    let mut api = Api { server, token: String::new() };
    let login = json!({ "name": "admin", "password": password });
    let mut answer = (0, Value::Null);
    for _ in 0..50 {
        if TcpStream::connect(server).await.is_ok() {
            answer = api.call("POST", "/login", login.clone()).await;
            break;
        }
        tokio::time::sleep(Duration::from_millis(100)).await;
    }
    assert_eq!(answer.0, 200, "{}", answer.1);
    api.token = answer.1["token"].as_str().unwrap().to_owned();
    let me = api.get("/me").await;
    assert!(me["permissions"].as_array().unwrap().contains(&json!("manage_permissions")), "{me}");
    first.kill().unwrap();
    first.wait().unwrap();

    // Once there is an account, nothing is created or shown any more. The log goes to the
    // console as well, after anything shown at the start.
    let mut second = std::process::Command::new(env!("CARGO_BIN_EXE_openspeak-server"))
        .current_dir(&folder)
        .env_remove("OPENSPEAK_DATABASE_URL")
        .args(["--listen", &server.to_string(), "--media-port", "0", "--no-files"])
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::null())
        .spawn()
        .unwrap();
    let mut printed = String::new();
    {
        use std::io::BufRead;
        let mut stdout = std::io::BufReader::new(second.stdout.as_mut().unwrap());
        while !printed.contains("listening") {
            assert_ne!(stdout.read_line(&mut printed).unwrap(), 0, "the server ended: {printed}");
        }
    }
    second.kill().unwrap();
    second.wait().unwrap();
    assert!(!printed.contains("First start"), "{printed}");
    drop(std::fs::remove_dir_all(&folder));
}

fn welcome_of(message: ServerMessage) -> (u32, Vec<openspeak_protocol::User>) {
    match message {
        ServerMessage::Welcome { session_id, users, .. } => (session_id, users),
        other => panic!("not let in: {other:?}"),
    }
}

async fn profiles_become_accounts(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    let server_id = store.server_id().to_owned();
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;

    let mut ws = Signaling::open(server).await;
    assert_eq!(ws.server_id, server_id);
    let (me, users) = welcome_of(ws.login("Anna", None).await);
    let anna = users.iter().find(|u| u.session_id == me).unwrap().clone();
    let account_id = anna.account_id.expect("profiles get an account");
    let fingerprint = anna.fingerprint.clone().expect("and a fingerprint");
    assert_eq!(fingerprint.len(), 19, "{fingerprint}");
    drop(ws);

    // The same profile under another name is still the same account.
    let mut ws = Signaling::open(server).await;
    let (me, users) = welcome_of(ws.profile_login("Anna B.", None, &profile_key("Anna")).await);
    let again = users.iter().find(|u| u.session_id == me).unwrap();
    assert_eq!(
        (again.account_id, again.fingerprint.as_ref()),
        (Some(account_id), Some(&fingerprint))
    );

    // The admin sees it with its fingerprint and can give it rights.
    let api = Api::login(server, "Admin").await;
    let accounts = api.get("/accounts").await;
    let listed = accounts.as_array().unwrap().iter().find(|a| a["id"] == account_id).unwrap();
    assert_eq!(listed["fingerprint"], fingerprint.as_str());
    assert!(!listed["last_seen"].is_null(), "{listed}");

    // The server keeps its id, so keys derived for it stay valid.
    drop(api);
    let store = db.open().await;
    assert_eq!(store.server_id(), server_id);
}

async fn only_real_profiles_get_in(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    let server = start_server_with(None, Some(store)).await;

    // Without a profile.
    let mut ws = Signaling::open(server).await;
    ws.send(&ClientMessage::Hello {
        nickname: "Nobody".into(),
        password: None,
        identity: None,
        account_password: None,
        bot_key: None,
        h264: false,
    })
    .await;
    assert_eq!(error_code(ws.recv().await.unwrap()), ErrorCode::ProfileRequired);

    // A signature made for another challenge or another server.
    let key = profile_key("Mallory");
    let mut first = Signaling::open(server).await;
    let old = first.identity(&key);
    let mut ws = Signaling::open(server).await;
    let replay = ClientMessage::Hello {
        nickname: "Mallory".into(),
        password: None,
        identity: Some(old),
        account_password: None,
        bot_key: None,
        h264: false,
    };
    ws.send(&replay).await;
    assert_eq!(error_code(ws.recv().await.unwrap()), ErrorCode::AuthenticationFailed);
    let mut ws = Signaling::open(server).await;
    ws.server_id = "another server".into();
    let refused = ws.profile_login("Mallory", None, &key).await;
    assert_eq!(error_code(refused), ErrorCode::AuthenticationFailed);
    first.login("Mallory", None).await;
}

async fn names_of_profiles_with_rights_are_protected(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;

    let mut ws = Signaling::open(server).await;
    let (me, users) = welcome_of(ws.login("Chef", None).await);
    let chef = users.iter().find(|u| u.session_id == me).unwrap().account_id.unwrap();
    // Without rights of its own, the name is free for others.
    drop(ws);
    let mut ws = Signaling::open(server).await;
    welcome_of(ws.profile_login("Chef", None, &profile_key("someone else")).await);
    drop(ws);

    let groups = api.get("/groups").await;
    let moderator = groups.as_array().unwrap().iter().find(|g| g["name"] == "Moderator").unwrap();
    api.ok("PUT", &format!("/accounts/{chef}/groups/{}", moderator["id"]), Value::Null).await;
    let mut ws = Signaling::open(server).await;
    let refused = ws.profile_login("chef", None, &profile_key("someone else")).await;
    assert_eq!(error_code(refused), ErrorCode::AccountRequired);
    let mut ws = Signaling::open(server).await;
    welcome_of(ws.login("Chef", None).await);
    // Nor can a profile take the name of a password account.
    let mut ws = Signaling::open(server).await;
    let refused = ws.profile_login("admin", None, &profile_key("someone else")).await;
    assert_eq!(error_code(refused), ErrorCode::AccountRequired);
}

async fn a_new_profile_takes_over_an_old_one(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;

    let id_of = |message| {
        let (me, users) = welcome_of(message);
        users.iter().find(|u| u.session_id == me).unwrap().account_id.unwrap()
    };
    let mut ws = Signaling::open(server).await;
    let old = id_of(ws.profile_login("Ben", None, &profile_key("old pc")).await);
    drop(ws);
    let mut ws = Signaling::open(server).await;
    let new = id_of(ws.profile_login("Ben", None, &profile_key("new pc")).await);
    drop(ws);
    assert_ne!(old, new);
    let groups = api.get("/groups").await;
    let moderator = groups.as_array().unwrap().iter().find(|g| g["name"] == "Moderator").unwrap();
    api.ok("PUT", &format!("/accounts/{old}/groups/{}", moderator["id"]), Value::Null).await;

    let path = format!("/accounts/{old}/hand-over");
    // Not to itself.
    api.err("POST", &path, json!({ "profile_id": old })).await;
    api.ok("POST", &path, json!({ "profile_id": new })).await;

    // The new key now opens the old account with its rights; the old key
    // is a stranger.
    let mut ws = Signaling::open(server).await;
    assert_eq!(id_of(ws.profile_login("Ben", None, &profile_key("new pc")).await), old);
    let accounts = api.get("/accounts").await;
    let ids: Vec<_> = accounts.as_array().unwrap().iter().map(|a| a["id"].clone()).collect();
    assert!(!ids.contains(&json!(new)), "the new profile's own account is gone");
    let mut ws = Signaling::open(server).await;
    let refused = ws.profile_login("Ben", None, &profile_key("old pc")).await;
    assert_eq!(error_code(refused), ErrorCode::AccountRequired);
}

async fn only_so_many_offers_are_kept(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    api.ok("PATCH", "/server", json!({ "message_rate": { "count": 0, "seconds": 1 } })).await;
    let mut anna = Signaling::open(server).await;
    welcome_of(anna.login("Anna", None).await);
    let mut ben = Signaling::open(server).await;
    let (ben_id, _) = welcome_of(ben.login("Ben", None).await);
    let mut first = None;
    let mut ended = vec![];
    for i in 0..70 {
        let offer = ClientMessage::OfferFile {
            channel_id: None,
            session_id: Some(ben_id),
            name: format!("{i}.txt"),
            size: 1,
            token: i,
            folder: false,
        };
        anna.send(&offer).await;
        let id = ben
            .recv_until(|m| match m {
                ServerMessage::FileOffered { offer_id, .. } => Some(offer_id),
                ServerMessage::FileCancelled { offer_id } => {
                    ended.push(offer_id);
                    None
                }
                _ => None,
            })
            .await;
        // One that was accepted stays for its transfer, and must not keep others from ending.
        if first.is_none() {
            ben.send(&ClientMessage::AcceptFile { offer_id: id }).await;
            ben.recv_until(|m| matches!(m, ServerMessage::FilePeer { .. }).then_some(())).await;
            first = Some(id);
        }
    }
    let first = first.unwrap();
    assert_eq!(ended, (first..first + 6).collect::<Vec<_>>());
    db.drop().await;
}

async fn a_handed_over_profile_is_out_at_once(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let mut stolen = Signaling::open(server).await;
    welcome_of(stolen.profile_login("Ben", None, &profile_key("laptop")).await);
    let mut ws = Signaling::open(server).await;
    welcome_of(ws.profile_login("Benny", None, &profile_key("new pc")).await);
    let (old, new) = (account_id(&api, "Ben").await, account_id(&api, "Benny").await);
    let path = format!("/accounts/{old}/hand-over");
    api.ok("POST", &path, json!({ "profile_id": new })).await;
    assert_eq!(stolen.error().await, ErrorCode::Kicked);
    db.drop().await;
}

async fn a_new_password_ends_connections_with_the_old_one(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let ben = account(&store, "Ben", None).await;
    let server = start_server_with(None, Some(store)).await;
    let mut admin = enter_quietly(server, "Admin").await;
    let mut stolen = enter_quietly(server, "Ben").await;
    let mut anna = Signaling::open(server).await;
    welcome_of(anna.login("Anna", None).await);

    let api = Api::login(server, "Admin").await;
    let password = "another horse";
    api.ok("PATCH", &format!("/accounts/{ben}"), json!({ "password": password })).await;
    assert_eq!(stolen.ws.error().await, ErrorCode::Kicked);
    assert_eq!(stolen.ws.recv().await, None, "the connection must be closed");
    let mut ws = Signaling::open(server).await;
    welcome_of(ws.account_login("Ben", password).await);
    // Other changes to an account end nothing.
    let groups = api.get("/groups").await;
    let id = &groups.as_array().unwrap().iter().find(|g| g["name"] == "Moderator").unwrap()["id"];
    api.ok("PUT", &format!("/accounts/{ben}/groups/{id}"), Value::Null).await;

    // An authenticator app ends them as well, as the password alone is not enough any more.
    let secret = api.ok("POST", "/me/two-factor", Value::Null).await["secret"].clone();
    let secret = secret.as_str().unwrap();
    let body = json!({ "password": PASSWORD, "secret": secret, "code": app_code(secret, 0) });
    api.ok("PUT", "/me/two-factor", body).await;
    assert_eq!(admin.ws.error().await, ErrorCode::Kicked);

    // Nobody else had to go.
    let mut late = Signaling::open(server).await;
    let (_, users) = welcome_of(late.login("Late", None).await);
    let mut names: Vec<_> = users.iter().map(|u| u.nickname.as_str()).collect();
    names.sort_unstable();
    assert_eq!(names, ["Anna", "Ben", "Late"]);
    db.drop().await;
}

async fn bans_do_not_go_away_with_the_account(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let helper = account(&store, "Helper", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let subject = json!({ "kind": "account", "id": helper });
    api.rule(subject, None, "manage_accounts", json!(true)).await;
    for name in ["Troll", "Ben"] {
        let mut ws = Signaling::open(server).await;
        welcome_of(ws.profile_login(name, None, &profile_key(name)).await);
    }
    let (troll, ben) = (account_id(&api, "Troll").await, account_id(&api, "Ben").await);
    api.ok("POST", "/bans", json!({ "account_id": troll, "reason": "", "minutes": 60 })).await;
    // Whoever may not lift bans does not do so this way either.
    let helper = Api::login(server, "Helper").await;
    let path = format!("/accounts/{troll}");
    assert_eq!(helper.err("DELETE", &path, Value::Null).await, "permission_denied");
    let to_troll = json!({ "profile_id": troll });
    let hand_over = format!("/accounts/{ben}/hand-over");
    assert_eq!(helper.err("POST", &hand_over, to_troll).await, "permission_denied");
    helper.ok("DELETE", &format!("/accounts/{ben}"), Value::Null).await;
    api.ok("DELETE", &path, Value::Null).await;
    db.drop().await;
}

async fn nobody_loses_their_name_to_somebody_else(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let mut ids = vec![];
    for key in ["one", "two"] {
        let mut ws = Signaling::open(server).await;
        let (me, users) = welcome_of(ws.profile_login("Max", None, &profile_key(key)).await);
        ids.push(users.iter().find(|u| u.session_id == me).unwrap().account_id.unwrap());
    }
    let groups = api.get("/groups").await;
    let id =
        |name| groups.as_array().unwrap().iter().find(|g| g["name"] == name).unwrap()["id"].clone();
    let path = |who: usize, group| format!("/accounts/{}/groups/{}", ids[who], id(group));
    api.ok("PUT", &path(0, "Moderator"), Value::Null).await;
    // Both could not log in any more.
    assert_eq!(api.err("PUT", &path(1, "Moderator"), Value::Null).await, "name_taken");
    api.ok("PUT", &path(0, "Admin"), Value::Null).await;
    // Nor does an account or bot take the name.
    let new = json!({ "name": "max", "password": PASSWORD, "groups": [] });
    assert_eq!(api.err("POST", "/accounts", new).await, "name_taken");
    assert_eq!(api.err("POST", "/bots", json!({ "name": "MAX" })).await, "name_taken");
    let mut ws = Signaling::open(server).await;
    welcome_of(ws.profile_login("Max", None, &profile_key("one")).await);
    db.drop().await;
}

async fn names_that_look_the_same_are_the_same(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Jörg", None).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;

    // Put together in another way, or with letters of another width. Nor like the server itself.
    for name in ["Jo\u{308}rg", "Ａｄｍｉｎ", "Server\u{A0}Console", "Announcement", "durchsage"]
    {
        let refused = Signaling::open(server).await.login(name, None).await;
        assert_eq!(error_code(refused), ErrorCode::AccountRequired, "{name}");
    }
    let new = |name| json!({ "name": name, "password": PASSWORD, "groups": [] });
    assert_eq!(api.err("POST", "/accounts", new("JO\u{308}RG")).await, "name_taken");
    assert_eq!(api.err("POST", "/accounts", new("Serverkonsole")).await, "name_taken");
    assert_eq!(api.err("POST", "/accounts", new("Max\u{A0}M")).await, "invalid_request");
    // Those in charge may have a bot for announcements.
    api.ok("POST", "/bots", json!({ "name": "Announcement" })).await;
    // An account is found by its name, however it is typed.
    Api::login(server, "Jo\u{308}rg").await;

    // Other spaces keep nobody out, but look like what they are.
    let mut first = Signaling::open(server).await;
    let (me, users) = welcome_of(first.login("Max\u{A0}M", None).await);
    assert_eq!(users.iter().find(|u| u.session_id == me).unwrap().nickname, "Max M");
    let second = Signaling::open(server).await.login("max m", None).await;
    assert_eq!(error_code(second), ErrorCode::NicknameInUse);
    // The same person coming back takes over, with either.
    let mut again = Signaling::open(server).await;
    welcome_of(again.profile_login("Max M", None, &profile_key("Max\u{A0}M")).await);
    db.drop().await;
}

async fn accounts_that_look_the_same_still_get_in(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    for (name, group) in [("Admin", Some("Admin")), ("One", None), ("Two", None)] {
        account(&store, name, group).await;
    }
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let ids = [account_id(&api, "One").await, account_id(&api, "Two").await];

    // From before such names counted as the same.
    let names = ["Jörg", "Jo\u{308}rg"];
    let mut old = api.backup().await;
    for account in old["accounts"].as_array_mut().unwrap() {
        if let Some(who) = ids.iter().position(|id| account["id"] == *id) {
            account["name"] = json!(names[who]);
            account["name_key"] = json!(names[who].to_lowercase());
        }
    }
    api.restore(old).await;

    let mut connected = vec![];
    for (name, id) in names.iter().zip(ids) {
        let mut ws = Signaling::open(server).await;
        let (me, users) = welcome_of(ws.account_login(name, PASSWORD).await);
        let user = users.iter().find(|u| u.session_id == me).unwrap();
        assert_eq!((user.nickname.as_str(), user.account_id), (*name, Some(id as u32)));
        assert_eq!(Api::login(server, name).await.get("/me").await["name"], *name);
        connected.push(ws);
    }
    db.drop().await;
}

async fn new_keys_are_no_way_to_more_rights(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let helper_id = account(&store, "Helper", None).await;
    let server = start_server_with(None, Some(store)).await;
    let admin = Api::login(server, "Admin").await;
    let helper = Api::login(server, "Helper").await;
    let subject = |id: u64| json!({ "kind": "account", "id": id });
    admin.rule(subject(helper_id.into()), None, "manage_accounts", json!(true)).await;

    let bot = admin.ok("POST", "/bots", json!({ "name": "Radio" })).await["id"].as_u64().unwrap();
    for name in ["ben", "helpers own"] {
        let mut ws = Signaling::open(server).await;
        welcome_of(ws.profile_login(name, None, &profile_key(name)).await);
    }
    let accounts = admin.get("/accounts").await;
    let id_of = |name: &str| {
        let mut accounts = accounts.as_array().unwrap().iter();
        accounts.find(|a| a["name"] == name).unwrap()["id"].as_u64().unwrap()
    };
    let (ben, own) = (id_of("ben"), id_of("helpers own"));
    let renew = format!("/bots/{bot}/key");
    let hand_over = format!("/accounts/{ben}/hand-over");

    // A right in a single channel is enough: with the key, the helper would have it as well.
    admin.rule(subject(bot), Some(TALK), "manage_channels", json!(true)).await;
    admin.rule(subject(ben), Some(TALK), "manage_channels", json!(true)).await;
    assert_eq!(helper.err("POST", &renew, Value::Null).await, "permission_denied");
    let to_own = json!({ "profile_id": own });
    assert_eq!(helper.err("POST", &hand_over, to_own.clone()).await, "permission_denied");

    // Without it, both are what managing accounts is for.
    admin.rule(subject(bot), Some(TALK), "manage_channels", Value::Null).await;
    admin.rule(subject(ben), Some(TALK), "manage_channels", Value::Null).await;
    helper.ok("POST", &renew, Value::Null).await;
    helper.ok("POST", &hand_over, to_own).await;
    db.drop().await;
}

async fn administrators_are_marked(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let id = account(&store, "Member", None).await;
    let server = start_server_with(None, Some(store)).await;
    let _admin = enter(server, "Admin").await;
    let _mod = enter(server, "Mod").await;
    let member = enter(server, "Member").await;
    let mut guest = Client::connect(server, "guest").await;
    let api = Api::login(server, "Admin").await;

    let status = api.get("/status").await;
    let admins: Vec<_> = status["users"]
        .as_array()
        .unwrap()
        .iter()
        .filter(|u| u["admin"] == json!(true))
        .map(|u| u["nickname"].clone())
        .collect();
    assert_eq!(admins, ["Admin"]);

    // Everybody learns of changes at once.
    let groups = api.get("/groups").await;
    let group = groups.as_array().unwrap().iter().find(|g| g["name"] == "Admin").unwrap();
    let path = format!("/accounts/{id}/groups/{}", group["id"]);
    let marked = |m| match m {
        ServerMessage::UserBadges { session_id, admin, .. } => Some((session_id, admin)),
        _ => None,
    };
    api.ok("PUT", &path, json!({})).await;
    assert_eq!(guest.ws.recv_until(marked).await, (member.id, true));
    api.ok("DELETE", &path, json!({})).await;
    assert_eq!(guest.ws.recv_until(marked).await, (member.id, false));
}

async fn groups_have_icons(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let moderator = Api::login(server, "Mod").await;
    let member = enter(server, "Mod").await;
    let admin = enter(server, "Admin").await;
    let mut guest = Client::connect(server, "guest").await;
    let groups = api.get("/groups").await;
    let group = |name: &str| {
        let found = groups.as_array().unwrap().iter().find(|g| g["name"] == name).unwrap();
        format!("/groups/{}", found["id"])
    };
    let path = format!("{}/icon", group("Moderator"));
    let red = json!({ "png": icon(1) });
    // Moderators manage channels, but not groups.
    assert_eq!(moderator.err("PUT", &path, red.clone()).await, "permission_denied");
    assert_eq!(moderator.err("DELETE", &path, Value::Null).await, "permission_denied");
    assert_eq!(api.err("PUT", &path, json!({ "png": "PHN2Zy8+" })).await, "invalid_request");
    assert_eq!(api.err("PUT", "/groups/99/icon", red.clone()).await, "not_found");

    // Everybody learns of it at once and can ask for the picture.
    let changed = |m| match m {
        ServerMessage::UserBadges { session_id, badges, .. } => Some((session_id, badges)),
        _ => None,
    };
    api.ok("PUT", &path, red.clone()).await;
    let (who, badges) = guest.ws.recv_until(changed).await;
    assert_eq!((who, badges.len()), (member.id, 1));
    assert_eq!((badges[0].name.as_str(), badges[0].admin), ("Moderator", false));
    let hash = badges[0].icon.clone();
    guest.ws.send(&ClientMessage::GetChannelIcons { icons: vec![hash.clone()] }).await;
    let png = |m| match m {
        ServerMessage::ChannelIcon { icon, png } => Some((icon, png)),
        _ => None,
    };
    assert_eq!(guest.ws.recv_until(png).await, (hash.clone(), icon(1)));
    api.ok("PUT", &format!("{}/icon", group("Admin")), json!({ "png": icon(2) })).await;
    let (who, badges) = guest.ws.recv_until(changed).await;
    assert_eq!((who, badges[0].admin), (admin.id, true));
    // The name shows as well.
    api.ok("PATCH", &group("Moderator"), json!({ "name": "Helpers" })).await;
    assert_eq!(guest.ws.recv_until(changed).await.1[0].name, "Helpers");

    // A channel with the same picture keeps it when the group loses it, and the other way round.
    let talk = format!("/channels/{TALK}/icon");
    let used = async || db.open().await.icon(&hash).await.unwrap().is_some();
    api.ok("PUT", &talk, red.clone()).await;
    api.ok("DELETE", &path, Value::Null).await;
    assert_eq!(guest.ws.recv_until(changed).await, (member.id, vec![]));
    assert!(used().await);
    api.ok("PUT", &path, red).await;
    api.ok("DELETE", &talk, Value::Null).await;
    assert!(used().await);

    let backup = api.backup().await;
    let kept = backup["groups"].as_array().unwrap().iter().find(|g| g["name"] == "Helpers");
    assert_eq!(kept.unwrap()["icon"], json!(icon(1)));
    api.ok("DELETE", &group("Moderator"), Value::Null).await;
    assert!(!used().await, "nobody uses it any more");
    api.restore(backup).await;
    assert!(used().await);
    let groups = Api::login(server, "Admin").await.get("/groups").await;
    let again = groups.as_array().unwrap().iter().find(|g| g["name"] == "Helpers").unwrap();
    assert_eq!(again["icon"], json!(hash));
}

async fn the_web_interface_moderates_who_is_connected(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let mut admin = enter(server, "Admin").await;
    let mut anna = Client::connect(server, "Anna").await;
    let mut ben = Client::connect(server, "Ben").await;
    let api = Api::login(server, "Mod").await;

    // Muted by a moderator: nobody hears them, and everybody sees it.
    api.ok("PUT", &format!("/sessions/{}/mute", anna.id), json!({ "muted": true })).await;
    let silenced = |m| match m {
        ServerMessage::UserSilenced { session_id, silenced } => Some((session_id, silenced)),
        _ => None,
    };
    assert_eq!(ben.ws.recv_until(silenced).await, (anna.id, true));
    assert_eq!(anna.ws.recv_until(silenced).await, (anna.id, true));
    // Connecting again while still there replaces the old connection, and does not help against it.
    let mut again = Client::connect(server, "Anna").await;
    assert_eq!(anna.ws.error().await, ErrorCode::Kicked);
    let left = |m| match m {
        ServerMessage::UserLeft { session_id } => Some(session_id),
        _ => None,
    };
    assert_eq!(ben.ws.recv_until(left).await, anna.id);
    std::mem::swap(&mut anna, &mut again);
    drop(again);
    let [heard] = say(&mut anna, b"psst", [&mut ben]).await;
    assert!(heard.is_empty(), "{heard:?}");
    api.ok("PUT", &format!("/sessions/{}/mute", anna.id), json!({ "muted": false })).await;
    assert_eq!(ben.ws.recv_until(silenced).await, (anna.id, false));
    let [heard] = say(&mut anna, b"hello", [&mut ben]).await;
    assert_eq!(heard, [(anna.id, b"hello".to_vec())]);
    // Not those who rank higher.
    let path = format!("/sessions/{}/mute", admin.id);
    assert_eq!(api.err("PUT", &path, json!({ "muted": true })).await, "permission_denied");

    // Moving, kicking and banning, as in the voice client.
    api.ok("POST", &format!("/sessions/{}/move", ben.id), json!({ "channel_id": TALK })).await;
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        _ => None,
    };
    assert_eq!(admin.ws.recv_until(moved).await, (ben.id, TALK));
    let path = format!("/sessions/{}/move", admin.id);
    assert_eq!(api.err("POST", &path, json!({ "channel_id": 999 })).await, "unknown_channel");
    api.ok("POST", &format!("/sessions/{}/kick", ben.id), json!({ "reason": "go" })).await;
    assert_eq!(ben.ws.error().await, ErrorCode::Kicked);
    let path = format!("/sessions/{}/ban", anna.id);
    let nothing = json!({ "reason": "x", "minutes": 0 });
    assert_eq!(api.err("POST", &path, nothing).await, "invalid_request");
    api.ok("POST", &path, json!({ "reason": "", "minutes": 5 })).await;
    assert_eq!(anna.ws.error().await, ErrorCode::Banned);
    let path = format!("/sessions/{}/kick", admin.id);
    assert_eq!(api.err("POST", &path, json!({})).await, "permission_denied");

    let log = api.get("/audit").await;
    let actions: Vec<_> = log.as_array().unwrap().iter().map(|e| e["action"].clone()).collect();
    for action in ["mute", "kick", "ban"] {
        assert!(actions.contains(&json!(action)), "{action} in {actions:?}");
    }
}

async fn being_muted_lasts_until_it_is_lifted(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let enter = async |server, name: &str| {
        let mut ws = Signaling::open(server).await;
        let (id, users) = welcome_of(ws.login(name, None).await);
        let user = users.into_iter().find(|u| u.session_id == id).unwrap();
        (ws, user)
    };
    let mute = async |api: &Api, id: u32, muted: bool| {
        api.ok("PUT", &format!("/sessions/{id}/mute"), json!({ "muted": muted })).await;
    };
    let left = |m| matches!(m, ServerMessage::UserLeft { .. }).then_some(());

    let (mut ben, _) = enter(server, "Ben").await;
    let (anna, user) = enter(server, "Anna").await;
    assert!(!user.silenced);
    mute(&api, user.session_id, true).await;
    // Leaving and coming back does not help, and nobody else is muted.
    drop(anna);
    ben.recv_until(left).await;
    let (_anna, user) = enter(server, "Anna").await;
    assert!(user.silenced);
    let (_carl, carl) = enter(server, "Carl").await;
    assert!(!carl.silenced);

    // Neither does a restart, until a moderator lifts it.
    let server = start_server_with(None, Some(db.open().await)).await;
    let api = Api::login(server, "Admin").await;
    let mut anna = Client::connect(server, "Anna").await;
    let mut ben = Client::connect(server, "Ben").await;
    assert_eq!(say(&mut anna, b"psst", [&mut ben]).await, [vec![]]);
    mute(&api, anna.id, false).await;
    let heard = say(&mut anna, b"hello", [&mut ben]).await;
    assert_eq!(heard, [vec![(anna.id, b"hello".to_vec())]]);
    drop(anna);
    ben.ws.recv_until(left).await;
    let (_anna, user) = enter(server, "Anna").await;
    assert!(!user.silenced);

    // Nothing stays behind when the profile goes.
    mute(&api, user.session_id, true).await;
    let path = format!("/accounts/{}", user.account_id.unwrap());
    let muted = async || api.backup().await["settings"].to_string().contains("silenced.");
    assert!(muted().await);
    api.ok("DELETE", &path, Value::Null).await;
    assert!(!muted().await);
    db.drop().await;
}

async fn how_many_may_connect_is_kept(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    // What the command line said on the first start.
    assert_eq!(api.get("/server").await["max_users"], 8);

    // Moderators may not, and nonsense is refused.
    let moderator = Api::login(server, "Mod").await;
    let two = json!({ "max_users": 2 });
    assert_eq!(moderator.err("PATCH", "/server", two.clone()).await, "permission_denied");
    assert_eq!(api.err("PATCH", "/server", json!({ "max_users": 0 })).await, "invalid_request");
    api.ok("PATCH", "/server", two).await;
    let _a = Client::connect(server, "a").await;
    let _b = Client::connect(server, "b").await;
    let mut ws = Signaling::open(server).await;
    assert_eq!(error_code(ws.login("c", None).await), ErrorCode::ServerFull);
    assert_eq!(api.get("/status").await["max_users"], 2);

    // A restart keeps it, whatever the command line says.
    drop(api);
    let store = db.open().await;
    assert_eq!(store.load().await.unwrap().max_users, Some(2));
}

async fn the_limit_for_screens_is_kept_and_reaches_everyone(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    // What the command line said on the first start.
    assert_eq!(api.get("/server").await["max_screen_kbps"], 1000);
    let mut ws = Signaling::open(server).await;
    let welcome = ws.login("Pia", None).await;
    assert!(matches!(welcome, ServerMessage::Welcome { max_screen_kbps: 1000, .. }));

    // Moderators may not, and nonsense is refused.
    let moderator = Api::login(server, "Mod").await;
    let more = json!({ "max_screen_kbps": 20000 });
    assert_eq!(moderator.err("PATCH", "/server", more.clone()).await, "permission_denied");
    for wrong in [
        json!({ "max_screen_kbps": 0 }),
        json!({ "max_screen_kbps": 60000 }),
        json!({ "max_screen_kbps": 2000, "max_users": 5 }),
        json!({}),
    ] {
        assert_eq!(api.err("PATCH", "/server", wrong).await, "invalid_request");
    }
    api.ok("PATCH", "/server", more).await;
    // Whoever is connected learns it at once.
    let limit = ws
        .recv_until(|m| match m {
            ServerMessage::ScreenLimit { max_screen_kbps } => Some(max_screen_kbps),
            _ => None,
        })
        .await;
    assert_eq!(limit, 20000);
    assert_eq!(api.get("/server").await["max_screen_kbps"], 20000);

    // A restart keeps it, whatever the command line says.
    drop(api);
    let store = db.open().await;
    assert_eq!(store.load().await.unwrap().max_screen_kbps, Some(20000));
}

async fn flooding_is_limited(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let settings = api.get("/server").await;
    assert_eq!(settings["message_rate"], json!({ "count": 10, "seconds": 10 }));
    assert_eq!(settings["channel_rate"], json!({ "count": 5, "seconds": 30 }));

    // Only administrators, within bounds.
    let moderator = Api::login(server, "Mod").await;
    let rate = json!({ "channel_rate": { "count": 2, "seconds": 60 } });
    assert_eq!(moderator.err("PATCH", "/server", rate.clone()).await, "permission_denied");
    for bad in [json!({ "count": 2, "seconds": 0 }), json!({ "count": 1001, "seconds": 10 })] {
        let body = json!({ "message_rate": bad });
        assert_eq!(api.err("PATCH", "/server", body).await, "invalid_request");
    }
    api.ok("PATCH", "/server", rate).await;
    api.ok("PATCH", "/server", json!({ "message_rate": { "count": 2, "seconds": 60 } })).await;

    // Two changes of the channel, then no more for a while; staying where one is costs nothing.
    let mut pia = Client::connect(server, "Pia").await;
    let moved = |m| match m {
        ServerMessage::UserMoved { channel_id, .. } => Some(channel_id),
        ServerMessage::Error { code, .. } => panic!("{code:?}"),
        _ => None,
    };
    pia.ws.send(&ClientMessage::join(LOBBY)).await;
    for channel_id in [TALK, LOBBY] {
        pia.ws.send(&ClientMessage::join(channel_id)).await;
        assert_eq!(pia.ws.recv_until(moved).await, channel_id);
    }
    pia.ws.send(&ClientMessage::join(TALK)).await;
    assert_eq!(pia.ws.error().await, ErrorCode::TooManyChannelChanges);
    // Whoever may move people still can.
    api.ok("POST", &format!("/sessions/{}/move", pia.id), json!({ "channel_id": TALK })).await;
    assert_eq!(pia.ws.recv_until(moved).await, TALK);

    // Two messages, then no more for a while.
    for text in ["one", "two", "three"] {
        let message = ClientMessage::SendChannelMessage { channel_id: TALK, text: text.into() };
        pia.ws.send(&message).await;
    }
    assert_eq!(pia.ws.error().await, ErrorCode::TooManyMessages);

    // Being connected once more, or again, brings no new messages. It leaves one change of the
    // channel, for those who come back to where they were.
    for name in ["Pia 2", "Pia"] {
        let mut ws = Signaling::open(server).await;
        welcome_of(ws.profile_login(name, None, &profile_key("Pia")).await);
        ws.send(&ClientMessage::join(TALK)).await;
        assert_eq!(ws.recv_until(moved).await, TALK);
        ws.send(&ClientMessage::join(LOBBY)).await;
        assert_eq!(ws.error().await, ErrorCode::TooManyChannelChanges);
        ws.send(&ClientMessage::SendChannelMessage { channel_id: TALK, text: "four".into() }).await;
        assert_eq!(ws.error().await, ErrorCode::TooManyMessages);
    }

    // Without a limit, nothing is refused; and the limits are kept.
    api.ok("PATCH", "/server", json!({ "message_rate": { "count": 0, "seconds": 60 } })).await;
    let restarted = start_server_with(None, Some(db.open().await)).await;
    let api = Api::login(restarted, "Admin").await;
    let settings = api.get("/server").await;
    assert_eq!(settings["message_rate"]["count"], 0);
    assert_eq!(settings["channel_rate"], json!({ "count": 2, "seconds": 60 }));
}

/// The first lines of an answer, also of one that goes on afterwards.
async fn head(server: SocketAddr, path: &str, headers: &str) -> String {
    let mut tcp = TcpStream::connect(server).await.unwrap();
    let request = format!("GET {path} HTTP/1.1\r\nHost: test\r\n{headers}\r\n");
    tcp.write_all(request.as_bytes()).await.unwrap();
    let mut head = String::new();
    while !head.contains("\r\n\r\n") {
        head.push(tcp.read_u8().await.expect("an answer").into());
    }
    head.to_lowercase()
}

async fn joining_in_the_browser_can_be_turned_off(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;

    // What the address of the server leads to, and whether browsers and programs get in.
    let look = async |server| {
        const UPGRADE: &str = "Connection: Upgrade\r\nUpgrade: websocket\r\n\
            Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n";
        let start = head(server, "/", "").await;
        let start = start.split("location: ").nth(1).unwrap().lines().next().unwrap().to_owned();
        let browser = head(server, "/ws", &format!("{UPGRADE}Origin: http://test\r\n")).await;
        let program = head(server, "/ws", UPGRADE).await;
        assert!(program.starts_with("http/1.1 101"), "{program}");
        (start, browser.starts_with("http/1.1 101"))
    };
    let on = ("/talk/".to_owned(), true);
    let off = ("/admin/".to_owned(), false);
    assert_eq!(api.get("/server").await["web_client"], true);
    assert_eq!(look(server).await, on);

    let moderator = Api::login(server, "Mod").await;
    let change = |enabled: bool| json!({ "web_client": enabled });
    assert_eq!(moderator.err("PATCH", "/server", change(false)).await, "permission_denied");
    api.ok("PATCH", "/server", change(false)).await;
    assert_eq!(api.get("/server").await["web_client"], false);
    assert_eq!(api.get("/status").await["web_client"], false);
    assert_eq!(look(server).await, off);
    assert!(head(server, "/talk/", "").await.starts_with("http/1.1 404"));
    let log = api.get("/audit").await;
    assert_eq!(log[0]["action"], "set_web_client", "{log}");

    // It stays so after a restart.
    let again = start_server_with(None, Some(db.open().await)).await;
    assert_eq!(look(again).await, off);
    api.ok("PATCH", "/server", change(true)).await;
    assert_eq!(look(server).await, on);

    // Whoever starts the server has the last word. Browsers cannot say which server they see.
    for refuse_old_logins in [false, true] {
        let store = Some(db.open().await);
        let server = start_server_config(None, store, |c| {
            c.web_client = refuse_old_logins;
            c.refuse_old_logins = refuse_old_logins;
        })
        .await;
        let api = Api::login(server, "Admin").await;
        assert_eq!(api.get("/server").await["web_client"], Value::Null);
        assert_eq!(api.err("PATCH", "/server", change(true)).await, "invalid_request");
        assert_eq!(look(server).await, off);
    }
    db.drop().await;
}

async fn the_server_password_is_changed_in_the_web_interface(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(Some("started"), Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let enter = async |server, password: Option<&str>| {
        let mut ws = Signaling::open(server).await;
        match ws.login("Anna", password).await {
            ServerMessage::Welcome { .. } => None,
            other => Some(error_code(other)),
        }
    };
    const WRONG: Option<ErrorCode> = Some(ErrorCode::AuthenticationFailed);
    // At first the one it was started with.
    assert_eq!(api.get("/server").await["password"], true);
    assert_eq!(enter(server, Some("started")).await, None);

    let new = json!({ "password": "party" });
    let moderator = Api::login(server, "Mod").await;
    assert_eq!(moderator.err("PATCH", "/server", new.clone()).await, "permission_denied");
    for bad in ["abc", " party", "par\nty", &"x".repeat(129)] {
        assert_eq!(
            api.err("PATCH", "/server", json!({ "password": bad })).await,
            "invalid_request"
        );
    }
    api.ok("PATCH", "/server", new).await;
    assert_eq!(enter(server, Some("started")).await, WRONG);
    assert_eq!(enter(server, None).await, WRONG);
    // The second time without the slow check.
    assert_eq!(enter(server, Some("party")).await, None);
    assert_eq!(enter(server, Some("party")).await, None);
    assert_eq!(enter(server, Some("other")).await, WRONG);
    let log = api.get("/audit").await;
    assert_eq!(log[0]["action"], "set_server_password");
    assert_eq!(log[0]["details"], json!({ "enabled": true }));

    // It is kept, whatever the command line says, and only as a hash.
    let restarted = start_server_with(Some("started"), Some(db.open().await)).await;
    assert_eq!(enter(restarted, Some("started")).await, WRONG);
    assert_eq!(enter(restarted, Some("party")).await, None);
    let settings = db.open().await.backup().await.unwrap().settings;
    assert!(settings["password_hash"].starts_with("$argon2id$"));

    // Another one ends the old one at once, and so does none.
    api.ok("PATCH", "/server", json!({ "password": "second" })).await;
    assert_eq!(enter(server, Some("party")).await, WRONG);
    assert_eq!(enter(server, Some("second")).await, None);
    api.ok("PATCH", "/server", json!({ "password": "" })).await;
    assert_eq!(api.get("/server").await["password"], false);
    assert_eq!(enter(server, None).await, None);
    let restarted = start_server_with(Some("started"), Some(db.open().await)).await;
    assert_eq!(enter(restarted, None).await, None);

    // Guessing is limited as before.
    api.ok("PATCH", "/server", json!({ "password": "third" })).await;
    let mut last = None;
    for _ in 0..11 {
        last = enter(server, Some("guess")).await;
    }
    assert_eq!(last, Some(ErrorCode::TooManyAttempts));
}

async fn announcements_reach_everybody(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let mut anna = Client::connect(server, "Anna").await;
    let mut ben = Client::connect(server, "Ben").await;
    let talk = api.get("/channels").await[1]["id"].as_u64().unwrap() as u32;
    ben.ws.send(&ClientMessage::join(talk)).await;

    let hello = json!({ "text": " Pizza is here\nCome down " });
    let moderator = Api::login(server, "Mod").await;
    assert_eq!(moderator.err("POST", "/announcements", hello.clone()).await, "permission_denied");
    assert_eq!(api.err("POST", "/announcements", json!({ "text": " " })).await, "invalid_request");
    ben.ws
        .recv_until(|m| match m {
            ServerMessage::UserMoved { channel_id, .. } => (channel_id == talk).then_some(()),
            _ => None,
        })
        .await;
    assert_eq!(api.ok("POST", "/announcements", hello).await["people"], 2);
    for (client, place) in [(&mut anna, None), (&mut ben, Some(talk))] {
        let (channel, text) = client
            .ws
            .recv_until(|m| match m {
                ServerMessage::ChannelMessage {
                    from: 0,
                    channel_id,
                    text,
                    bot_name,
                    announcement: true,
                } => {
                    assert_eq!(bot_name.as_deref(), Some("test"));
                    Some((channel_id, text))
                }
                _ => None,
            })
            .await;
        assert_eq!(text, "Pizza is here\nCome down");
        assert_eq!(channel == talk, place.is_some());
    }
    // Who, but not what.
    let log = api.get("/audit").await;
    assert_eq!((&log[0]["action"], &log[0]["actor"]), (&json!("announce"), &json!("Admin")));
    assert!(!log.to_string().contains("Pizza"));
}

async fn the_server_gets_a_name_of_its_own(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    // At first the one it was started with.
    assert_eq!(api.get("/server").await["name"], "test");
    let mut pia = Client::connect(server, "Pia").await;

    // Only administrators, and only names as for channels.
    let moderator = Api::login(server, "Mod").await;
    assert_eq!(
        moderator.err("PATCH", "/server", json!({ "name": "Mine" })).await,
        "permission_denied"
    );
    for bad in ["", "a\u{202e}b", &"x".repeat(33)] {
        assert_eq!(api.err("PATCH", "/server", json!({ "name": bad })).await, "invalid_request");
    }
    let both = json!({ "name": "Both", "max_users": 5 });
    assert_eq!(api.err("PATCH", "/server", both).await, "invalid_request");

    // Whoever is connected learns it at once, and whoever comes later in the welcome.
    api.ok("PATCH", "/server", json!({ "name": " Kellerbande " })).await;
    let renamed = pia
        .ws
        .recv_until(|m| match m {
            ServerMessage::ServerRenamed { name } => Some(name),
            _ => None,
        })
        .await;
    assert_eq!(renamed, "Kellerbande");
    assert_eq!(api.get("/status").await["name"], "Kellerbande");
    let log = api.get("/audit").await;
    assert_eq!(log[0]["action"], "set_server_name");

    // It is kept, and the name the server starts with does not replace it.
    let restarted = start_server_with(None, Some(db.open().await)).await;
    let mut ws = Signaling::open(restarted).await;
    let welcome = ws.login("Ben", None).await;
    let ServerMessage::Welcome { server_name, .. } = welcome else { panic!("{welcome:?}") };
    assert_eq!(server_name, "Kellerbande");
}

async fn groups_and_profiles_have_screen_limits_of_their_own(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let mut ws = Signaling::open(server).await;
    let welcome = ws.login("Pia", None).await;
    assert!(matches!(welcome, ServerMessage::Welcome { max_screen_kbps: 1000, .. }));
    let (me, users) = welcome_of(welcome);
    let pia = users.iter().find(|u| u.session_id == me).unwrap().account_id.unwrap();

    let groups = api.get("/groups").await;
    let moderator = groups.as_array().unwrap().iter().find(|g| g["name"] == "Moderator").unwrap();
    let moderator = moderator["id"].as_u64().unwrap();
    assert!(groups[0]["screen_kbps"].is_null(), "{groups}");
    let streamer = api.ok("POST", "/groups", json!({ "name": "Streamer" })).await["id"].as_u64();
    let streamer = streamer.unwrap();
    let group_limit = |id: u64| format!("/groups/{id}/screen-limit");
    let own_limit = format!("/accounts/{pia}/screen-limit");

    // Only for those who manage the server, and only sensible values.
    let mods = Api::login(server, "Mod").await;
    let limit = |kbps: u32| json!({ "screen_kbps": kbps });
    assert_eq!(mods.err("PUT", &group_limit(moderator), limit(3000)).await, "permission_denied");
    assert_eq!(api.err("PUT", &group_limit(moderator), limit(100)).await, "invalid_request");
    assert_eq!(api.err("PUT", &own_limit, limit(60000)).await, "invalid_request");
    assert_eq!(api.err("PUT", &group_limit(999), limit(3000)).await, "not_found");

    let mut next_limit = async || {
        ws.recv_until(|m| match m {
            ServerMessage::ScreenLimit { max_screen_kbps } => Some(max_screen_kbps),
            _ => None,
        })
        .await
    };
    // A group's limit counts once Pia is in it, and the highest of several.
    api.ok("PUT", &group_limit(moderator), limit(3000)).await;
    api.ok("PUT", &group_limit(streamer), limit(8000)).await;
    api.ok("PUT", &format!("/accounts/{pia}/groups/{moderator}"), Value::Null).await;
    assert_eq!(next_limit().await, 3000);
    api.ok("PUT", &format!("/accounts/{pia}/groups/{streamer}"), Value::Null).await;
    assert_eq!(next_limit().await, 8000);
    // Her own one beats them, whether lower or higher.
    api.ok("PUT", &own_limit, limit(2000)).await;
    assert_eq!(next_limit().await, 2000);
    let accounts = api.get("/accounts").await;
    let listed = accounts.as_array().unwrap().iter().find(|a| a["id"] == pia).unwrap();
    assert_eq!(listed["screen_kbps"], 2000);
    let groups = api.get("/groups").await;
    let listed = groups.as_array().unwrap().iter().find(|g| g["id"] == streamer).unwrap();
    assert_eq!(listed["screen_kbps"], 8000);
    api.ok("PUT", &own_limit, json!({ "screen_kbps": null })).await;
    assert_eq!(next_limit().await, 8000);
    // The server's limit no longer matters for her, as long as a group has one.
    api.ok("PATCH", "/server", json!({ "max_screen_kbps": 20000 })).await;
    let mut again = Signaling::open(server).await;
    let welcome = again.profile_login("Pia 2", None, &profile_key("Pia")).await;
    // With another name she is there twice, as with two computers.
    assert!(matches!(welcome, ServerMessage::Welcome { max_screen_kbps: 8000, .. }), "{welcome:?}");
    drop(again);
    // A deleted group takes its limit with it.
    api.ok("DELETE", &format!("/groups/{streamer}"), Value::Null).await;
    assert_eq!(next_limit().await, 3000);

    drop(api);
    let access = db.open().await.load().await.unwrap();
    let moderator = u32::try_from(moderator).unwrap();
    assert_eq!(access.group_screen_kbps, [(moderator, 3000)].into());
    assert_eq!(access.accounts[&pia].screen_kbps, None);
}

impl Kind {
    /// Without PostgreSQL, another SQLite file.
    fn other(self) -> Self {
        match self {
            Kind::Sqlite if cfg!(feature = "postgres") => Kind::Postgres,
            Kind::Sqlite | Kind::Postgres => Kind::Sqlite,
        }
    }
}

async fn a_backup_moves_to_the_other_database(kind: Kind) {
    let Some(old_db) = Database::create(kind).await else { return };
    let Some(new_db) = Database::create(kind.other()).await else { return };

    // A server with a bit of everything.
    let store = old_db.open().await;
    // An SQLite file holds the same, and is only for the server as well.
    if matches!(kind, Kind::Sqlite) {
        for name in ["test.db", "test.db-wal", "test.db-shm"] {
            assert_private(&std::path::Path::new(&old_db.server).join(name));
        }
    }
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Mod", Some("Moderator")).await;
    account(&store, "Host", None).await;
    let old_key = store.tls_identity().await.unwrap();
    // Asked again, it is the same one: kept in the database.
    assert_eq!(store.tls_identity().await.unwrap().certificate, old_key.certificate);
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    // Managing the server is not enough for backups, as they hold all secrets and permissions.
    let host_id = u32::try_from(account_id(&api, "Host").await).unwrap();
    let rule = |permission: &str, allow: Value| {
        json!({ "subject": { "kind": "account", "id": host_id }, "channel_id": null,
            "permission": permission, "allow": allow })
    };
    api.ok("PUT", "/rules", rule("manage_server", json!(true))).await;
    let host = Api::login(server, "Host").await;
    host.ok("PATCH", "/server", json!({ "max_users": 6 })).await;
    assert_eq!(
        host.err("POST", "/backup", json!({ "password": PASSWORD })).await,
        "permission_denied"
    );
    let fake = json!({ "openspeak_backup": 1, "accounts": [] });
    assert_eq!(host.err("POST", "/restore", with_password_and(fake)).await, "permission_denied");
    api.ok("PUT", "/rules", rule("manage_permissions", json!(true))).await;
    assert_eq!(host.backup().await["openspeak_backup"], 1);
    // Whoever has the file has all secrets, so that is noted.
    let log = api.get("/audit").await;
    assert_eq!(log[0]["action"], "download_backup");
    assert_eq!(log[0]["actor"], "Host");
    let mut ws = Signaling::open(server).await;
    let old_server_id = ws.server_id.clone();
    let (me, users) = welcome_of(ws.login("Pia", None).await);
    let pia = users.iter().find(|u| u.session_id == me).unwrap().account_id.unwrap();
    drop(ws);
    let groups = api.get("/groups").await;
    let moderator = groups.as_array().unwrap().iter().find(|g| g["name"] == "Moderator").unwrap();
    api.ok("PUT", &format!("/accounts/{pia}/groups/{}", moderator["id"]), Value::Null).await;
    let games = api.ok("POST", "/channels", json!({ "name": "Games" })).await["id"].clone();
    api.ok("POST", "/channels", json!({ "name": "Chess", "parent_id": games })).await;
    api.ok("PATCH", "/server", json!({ "max_users": 5 })).await;
    let mod_id = account_id(&api, "Mod").await;
    // Moderators may not.
    let moderator = Api::login(server, "Mod").await;
    assert_eq!(
        moderator.err("POST", "/backup", json!({ "password": PASSWORD })).await,
        "permission_denied"
    );
    // Nor restore, which is refused before anything is read or saved for it.
    let saved = || {
        std::fs::read_dir(&old_db.server).map_or(0, |files| {
            files
                .filter_map(Result::ok)
                .filter(|f| {
                    f.file_name().to_string_lossy().starts_with("openspeak-before-restore-")
                })
                .count()
        })
    };
    let before = saved();
    let fake = json!({ "openspeak_backup": 1, "accounts": [] });
    assert_eq!(
        moderator.err("POST", "/restore", with_password_and(fake)).await,
        "permission_denied"
    );
    assert_eq!(saved(), before);
    api.ok("POST", "/bans", json!({ "account_id": mod_id, "reason": "test", "minutes": 60 })).await;
    let backup = api.backup().await;
    assert_eq!(backup["openspeak_backup"], 1);
    assert!(backup["settings"]["tls.key"].is_string(), "the certificate goes along");

    // Another server on the other kind of database takes it over.
    let store = new_db.open().await;
    account(&store, "Other", Some("Admin")).await;
    let new_key = store.tls_identity().await.unwrap();
    assert_ne!(new_key.fingerprint(), old_key.fingerprint());
    let new_store = store.clone();
    let server = start_server_with(None, Some(store)).await;
    let other = Api::login(server, "Other").await;
    let mut connected = Client::connect(server, "Someone").await;
    let answer = other.restore(backup).await;
    let saved_as = answer["saved_as"].as_str().unwrap().to_owned();
    assert!(saved_as.starts_with("openspeak-before-restore-"), "{saved_as}");
    // In the folder of an SQLite file, or where the server runs.
    let kept = match kind.other() {
        Kind::Sqlite => std::path::Path::new(&new_db.server).join(&saved_as),
        Kind::Postgres => std::path::PathBuf::from(&saved_as),
    };
    // It holds password hashes and the key of the certificate.
    assert_private(&kept);
    let before: Value = serde_json::from_slice(&std::fs::read(&kept).unwrap()).unwrap();
    assert_eq!(before["accounts"][0]["name"], "Other");
    std::fs::remove_file(kept).unwrap();
    // Everybody has to come back, as accounts are different now; also in the web interface.
    while connected.ws.recv().await.is_some() {}
    assert_eq!(other.err("GET", "/me", Value::Null).await, "not_authenticated");

    let api = Api::login(server, "Admin").await;
    assert_eq!(api.get("/server").await["max_users"], 5);
    let channels = api.get("/channels").await;
    let names: Vec<_> = channels.as_array().unwrap().iter().map(|c| c["name"].clone()).collect();
    assert!(names.contains(&json!("Chess")) && names.contains(&json!("Games")), "{names:?}");
    let chess = channels.as_array().unwrap().iter().find(|c| c["name"] == "Chess").unwrap();
    assert_eq!(chess["parent_id"], games);
    assert_eq!(api.get("/bans").await[0]["name"], "Mod");
    let log = api.get("/audit").await;
    assert_eq!((&log[0]["action"], &log[1]["action"]), (&json!("log_in"), &json!("restore")));
    assert!(log.as_array().unwrap().iter().any(|e| e["action"] == "set_max_users"));
    assert!(account_id_or_none(&api, "Other").await.is_none());

    // Profiles are recognized as before, with their rights.
    let mut ws = Signaling::open(server).await;
    assert_eq!(ws.server_id, old_server_id);
    let (me, users) = welcome_of(ws.login("Pia", None).await);
    assert_eq!(users.iter().find(|u| u.session_id == me).unwrap().account_id, Some(pia));
    let refused = Signaling::open(server).await.profile_login("pia", None, &profile_key("x")).await;
    assert_eq!(error_code(refused), ErrorCode::AccountRequired);
    // New entries get new ids.
    let created = api.ok("POST", "/channels", json!({ "name": "New" })).await["id"].clone();
    assert!(created.as_u64() > chess["id"].as_u64(), "{created} after {chess}");

    // Clients trust the certificate of the old server, which came along.
    assert_eq!(new_store.tls_identity().await.unwrap().fingerprint(), old_key.fingerprint());
    // A backup from before certificates keeps the one there is.
    let mut without = api.backup().await;
    let settings = without["settings"].as_object_mut().unwrap();
    settings.retain(|name, _| !name.starts_with("tls."));
    let answer = api.restore(without).await;
    assert_eq!(new_store.tls_identity().await.unwrap().fingerprint(), old_key.fingerprint());
    let saved_as = answer["saved_as"].as_str().unwrap();
    std::fs::remove_file(match kind.other() {
        Kind::Sqlite => std::path::Path::new(&new_db.server).join(saved_as),
        Kind::Postgres => std::path::PathBuf::from(saved_as),
    })
    .unwrap();
}

async fn account_id_or_none(api: &Api, name: &str) -> Option<u64> {
    let accounts = api.get("/accounts").await;
    accounts.as_array().unwrap().iter().find(|a| a["name"] == name).and_then(|a| a["id"].as_u64())
}

async fn account_id(api: &Api, name: &str) -> u64 {
    account_id_or_none(api, name).await.unwrap()
}

async fn broken_backups_change_nothing(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let good = api.backup().await;

    let mut nobody_in_charge = good.clone();
    for account in nobody_in_charge["accounts"].as_array_mut().unwrap() {
        account["groups"] = json!([]);
    }
    let mut no_channels = good.clone();
    no_channels["channels"] = json!([]);
    let mut future = good.clone();
    future["openspeak_backup"] = json!(3);
    let mut damaged = good.clone();
    damaged["rules"][0]["permission"] = json!("fly");
    for backup in [nobody_in_charge, no_channels, future, damaged, json!({ "x": 1 })] {
        assert_eq!(api.err("POST", "/restore", with_password_and(backup)).await, "invalid_request");
    }
    // Still there, and still logged in.
    assert_eq!(api.backup().await["accounts"], good["accounts"]);
}

/// Whoever finds a browser that is logged in does not get everything the server knows.
async fn backups_need_the_password_again(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    account(&store, "Bea", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let backup = api.backup().await;
    // Neither the way it was before nor with a guess, and nothing is noted as done.
    let (status, _) = api.call("GET", "/backup", Value::Null).await;
    assert_eq!(status, 405);
    assert_eq!(api.err("POST", "/backup", json!({})).await, "invalid_request");
    assert_eq!(api.err("POST", "/restore", backup.clone()).await, "invalid_request");
    let wrong = json!({ "password": "wrong horse" });
    assert_eq!(api.err("POST", "/backup", wrong).await, "authentication_failed");
    let wrong = json!({ "password": "wrong horse", "backup": backup });
    assert_eq!(api.err("POST", "/restore", wrong).await, "authentication_failed");
    let log = api.get("/audit").await;
    let count = |what: &str| log.as_array().unwrap().iter().filter(|e| e["action"] == what).count();
    assert_eq!((count("download_backup"), count("restore")), (1, 0));

    // With an authenticator app, also a code from it.
    let bea = Api::login(server, "Bea").await;
    let secret = bea.ok("POST", "/me/two-factor", Value::Null).await["secret"].clone();
    let secret = secret.as_str().unwrap().to_owned();
    settled_codes().await;
    let body = json!({ "password": PASSWORD, "secret": secret, "code": app_code_before(&secret) });
    bea.ok("PUT", "/me/two-factor", body).await;
    let used = app_code(&secret, 0);
    let login = json!({ "name": "Bea", "password": PASSWORD, "code": used });
    let token = bea.ok("POST", "/login", login).await["token"].as_str().unwrap().to_owned();
    let bea = Api { server, token };
    let body = |code: Value| json!({ "password": PASSWORD, "code": code });
    assert_eq!(bea.err("POST", "/backup", body(Value::Null)).await, "two_factor_required");
    let missing = with_password_and(backup.clone());
    assert_eq!(bea.err("POST", "/restore", missing).await, "two_factor_required");
    assert_eq!(bea.err("POST", "/backup", body(json!(used))).await, "authentication_failed");
    let fresh = json!(app_code(&secret, 1));
    assert_eq!(bea.ok("POST", "/backup", body(fresh)).await["openspeak_backup"], 1);
    // None of this has ended the login or changed anything.
    assert_eq!(bea.get("/me").await["two_factor"], true);
    api.restore(backup).await;
    assert_eq!(bea.err("GET", "/me", Value::Null).await, "not_authenticated");
    db.drop().await;
}

/// Other requests have 15 seconds for their body. This one can be large, and the line slow.
async fn a_backup_may_take_its_time_to_arrive(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let backup = with_password_and(api.backup().await).to_string();
    let (first, rest) = backup.split_at(backup.len() / 2);
    let head = format!(
        "POST /api/v1/restore HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\
         Authorization: Bearer {}\r\nContent-Type: application/json\r\n\
         Content-Length: {}\r\n\r\n{first}",
        api.token,
        backup.len()
    );
    let mut tcp = TcpStream::connect(server).await.unwrap();
    tcp.write_all(head.as_bytes()).await.unwrap();
    tokio::time::sleep(Duration::from_secs(17)).await;
    tcp.write_all(rest.as_bytes()).await.unwrap();
    let mut answer = String::new();
    tcp.read_to_string(&mut answer).await.unwrap();
    assert!(answer.starts_with("HTTP/1.1 200"), "{answer}");
}

async fn older_backups_get_the_rules_of_new_permissions(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let rules = |backup: &Value, permission: &str| {
        let rules = backup["rules"].as_array().unwrap().iter();
        let mut rules: Vec<_> = rules
            .filter(|r| r["permission"] == permission)
            .map(|r| (r["group_id"].as_u64(), r["channel_id"].as_u64(), r["allow"].as_bool()))
            .collect();
        rules.sort_unstable();
        rules
    };
    let without = |backup: &Value, names: &[&str]| {
        let mut backup = backup.clone();
        let rules = backup["rules"].as_array_mut().unwrap();
        rules.retain(|r| !names.iter().any(|name| r["permission"] == *name));
        backup
    };
    let restore = async |backup: Value| {
        let api = Api::login(server, "Admin").await;
        api.restore(backup).await;
        Api::login(server, "Admin").await.backup().await
    };
    let now = Api::login(server, "Admin").await.backup().await;
    assert!(!rules(&now, "kick").is_empty() && !rules(&now, "share_screen").is_empty());

    // From before both permissions.
    let mut old = without(&now, &["webcam", "priority_speaker"]);
    old.as_object_mut().unwrap().remove("permissions");
    let after = restore(old.clone()).await;
    assert_eq!(rules(&after, "webcam"), rules(&now, "share_screen"));
    assert_eq!(rules(&after, "priority_speaker"), rules(&now, "kick"));

    // If the log shows that somebody took one away, it stays away.
    old["audit_log"] = json!([{ "id": 1, "at": 1, "actor_id": null, "actor": "Admin",
        "action": "set_rule", "target": "Admin", "details": { "permission": "webcam" } }]);
    let after = restore(old).await;
    assert!(rules(&after, "webcam").is_empty());
    assert_eq!(rules(&after, "priority_speaker"), rules(&now, "kick"));

    // Newer backups say which ones there were.
    let after = restore(without(&now, &["webcam", "priority_speaker"])).await;
    assert!(rules(&after, "webcam").is_empty() && rules(&after, "priority_speaker").is_empty());
}

async fn whoever_says_which_server_they_see_has_to_go_on(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = common::start_server_config(None, Some(store), |config| {
        config.public_hosts = vec!["voice.example.org".into()];
    })
    .await;
    let seen = Some(openspeak_protocol::SeenServer {
        key: "of the proxy".into(),
        host: "voice.example.org".into(),
    });
    let login = async |seen: &Option<openspeak_protocol::SeenServer>, name: &str| {
        let mut ws = Signaling::open(server).await;
        ws.seen = seen.clone();
        ws.login(name, None).await
    };
    // An old client is let in, until the same profile has used a new one.
    welcome_of(login(&None, "Pia").await);
    welcome_of(login(&seen, "Pia").await);
    let refused = login(&None, "Pia").await;
    assert_eq!(error_code(refused), ErrorCode::UnsupportedVersion);
    welcome_of(login(&seen, "Pia").await);
    welcome_of(login(&None, "Max").await);
    // One that starts with a new client as well.
    welcome_of(login(&seen, "Zoe").await);
    assert_eq!(error_code(login(&None, "Zoe").await), ErrorCode::UnsupportedVersion);

    // Backups keep it.
    let store = db.open().await;
    let backup = store.backup().await.unwrap();
    let bound = |name: &str| backup.accounts.iter().find(|a| a.name == name).unwrap().bound_login;
    assert!(bound("Pia") && bound("Zoe") && !bound("Max") && !bound("Admin"));
    let api = Api::login(server, "Admin").await;
    api.restore(serde_json::to_value(&backup).unwrap()).await;
    assert_eq!(error_code(login(&None, "Pia").await), ErrorCode::UnsupportedVersion);
    welcome_of(login(&None, "Max").await);
}

async fn refused_logins_leave_nothing_behind(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;

    let mut pia = Signaling::open(server).await;
    welcome_of(pia.login("Pia", None).await);
    let mut max = Signaling::open(server).await;
    welcome_of(max.login("Max", None).await);
    drop(max);
    // Somebody with the name of a person who is there, new or known, gets in neither way.
    let count = api.get("/accounts").await.as_array().unwrap().len();
    let stranger = profile_key("stranger");
    let refused = Signaling::open(server).await.profile_login("Pia", None, &stranger).await;
    assert_eq!(error_code(refused), ErrorCode::NicknameInUse);
    assert_eq!(api.get("/accounts").await.as_array().unwrap().len(), count);
    let known = profile_key("Max");
    let refused = Signaling::open(server).await.profile_login("Pia", None, &known).await;
    assert_eq!(error_code(refused), ErrorCode::NicknameInUse);
    assert!(account_id_or_none(&api, "Max").await.is_some());
}

/// The code an authenticator app shows `steps` times 30 seconds from now.
fn app_code(secret: &str, steps: u64) -> String {
    let secret = two_factor::decode(secret).unwrap();
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap();
    two_factor::code_at(&secret, now.as_secs() + steps * 30)
}

/// Waits until the codes do not change in the next seconds.
async fn settled_codes() {
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap();
    let left = 30 - now.as_secs() % 30;
    if left < 12 {
        tokio::time::sleep(std::time::Duration::from_secs(left)).await;
    }
}

/// The one before, which still counts, so that the present one can come after it.
fn app_code_before(secret: &str) -> String {
    let secret = two_factor::decode(secret).unwrap();
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap();
    two_factor::code_at(&secret, now.as_secs() - 30)
}

async fn wrong_codes_lock_the_account_for_every_address(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;
    let secret = api.ok("POST", "/me/two-factor", Value::Null).await["secret"].clone();
    let secret = secret.as_str().unwrap().to_owned();
    settled_codes().await;
    let body = json!({ "password": PASSWORD, "secret": secret, "code": app_code_before(&secret) });
    api.ok("PUT", "/me/two-factor", body).await;

    let anonymous = Api { server, token: String::new() };
    let login = |code: &str| json!({ "name": "Admin", "password": PASSWORD, "code": code });
    // A right one forgives the wrong ones before.
    for _ in 0..4 {
        assert_eq!(anonymous.err("POST", "/login", login("1")).await, "authentication_failed");
    }
    let right = login(&app_code(&secret, 0));
    let token = anonymous.ok("POST", "/login", right).await["token"].as_str().unwrap().to_owned();
    let api = Api { server, token };

    for _ in 0..5 {
        assert_eq!(anonymous.err("POST", "/login", login("1")).await, "authentication_failed");
    }
    // Fewer failures than an address may have, and now not even the right code counts.
    let right = login(&app_code(&secret, 1));
    assert_eq!(anonymous.err("POST", "/login", right).await, "too_many_attempts");
    // Who is logged in stays so, and reads why.
    let log = api.get("/audit").await;
    let locked: Vec<_> =
        log.as_array().unwrap().iter().filter(|e| e["action"] == "lock_two_factor").collect();
    assert_eq!(locked.len(), 1, "{log}");
    assert_eq!(locked[0]["target"], "Admin");
    assert_eq!(locked[0]["actor_id"], Value::Null);
    assert_eq!(locked[0]["details"]["ip"], "127.0.0.1");
    db.drop().await;
}

async fn guessing_from_many_addresses_gets_slower_but_locks_nobody_out(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_config(None, Some(store), |config| {
        config.trusted_proxies = vec![std::net::Ipv4Addr::LOCALHOST.into()];
    })
    .await;
    // Too long for any password, so that no time goes into hashing it.
    let wrong = "x".repeat(2000);
    let login = async |address: &str, password: &str| {
        let mut ws = Signaling::open_from(server, Some(address)).await;
        match ws.account_login("Admin", password).await {
            ServerMessage::Welcome { .. } => None,
            other => Some(error_code(other)),
        }
    };
    const WRONG: Option<ErrorCode> = Some(ErrorCode::AuthenticationFailed);
    const WAIT: Option<ErrorCode> = Some(ErrorCode::TooManyAttempts);

    assert_eq!(login("192.0.2.1", PASSWORD).await, None);
    for address in ["198.51.100.1", "198.51.100.2"] {
        for _ in 0..10 {
            assert_eq!(login(address, &wrong).await, WRONG);
        }
    }
    // From now on there are only a few attempts from each address,
    for _ in 0..3 {
        assert_eq!(login("198.51.100.3", &wrong).await, WRONG);
    }
    assert_eq!(login("198.51.100.3", PASSWORD).await, WAIT);
    // which leaves some for the owner, wherever they are, and more where they were before.
    assert_eq!(login("203.0.113.1", PASSWORD).await, None);
    for _ in 0..5 {
        assert_eq!(login("192.0.2.1", &wrong).await, WRONG);
    }
    assert_eq!(login("192.0.2.1", PASSWORD).await, None);
    db.drop().await;
}

async fn logins_to_the_web_interface_are_in_the_audit_log(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    let admin = account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let anonymous = Api { server, token: String::new() };
    let wrong = json!({ "name": "Admin", "password": "wrong horse" });
    assert_eq!(anonymous.err("POST", "/login", wrong).await, "authentication_failed");
    let api = Api::login(server, "Admin").await;
    let log = api.get("/audit").await;
    let logins: Vec<_> =
        log.as_array().unwrap().iter().filter(|e| e["action"] == "log_in").collect();
    assert_eq!(logins.len(), 1, "{log}");
    assert_eq!((&logins[0]["actor"], &logins[0]["target"]), (&json!("Admin"), &json!("Admin")));
    assert_eq!(logins[0]["details"], json!({ "account_id": admin, "ip": "127.0.0.1" }));
    db.drop().await;
}

async fn guessing_at_one_way_in_does_not_close_the_others(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(Some("party"), Some(store)).await;
    let guest = async |password: &str| {
        let mut ws = Signaling::open(server).await;
        match ws.login("Anna", Some(password)).await {
            ServerMessage::Welcome { .. } => None,
            other => Some(error_code(other)),
        }
    };
    for _ in 0..10 {
        assert_eq!(guest("guess").await, Some(ErrorCode::AuthenticationFailed));
    }
    assert_eq!(guest("party").await, Some(ErrorCode::TooManyAttempts));

    // The web interface still opens, until somebody guesses there. Too long for any password, so
    // that no time goes into hashing it.
    Api::login(server, "Admin").await;
    let anonymous = Api { server, token: String::new() };
    let wrong = json!({ "name": "Admin", "password": "x".repeat(2000) });
    for _ in 0..10 {
        let refused = anonymous.err("POST", "/login", wrong.clone()).await;
        assert_eq!(refused, "authentication_failed");
    }
    let right = json!({ "name": "Admin", "password": PASSWORD });
    assert_eq!(anonymous.err("POST", "/login", right).await, "too_many_attempts");
    // And so does the voice server for those with an account.
    enter_quietly(server, "Admin").await;
    db.drop().await;
}

async fn administrators_can_add_a_code_from_an_app(kind: Kind) {
    let Some(db) = Database::create(kind).await else { return };
    let store = db.open().await;
    account(&store, "Admin", Some("Admin")).await;
    let server = start_server_with(None, Some(store)).await;
    let api = Api::login(server, "Admin").await;

    // A second administrator, made in the web interface.
    let groups = api.get("/groups").await;
    let admins = groups.as_array().unwrap().iter().find(|g| g["name"] == "Admin").unwrap();
    let body = json!({ "name": "Bea", "password": PASSWORD, "groups": [admins["id"]] });
    api.ok("POST", "/accounts", body).await;
    let bea = Api::login(server, "Bea").await;
    let rights = bea.get("/me").await["permissions"].clone();
    assert!(rights.as_array().unwrap().contains(&json!("manage_permissions")), "{rights}");

    // Setting up: nothing changes until a code from the app confirms the secret.
    let new = api.ok("POST", "/me/two-factor", Value::Null).await;
    let secret = new["secret"].as_str().unwrap().to_owned();
    assert!(new["uri"].as_str().unwrap().starts_with("otpauth://totp/"), "{new}");
    assert!(new["qr"].as_array().is_some_and(|rows| rows.len() >= 21), "{new}");
    assert_eq!(api.get("/me").await["two_factor"], false);
    // Wrong for certain: no code the server could accept around now.
    let near: Vec<_> = (0..5).map(|steps| app_code(&secret, steps)).collect();
    let near = [near, vec![app_code_before(&secret)]].concat();
    let wrong = (0..=9).map(|d| d.to_string().repeat(6)).find(|c| !near.contains(c)).unwrap();
    let body = json!({ "password": PASSWORD, "secret": secret, "code": wrong });
    assert_eq!(api.err("PUT", "/me/two-factor", body).await, "authentication_failed");
    let body = json!({ "password": "wrong horse", "secret": secret, "code": app_code(&secret, 0) });
    assert_eq!(api.err("PUT", "/me/two-factor", body).await, "authentication_failed");
    settled_codes().await;
    let first = app_code_before(&secret);
    let body = json!({ "password": PASSWORD, "secret": secret, "code": first });
    api.ok("PUT", "/me/two-factor", body).await;
    // Like a new password, it ends the logins there were.
    assert_eq!(api.err("GET", "/me", Value::Null).await, "not_authenticated");

    // The password alone is not enough any more, and a code works only once.
    let anonymous = Api { server, token: String::new() };
    let mut login = json!({ "name": "Admin", "password": PASSWORD });
    assert_eq!(anonymous.err("POST", "/login", login.clone()).await, "two_factor_required");
    let (status, _) = anonymous.call("POST", "/login", login.clone()).await;
    assert_eq!(status, 401);
    login["code"] = json!(first);
    assert_eq!(anonymous.err("POST", "/login", login.clone()).await, "authentication_failed");
    login["code"] = json!("12345");
    assert_eq!(anonymous.err("POST", "/login", login.clone()).await, "authentication_failed");
    login["code"] = json!(app_code(&secret, 0));
    let token = anonymous.ok("POST", "/login", login.clone()).await["token"].clone();
    assert_eq!(anonymous.err("POST", "/login", login.clone()).await, "authentication_failed");
    let api = Api { server, token: token.as_str().unwrap().to_owned() };
    assert_eq!(api.get("/me").await["two_factor"], true);
    // The voice client cannot ask for the code.
    let mut ws = Signaling::open(server).await;
    assert_eq!(
        error_code(ws.account_login("Admin", PASSWORD).await),
        ErrorCode::AuthenticationFailed
    );

    // Lost the phone: another administrator turns it off.
    let admin_id = account_id(&bea, "Admin").await;
    let accounts = bea.get("/accounts").await;
    let listed = accounts.as_array().unwrap().iter().find(|a| a["name"] == "Admin").unwrap();
    assert_eq!(listed["two_factor"], true);
    let path = format!("/accounts/{admin_id}/two-factor");
    bea.ok("DELETE", &path, Value::Null).await;
    assert_eq!(bea.err("DELETE", &path, Value::Null).await, "invalid_request");
    let api = Api::login(server, "Admin").await;
    // Nobody turns off their own without a code.
    let bea_id = account_id(&api, "Bea").await;
    assert_eq!(
        bea.err("DELETE", &format!("/accounts/{bea_id}/two-factor"), Value::Null).await,
        "invalid_request"
    );

    // Bea sets up her own, which goes into backups, and turns it off with a code.
    let secret = bea.ok("POST", "/me/two-factor", Value::Null).await["secret"].clone();
    let secret = secret.as_str().unwrap().to_owned();
    settled_codes().await;
    let body = json!({ "password": PASSWORD, "secret": secret, "code": app_code_before(&secret) });
    bea.ok("PUT", "/me/two-factor", body).await;
    // The very same one again later: a new one may be due in between, and that one would do.
    let used = app_code(&secret, 0);
    let login = json!({ "name": "Bea", "password": PASSWORD, "code": used });
    let token = anonymous.ok("POST", "/login", login).await["token"].as_str().unwrap().to_owned();
    let bea = Api { server, token };
    let backup = api.backup().await;
    let saved = backup["accounts"].as_array().unwrap().iter().find(|a| a["name"] == "Bea").unwrap();
    assert!(saved["totp_secret"].is_string(), "{saved}");
    let body = json!({ "password": PASSWORD, "code": used });
    assert_eq!(bea.err("DELETE", "/me/two-factor", body).await, "authentication_failed");
    let body = json!({ "password": PASSWORD, "code": app_code(&secret, 1) });
    bea.ok("DELETE", "/me/two-factor", body).await;
    Api::login(server, "Bea").await;

    // The audit log says what happened, without the secret.
    let log = api.get("/audit").await;
    let changes: Vec<_> = log
        .as_array()
        .unwrap()
        .iter()
        .filter(|e| e["action"] == "set_two_factor")
        .map(|e| (e["target"].clone(), e["details"]["enabled"].clone()))
        .collect();
    let expected = [("Bea", false), ("Bea", true), ("Admin", false), ("Admin", true)];
    assert_eq!(changes, expected.map(|(name, on)| (json!(name), json!(on))));
    db.drop().await;
}

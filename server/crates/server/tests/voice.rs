//! Voice and logins of a server without a database.

mod common;

use std::time::Duration;

use common::{Client, LOBBY, Signaling, TALK, profile_key, say, start_server, start_server_config};
use openspeak_protocol::{ClientMessage, ErrorCode, Permission, ServerMessage};

#[tokio::test]
async fn voice_stays_within_the_channel() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;
    c.join(TALK).await;

    let [b_heard, c_heard] = say(&mut a, b"one", [&mut b, &mut c]).await;
    assert_eq!(b_heard, [(a.id, b"one".to_vec())]);
    assert_eq!(c_heard, []);

    a.join(TALK).await;
    let [b_heard, c_heard] = say(&mut a, b"two", [&mut b, &mut c]).await;
    assert_eq!(b_heard, []);
    assert_eq!(c_heard, [(a.id, b"two".to_vec())]);

    a.run_for(Duration::from_millis(50)).await;
    assert!(a.heard.is_empty(), "speakers must not hear themselves");

    a.join(LOBBY).await;
    let [b_heard, c_heard] = say(&mut a, b"three", [&mut b, &mut c]).await;
    assert_eq!((b_heard.len(), c_heard.len()), (1, 0));
}

#[tokio::test]
async fn browsers_with_another_number_for_opus_talk_to_everybody() {
    let server = start_server(None).await;
    let mut client = Client::connect(server, "client").await;
    let mut firefox = Client::connect_browser(server, "firefox", 109).await;
    let mut other = Client::connect_browser(server, "other", 120).await;

    let heard = say(&mut firefox, b"hello", [&mut client, &mut other]).await;
    assert_eq!(heard, [0; 2].map(|_| vec![(firefox.id, b"hello".to_vec())]));
    let heard = say(&mut client, b"hi", [&mut firefox, &mut other]).await;
    assert_eq!(heard, [0; 2].map(|_| vec![(client.id, b"hi".to_vec())]));
    let heard = say(&mut other, b"hey", [&mut firefox, &mut client]).await;
    assert_eq!(heard, [0; 2].map(|_| vec![(other.id, b"hey".to_vec())]));
}

#[tokio::test]
async fn mute_and_deafen_are_enforced_by_the_server() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;

    a.set_state(true, false).await;
    assert_eq!(say(&mut a, b"muted", [&mut b]).await, [vec![]]);
    a.set_state(false, false).await;
    b.set_state(false, true).await;
    assert_eq!(say(&mut a, b"deaf", [&mut b]).await, [vec![]]);
    b.set_state(false, false).await;
    assert_eq!(say(&mut a, b"hello", [&mut b]).await, [vec![(a.id, b"hello".to_vec())]]);
}

#[tokio::test]
async fn whispers_reach_only_those_they_are_for() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;
    let mut d = Client::connect(server, "d").await;
    for client in [&mut c, &mut d] {
        client.join(TALK).await;
    }

    // Voice that is marked before the server knows for whom is heard by nobody.
    a.whisper = Some(1);
    assert_eq!(say(&mut a, b"early", [&mut b, &mut c, &mut d]).await, [vec![], vec![], vec![]]);

    // One person elsewhere; not the own channel, and not the others over there.
    assert_eq!(a.set_whisper(1, &[c.id], &[]).await, None);
    let [b_heard, c_heard, d_heard] = say(&mut a, b"psst", [&mut b, &mut c, &mut d]).await;
    assert_eq!((b_heard, d_heard), (vec![], vec![]));
    assert_eq!(c_heard, [(a.id, b"psst".to_vec())]);
    assert_eq!(c.whispers, 1);

    // Speaking normally works as before, at once and without telling the server.
    a.whisper = None;
    let heard = say(&mut a, b"aloud", [&mut b, &mut c, &mut d]).await;
    assert_eq!(heard.map(|h| h.len()), [1, 0, 0]);
    assert_eq!(b.whispers, 0);

    // A channel and somebody who is in it as well: nobody hears it twice.
    assert_eq!(a.set_whisper(2, &[b.id, c.id], &[TALK]).await, None);
    a.whisper = Some(2);
    let heard = say(&mut a, b"all of you", [&mut b, &mut c, &mut d]).await;
    assert_eq!(heard.map(|h| h.len()), [1, 1, 1]);
    // What was marked with the previous choice is not for the new one.
    a.whisper = Some(1);
    assert_eq!(say(&mut a, b"late", [&mut b, &mut c, &mut d]).await, [vec![], vec![], vec![]]);

    // It follows who is in the channel, and respects that somebody does not want to hear.
    a.whisper = Some(2);
    d.join(LOBBY).await;
    c.set_state(false, true).await;
    let heard = say(&mut a, b"who is there", [&mut b, &mut c, &mut d]).await;
    assert_eq!(heard.map(|h| h.len()), [1, 0, 0]);
    c.set_state(false, false).await;

    // A microphone that is off is off.
    a.set_state(true, false).await;
    assert_eq!(say(&mut a, b"muted", [&mut b, &mut c]).await, [vec![], vec![]]);
    a.set_state(false, false).await;
    let heard = say(&mut a, b"back", [&mut b, &mut c]).await;
    assert_eq!(heard.map(|h| h.len()), [1, 1]);

    // A refused choice does not leave the previous one in place.
    let many: Vec<_> = (0..65).collect();
    assert_eq!(a.set_whisper(2, &many, &[]).await, Some(ErrorCode::InvalidRequest));
    assert_eq!(say(&mut a, b"too many", [&mut b, &mut c]).await, [vec![], vec![]]);
    assert_eq!(a.set_whisper(3, &[], &[]).await, None);
    a.whisper = Some(3);
    assert_eq!(say(&mut a, b"nobody", [&mut b, &mut c]).await, [vec![], vec![]]);
}

#[tokio::test]
async fn leaving_is_announced() {
    let server = start_server(None).await;
    let mut a = Signaling::open(server).await;
    a.login("a", None).await;
    let b = Client::connect(server, "b").await;
    let b_id = b.id;
    drop(b);
    let left = a
        .recv_until(|m| match m {
            ServerMessage::UserLeft { session_id } => Some(session_id),
            _ => None,
        })
        .await;
    assert_eq!(left, b_id);
}

#[tokio::test]
async fn logins_are_checked() {
    let server = start_server(Some("secret")).await;
    let code = |m| match m {
        ServerMessage::Error { code, .. } => code,
        other => panic!("expected an error, got {other:?}"),
    };

    for password in [None, Some("wrong")] {
        let mut ws = Signaling::open(server).await;
        assert_eq!(code(ws.login("a", password).await), ErrorCode::AuthenticationFailed);
        assert_eq!(ws.recv().await, None, "the connection must be closed");
    }

    let mut ws = Signaling::open(server).await;
    ws.send(&ClientMessage::join(TALK)).await;
    assert_eq!(code(ws.recv().await.unwrap()), ErrorCode::NotAuthenticated);

    let mut first = Signaling::open(server).await;
    assert!(matches!(first.login("Mick", Some("secret")).await, ServerMessage::Welcome { .. }));
    let mut second = Signaling::open(server).await;
    assert_eq!(code(second.login("mick", Some("secret")).await), ErrorCode::NicknameInUse);

    first.send(&ClientMessage::MediaOffer { sdp: "garbage".into(), screen_sound_slots: 0 }).await;
    assert_eq!(first.error().await, ErrorCode::MediaFailed);
    first.send(&ClientMessage::join(99)).await;
    assert_eq!(first.error().await, ErrorCode::UnknownChannel);
}

#[tokio::test]
async fn whoever_connects_again_replaces_the_old_connection() {
    // One place only, which the old connection still takes.
    let server = start_server_config(None, None, |c| c.max_users = 1).await;
    let mut old = Signaling::open(server).await;
    let ServerMessage::Welcome { session_id: old_id, .. } = old.login("Mick", None).await else {
        panic!("not let in");
    };
    let mut new = Signaling::open(server).await;
    match new.login("Mick", None).await {
        ServerMessage::Welcome { session_id, users, .. } => {
            assert_ne!(session_id, old_id);
            assert_eq!(users.len(), 1, "{users:?}");
        }
        other => panic!("not let in: {other:?}"),
    }
    // Final for its client, or both would go on for ever.
    assert_eq!(old.error().await, ErrorCode::Kicked);
    assert_eq!(old.recv().await, None, "the connection must be closed");
    // Another profile with that name does not.
    let mut other = Signaling::open(server).await;
    match other.profile_login("Mick", None, &profile_key("somebody else")).await {
        ServerMessage::Error { code, .. } => assert_eq!(code, ErrorCode::ServerFull),
        other => panic!("{other:?}"),
    }
    new.send(&ClientMessage::Ping { id: 1 }).await;
    new.recv_until(|m| matches!(m, ServerMessage::Pong { .. }).then_some(())).await;
}

#[tokio::test]
async fn temporary_channels_live_as_long_as_somebody_is_in_them() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;

    let create = ClientMessage::temporary_channel("Den", None);
    a.ws.send(&create).await;
    let den =
        b.ws.recv_until(|m| match m {
            ServerMessage::ChannelCreated { channel } => Some(channel),
            _ => None,
        })
        .await;
    assert!(den.temporary && den.name == "Den");
    a.await_own(|m| matches!(m, ServerMessage::UserMoved { .. })).await;
    b.join(den.id).await;
    assert_eq!(say(&mut a, b"hi", [&mut b]).await, [vec![(a.id, b"hi".to_vec())]]);

    a.join(LOBBY).await;
    b.join(LOBBY).await;
    let removed = |m| match m {
        ServerMessage::ChannelRemoved { channel_id } => Some(channel_id),
        _ => None,
    };
    assert_eq!(b.ws.recv_until(removed).await, den.id);
    b.ws.send(&ClientMessage::join(den.id)).await;
    assert_eq!(b.ws.error().await, ErrorCode::UnknownChannel);

    // Everything that is stored needs rights that nobody has without a database.
    for message in [
        ClientMessage::CreateChannel {
            name: "Den".into(),
            temporary: false,
            parent_id: None,
            password: None,
        },
        ClientMessage::DeleteChannel { channel_id: TALK },
        ClientMessage::Kick { session_id: b.id, reason: String::new() },
        ClientMessage::Ban { session_id: b.id, reason: String::new(), minutes: None },
        ClientMessage::MoveUser { session_id: b.id, channel_id: TALK },
    ] {
        a.ws.send(&message).await;
        assert_eq!(a.ws.error().await, ErrorCode::PermissionDenied, "{message:?}");
    }
}

#[tokio::test]
async fn temporary_channels_can_have_a_password() {
    let server = start_server(None).await;
    let mut a = Signaling::open(server).await;
    let ServerMessage::Welcome { session_id: a_id, temporary_passwords: true, .. } =
        a.login("a", None).await
    else {
        panic!("no passwords for temporary channels")
    };
    let mut b = Signaling::open(server).await;
    let ServerMessage::Welcome { session_id: b_id, .. } = b.login("b", None).await else {
        panic!("not welcome")
    };
    let create = |name: &str, temporary, password: &str| ClientMessage::CreateChannel {
        name: name.into(),
        temporary,
        parent_id: None,
        password: Some(password.into()),
    };
    let created = |m| match m {
        ServerMessage::ChannelCreated { channel } => Some(channel),
        ServerMessage::Error { code, .. } => panic!("{code:?}"),
        _ => None,
    };
    let moved = |m| match m {
        ServerMessage::UserMoved { session_id, channel_id } => Some((session_id, channel_id)),
        ServerMessage::Error { code, .. } => panic!("{code:?}"),
        _ => None,
    };
    let join = |channel_id, password: &str| ClientMessage::Join {
        channel_id,
        password: Some(password.into()),
    };

    // Bad ones are refused, and others than temporary channels get none this way.
    for wrong in [create("Den", true, "abc"), create("Den", false, "sesame")] {
        a.send(&wrong).await;
        assert_eq!(a.error().await, ErrorCode::InvalidRequest, "{wrong:?}");
    }
    a.send(&create("Den", true, "sesame")).await;
    let den = b.recv_until(created).await;
    assert!(den.temporary && den.password && den.name == "Den");
    assert_eq!(a.recv_until(moved).await, (a_id, den.id));
    // Nobody but those who know it gets in, which clients are told in advance.
    let may_join = |m| match m {
        ServerMessage::Permissions { channels, .. } => {
            let there = channels.iter().find(|c| c.channel_id == den.id);
            Some(there.is_none_or(|c| c.permissions.contains(&Permission::Join)))
        }
        ServerMessage::UserMoved { session_id, .. } if session_id == b_id => panic!("too late"),
        _ => None,
    };
    assert!(!b.recv_until(may_join).await);
    for wrong in [ClientMessage::join(den.id), join(den.id, ""), join(den.id, "Sesame")] {
        b.send(&wrong).await;
        assert_eq!(b.error().await, ErrorCode::ChannelPassword, "{wrong:?}");
    }
    b.send(&join(den.id, "sesame")).await;
    assert!(b.recv_until(may_join).await);
    assert_eq!(b.recv_until(moved).await, (b_id, den.id));
    // Once is enough, and whoever has chosen it never needs it.
    for (ws, id) in [(&mut a, a_id), (&mut b, b_id)] {
        for channel in [LOBBY, den.id] {
            ws.send(&ClientMessage::join(channel)).await;
            assert_eq!(ws.recv_until(|m| moved(m).filter(|(who, _)| *who == id)).await.1, channel);
        }
    }

    // An empty one is none.
    a.send(&create("Open", true, "")).await;
    let open = b.recv_until(created).await;
    assert!(!open.password);
    b.send(&ClientMessage::join(open.id)).await;
    assert_eq!(b.recv_until(|m| moved(m).filter(|(who, _)| *who == b_id)).await.1, open.id);
}

#[tokio::test]
async fn guessing_passwords_is_limited() {
    let server = start_server(Some("secret")).await;
    let mut codes = vec![];
    for _ in 0..11 {
        let mut ws = Signaling::open(server).await;
        let ServerMessage::Error { code, .. } = ws.login("a", Some("guess")).await else {
            panic!("let in");
        };
        codes.push(code);
    }
    assert_eq!(codes[9], ErrorCode::AuthenticationFailed);
    assert_eq!(codes[10], ErrorCode::TooManyAttempts);
}

/// The text messages that arrived before the server answered the last request.
async fn texts(ws: &mut Signaling) -> Vec<(u32, String)> {
    // Asking for something impossible: the error comes after everything sent before.
    ws.send(&ClientMessage::join(99)).await;
    let mut texts = vec![];
    loop {
        match ws.recv().await.expect("connection closed") {
            ServerMessage::ChannelMessage { from, text, .. }
            | ServerMessage::PrivateMessage { from, text, .. } => texts.push((from, text)),
            ServerMessage::Error { code, .. } => {
                assert_eq!(code, ErrorCode::UnknownChannel);
                return texts;
            }
            _ => {}
        }
    }
}

#[tokio::test]
async fn text_reaches_only_those_it_is_for() {
    let server = start_server(None).await;
    let mut people = vec![];
    for name in ["a", "b", "c"] {
        let mut ws = Signaling::open(server).await;
        let ServerMessage::Welcome { session_id, .. } = ws.login(name, None).await else {
            panic!("not let in");
        };
        people.push((session_id, ws));
    }
    let [(a_id, mut a), (b_id, mut b), (c_id, mut c)] = people.try_into().ok().unwrap();
    c.send(&ClientMessage::join(TALK)).await;
    c.recv_until(|m| matches!(m, ServerMessage::UserMoved { .. }).then_some(())).await;

    let to_channel = |channel_id, text: &str| ClientMessage::SendChannelMessage {
        channel_id,
        text: text.into(),
    };
    let to_user = |session_id, text: &str| ClientMessage::SendPrivateMessage {
        session_id,
        text: text.into(),
    };
    a.send(&to_channel(LOBBY, " hello\u{202E}\r\nyou ")).await;
    let hello = vec![(a_id, "hello\nyou".to_owned())];
    assert_eq!(texts(&mut a).await, hello);
    assert_eq!(texts(&mut b).await, hello);
    assert_eq!(texts(&mut c).await, []);

    a.send(&to_user(c_id, "psst")).await;
    let psst = vec![(a_id, "psst".to_owned())];
    assert_eq!(texts(&mut a).await, psst);
    assert_eq!(texts(&mut b).await, []);
    assert_eq!(texts(&mut c).await, psst);

    let too_long = "x".repeat(2001);
    for (message, code) in [
        (to_channel(TALK, "from outside"), ErrorCode::UnknownChannel),
        (to_channel(LOBBY, " \n "), ErrorCode::InvalidRequest),
        (to_channel(LOBBY, &too_long), ErrorCode::InvalidRequest),
        (to_user(a_id, "to myself"), ErrorCode::NotFound),
        (to_user(99, "nobody"), ErrorCode::NotFound),
    ] {
        a.send(&message).await;
        assert_eq!(a.error().await, code, "{message:?}");
    }
    assert_eq!(texts(&mut b).await, []);
    assert_eq!(texts(&mut c).await, []);

    // Flooding is stopped, and only for the one who does it.
    for n in 0..15 {
        b.send(&to_channel(LOBBY, &n.to_string())).await;
    }
    assert_eq!(b.error().await, ErrorCode::TooManyMessages);
    let received = texts(&mut a).await;
    assert!((10..15).contains(&received.len()), "{received:?}");
    a.send(&to_user(b_id, "calm down")).await;
    assert_eq!(texts(&mut a).await, [(a_id, "calm down".to_owned())]);
}

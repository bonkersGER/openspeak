//! Whoever floods the server is disconnected, or refused, and everybody else goes on.

mod common;

use common::{Client, LOBBY, Signaling, profile_key, start_server, start_server_config};
use openspeak_protocol::{ClientMessage, ErrorCode, ServerMessage};

/// Reads until the server closes the connection; the last error is why.
async fn closed_because(ws: &mut Signaling) -> Option<ErrorCode> {
    let mut last = None;
    while let Some(message) = ws.recv().await {
        if let ServerMessage::Error { code, .. } = message {
            last = Some(code);
        }
    }
    last
}

#[tokio::test]
async fn muting_on_and_off_again_and_again_disconnects() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let a_id = a.id;

    // People toggle a few times; this is a script.
    for n in 0..40 {
        let muted = n % 2 == 0;
        a.ws.send(&ClientMessage::SetState { muted, deafened: false, away: false }).await;
    }
    assert_eq!(closed_because(&mut a.ws).await, Some(ErrorCode::Flooding));

    // The others were told about some of it, then that it left.
    let mut told = 0;
    b.ws.recv_until(|m| match m {
        ServerMessage::UserState { session_id, .. } if session_id == a_id => {
            told += 1;
            None
        }
        ServerMessage::UserLeft { session_id } if session_id == a_id => Some(()),
        _ => None,
    })
    .await;
    assert!((1..=20).contains(&told), "{told} changes reached the others");

    // Nothing else changes for them.
    b.set_state(true, false).await;
}

#[tokio::test]
async fn saying_the_same_again_and_again_is_not_a_change() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    for _ in 0..40 {
        a.ws.send(&ClientMessage::SetState { muted: false, deafened: false, away: false }).await;
    }
    // Still connected.
    a.set_state(true, false).await;
}

#[tokio::test]
async fn too_many_messages_of_any_kind_disconnect() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    // Each only gets an error, but there are far too many.
    for _ in 0..250 {
        a.ws.send(&ClientMessage::Join { channel_id: 99 }).await;
    }
    assert_eq!(closed_because(&mut a.ws).await, Some(ErrorCode::Flooding));
    b.set_state(true, false).await;
}

#[tokio::test]
async fn temporary_channels_count_as_changing_the_channel() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    // The default allows five changes in 30 seconds.
    let mut created = 0;
    let refused = loop {
        let den =
            ClientMessage::CreateChannel { name: "Den".into(), temporary: true, parent_id: None };
        a.ws.send(&den).await;
        let a_id = a.id;
        let outcome =
            a.ws.recv_until(|m| match m {
                ServerMessage::UserMoved { session_id, .. } if session_id == a_id => Some(None),
                ServerMessage::Error { code, .. } => Some(Some(code)),
                _ => None,
            })
            .await;
        match outcome {
            None => created += 1,
            Some(code) => break code,
        }
        assert!(created <= 5, "more temporary channels than changes allowed");
    };
    assert_eq!(refused, ErrorCode::TooManyChannelChanges);
    assert_eq!(created, 5);
    // Joining is limited the same way, as it was already used up.
    a.ws.send(&ClientMessage::Join { channel_id: LOBBY }).await;
    assert_eq!(a.ws.error().await, ErrorCode::TooManyChannelChanges);
}

/// Logs in with a name and the profile of `person`; the code if that is refused.
async fn enter(
    server: std::net::SocketAddr,
    address: Option<&str>,
    name: &str,
    person: &str,
) -> Result<Signaling, ErrorCode> {
    let mut ws = Signaling::open_from(server, address).await;
    match ws.profile_login(name, None, &profile_key(person)).await {
        ServerMessage::Welcome { .. } => Ok(ws),
        ServerMessage::Error { code, .. } => Err(code),
        other => panic!("{other:?}"),
    }
}

#[tokio::test]
async fn one_person_is_connected_only_so_often() {
    let server = start_server_config(None, None, |c| c.max_per_person = 2).await;
    let mut desk = enter(server, None, "Pia", "Pia").await.unwrap();
    let _laptop = enter(server, None, "Pia 2", "Pia").await.unwrap();
    assert_eq!(enter(server, None, "Pia 3", "Pia").await.err(), Some(ErrorCode::ServerFull));
    // The limit is for each person.
    let _ben = enter(server, None, "Ben", "Ben").await.unwrap();
    // Connecting again still replaces the own old connection.
    let _desk = enter(server, None, "Pia", "Pia").await.unwrap();
    assert_eq!(closed_because(&mut desk).await, Some(ErrorCode::Kicked));
    assert_eq!(enter(server, None, "Pia 3", "Pia").await.err(), Some(ErrorCode::ServerFull));

    let server = start_server_config(None, None, |c| c.max_per_person = 0).await;
    let mut inside = vec![];
    for n in 0..8 {
        inside.push(enter(server, None, &format!("Pia {n}"), "Pia").await.unwrap());
    }
}

#[tokio::test]
async fn an_address_can_have_a_limit() {
    let server = start_server_config(None, None, |c| {
        c.trusted_proxies = vec![[127, 0, 0, 1].into()];
        c.max_per_address = 2;
    })
    .await;
    let (one, other) = (Some("203.0.113.5"), Some("198.51.100.7"));
    let _a = enter(server, one, "a", "a").await.unwrap();
    let _b = enter(server, one, "b", "b").await.unwrap();
    assert_eq!(enter(server, one, "c", "c").await.err(), Some(ErrorCode::ServerFull));
    let _c = enter(server, other, "c", "c").await.unwrap();
    // Coming back is not one more, and this computer has no limit.
    let _a = enter(server, one, "a", "a").await.unwrap();
    for name in ["d", "e", "f"] {
        enter(server, None, name, name).await.unwrap();
    }
}

#[tokio::test]
async fn several_connections_do_not_bring_more_changes() {
    let server = start_server(None).await;
    let mut a = enter(server, None, "a", "a").await.unwrap();
    let mut again = enter(server, None, "a 2", "a").await.unwrap();
    let mut b = Client::connect(server, "b").await;
    // Each alone would be within the limit.
    for ws in [&mut a, &mut again] {
        for n in 0..15 {
            let muted = n % 2 == 0;
            ws.send(&ClientMessage::SetState { muted, deafened: false, away: false }).await;
        }
    }
    let left = |m| match m {
        ServerMessage::UserLeft { session_id } => Some(session_id),
        _ => None,
    };
    b.ws.recv_until(left).await;
    b.set_state(true, false).await;
}

#[tokio::test]
async fn one_address_does_not_take_the_last_places() {
    let server = start_server_config(None, None, |c| {
        c.trusted_proxies = vec![[127, 0, 0, 1].into()];
        c.max_users = 12;
    })
    .await;
    let enter = async |name: String, address: &str| {
        let mut ws = Signaling::open_from(server, Some(address)).await;
        match ws.login(&name, None).await {
            ServerMessage::Welcome { .. } => Ok(ws),
            ServerMessage::Error { code, .. } => Err(code),
            other => panic!("{other:?}"),
        }
    };
    let mut inside = vec![];
    // Three quarters are for anybody, also for a party behind one router.
    for n in 0..9 {
        inside.push(enter(format!("script {n}"), "203.0.113.5").await.unwrap());
    }
    assert_eq!(enter("script 9".into(), "203.0.113.5").await.err(), Some(ErrorCode::ServerFull));
    // The others still get in, as many as there are places.
    for n in 0..3 {
        inside.push(enter(format!("guest {n}"), "198.51.100.7").await.unwrap());
    }
    assert_eq!(enter("late".into(), "198.51.100.8").await.err(), Some(ErrorCode::ServerFull));
}

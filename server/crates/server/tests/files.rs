//! Files go directly between clients. The server only passes on offers and signals.

mod common;

use common::{LOBBY, Signaling, TALK, start_server};
use openspeak_protocol::{ClientMessage, ErrorCode, IceServer, ServerMessage};
use serde_json::json;
use tokio::net::UdpSocket;

async fn enter(server: std::net::SocketAddr, name: &str) -> (Signaling, u32) {
    let mut ws = Signaling::open(server).await;
    let ServerMessage::Welcome { session_id, files, .. } = ws.login(name, None).await else {
        panic!("not let in");
    };
    assert!(files);
    (ws, session_id)
}

/// Everything received until the server has answered a later request, which fails.
async fn received(ws: &mut Signaling) -> Vec<ServerMessage> {
    ws.send(&ClientMessage::join(99)).await;
    let mut all = vec![];
    loop {
        match ws.recv().await.unwrap() {
            ServerMessage::Error { code: ErrorCode::UnknownChannel, .. } => return all,
            message => all.push(message),
        }
    }
}

fn offers(messages: &[ServerMessage]) -> Vec<(u32, String)> {
    messages
        .iter()
        .filter_map(|m| match m {
            ServerMessage::FileOffered { offer_id, name, .. } => Some((*offer_id, name.clone())),
            _ => None,
        })
        .collect()
}

fn offer(channel_id: Option<u32>, to: Option<u32>, name: &str) -> ClientMessage {
    ClientMessage::OfferFile {
        channel_id,
        session_id: to,
        name: name.into(),
        size: 1234,
        token: 7,
        folder: false,
    }
}

#[tokio::test]
async fn a_folder_is_offered_as_one() {
    let server = start_server(None).await;
    let (mut anna, _) = enter(server, "anna").await;
    let (mut ben, _) = enter(server, "ben").await;
    received(&mut anna).await;
    let folder = ClientMessage::OfferFile {
        channel_id: Some(LOBBY),
        session_id: None,
        name: "Fotos".into(),
        size: 5_000_000,
        token: 1,
        folder: true,
    };
    anna.send(&folder).await;
    received(&mut anna).await;
    let offered = received(&mut ben).await.into_iter().find_map(|m| match m {
        ServerMessage::FileOffered { name, size, folder, .. } => Some((name, size, folder)),
        _ => None,
    });
    assert_eq!(offered, Some(("Fotos".into(), 5_000_000, true)));
}

#[tokio::test]
async fn offers_reach_the_channel_and_accepting_connects_two() {
    let server = start_server(None).await;
    let (mut anna, anna_id) = enter(server, "anna").await;
    let (mut ben, ben_id) = enter(server, "ben").await;
    let (mut cleo, _) = enter(server, "cleo").await;
    cleo.send(&ClientMessage::join(TALK)).await;
    received(&mut cleo).await;
    received(&mut anna).await;
    received(&mut ben).await;

    anna.send(&offer(Some(LOBBY), None, "../bericht.pdf")).await;
    let confirmed = received(&mut anna).await;
    let sent = offers(&confirmed);
    assert_eq!(sent.iter().map(|(_, n)| n.as_str()).collect::<Vec<_>>(), ["_bericht.pdf"]);
    let id = sent[0].0;
    // Only the sender learns which of its files is meant.
    let token = |messages: &[ServerMessage]| {
        messages.iter().find_map(|m| match m {
            ServerMessage::FileOffered { token, .. } => Some(*token),
            _ => None,
        })
    };
    assert_eq!(token(&confirmed), Some(Some(7)));
    let for_ben = received(&mut ben).await;
    assert_eq!((offers(&for_ben), token(&for_ben)), (sent, Some(None)));
    assert_eq!(offers(&received(&mut cleo).await), []);

    // Only those it was offered to may accept it.
    cleo.send(&ClientMessage::AcceptFile { offer_id: id }).await;
    assert_eq!(cleo.error().await, ErrorCode::NotFound);
    let signal = json!({ "sdp": "v=0" });
    let to_anna =
        ClientMessage::FileSignal { offer_id: id, session_id: anna_id, signal: signal.clone() };
    ben.send(&to_anna).await;
    assert_eq!(ben.error().await, ErrorCode::NotFound);

    ben.send(&ClientMessage::AcceptFile { offer_id: id }).await;
    let peer = |m| match m {
        ServerMessage::FilePeer { offer_id, session_id, sending, ice } => {
            Some((offer_id, session_id, sending, ice))
        }
        _ => None,
    };
    let (_, to, sending, ice) = anna.recv_until(peer).await;
    assert_eq!((to, sending), (ben_id, true));
    let (_, from, sending, ben_ice) = ben.recv_until(peer).await;
    assert_eq!((from, sending), (anna_id, false));
    // Without relay ports, only STUN.
    assert!(matches!(&ice[..], [IceServer { username: None, .. }]));
    assert_eq!(ice, ben_ice);

    ben.send(&to_anna).await;
    let signals = |m| match m {
        ServerMessage::FileSignal { offer_id, from, signal } => Some((offer_id, from, signal)),
        _ => None,
    };
    assert_eq!(anna.recv_until(signals).await, (id, ben_id, signal.clone()));
    anna.send(&ClientMessage::FileSignal { offer_id: id, session_id: ben_id, signal }).await;
    assert_eq!(ben.recv_until(signals).await.1, anna_id);

    // Nothing larger than what connecting takes, also not a list that is only short as text.
    for large in [json!("x".repeat(20_000)), json!(vec![0; 1000]), json!([[[vec![0; 40]]]])] {
        let signal = ClientMessage::FileSignal { offer_id: id, session_id: ben_id, signal: large };
        anna.send(&signal).await;
        assert_eq!(anna.error().await, ErrorCode::InvalidRequest);
    }

    // The STUN server tells a client its address.
    let stun = UdpSocket::bind("127.0.0.1:0").await.unwrap();
    let mut request = vec![0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42];
    request.extend([7; 12]);
    stun.send_to(&request, &ice[0].address).await.unwrap();
    let mut answer = [0; 512];
    let (length, _) =
        tokio::time::timeout(common::WAIT, stun.recv_from(&mut answer)).await.unwrap().unwrap();
    assert!(length >= 20);
    assert_eq!(answer[..2], [1, 1], "a binding success response");
    assert_eq!(answer[8..20], [7; 12]);
}

#[tokio::test]
async fn withdrawn_offers_end_but_running_transfers_go_on() {
    let server = start_server(None).await;
    let (mut anna, _) = enter(server, "anna").await;
    let (mut ben, ben_id) = enter(server, "ben").await;
    let (mut cleo, cleo_id) = enter(server, "cleo").await;
    received(&mut anna).await;
    anna.send(&offer(Some(LOBBY), None, "a.txt")).await;
    let id = offers(&received(&mut anna).await)[0].0;
    received(&mut cleo).await;
    ben.send(&ClientMessage::AcceptFile { offer_id: id }).await;
    received(&mut ben).await;

    anna.send(&ClientMessage::CancelFile { offer_id: id }).await;
    let cancelled = |m| matches!(m, ServerMessage::FileCancelled { .. }).then_some(());
    cleo.recv_until(cancelled).await;
    cleo.send(&ClientMessage::AcceptFile { offer_id: id }).await;
    assert_eq!(cleo.error().await, ErrorCode::NotFound);
    let signal = ClientMessage::FileSignal { offer_id: id, session_id: ben_id, signal: json!(1) };
    anna.send(&signal).await;
    assert!(received(&mut anna).await.iter().all(|m| !matches!(m, ServerMessage::Error { .. })));
    let to_cleo = ClientMessage::FileSignal { offer_id: id, session_id: cleo_id, signal: json!(1) };
    anna.send(&to_cleo).await;
    assert_eq!(anna.error().await, ErrorCode::NotFound);

    // Leaving withdraws everything.
    anna.send(&offer(None, Some(ben_id), "b.txt")).await;
    received(&mut anna).await;
    drop(anna);
    ben.recv_until(cancelled).await;
}

#[tokio::test]
async fn nobody_makes_a_sender_connect_without_end() {
    let server = start_server(None).await;
    let (mut anna, _) = enter(server, "anna").await;
    let (mut ben, ben_id) = enter(server, "ben").await;
    anna.send(&offer(None, Some(ben_id), "a.txt")).await;
    let id = offers(&received(&mut anna).await)[0].0;
    for _ in 0..12 {
        ben.send(&ClientMessage::AcceptFile { offer_id: id }).await;
    }
    assert_eq!(ben.error().await, ErrorCode::InvalidRequest);
    let peers = received(&mut anna).await;
    let peers = peers.iter().filter(|m| matches!(m, ServerMessage::FilePeer { .. })).count();
    assert_eq!(peers, 5);
}

#[tokio::test]
async fn offers_must_make_sense() {
    let server = start_server(None).await;
    let (mut anna, anna_id) = enter(server, "anna").await;
    let (_ben, ben_id) = enter(server, "ben").await;
    for (message, code) in [
        (offer(Some(LOBBY), Some(ben_id), "x"), ErrorCode::InvalidRequest),
        (offer(None, None, "x"), ErrorCode::InvalidRequest),
        (offer(Some(TALK), None, "x"), ErrorCode::UnknownChannel),
        (offer(None, Some(anna_id), "x"), ErrorCode::NotFound),
        (offer(None, Some(ben_id), " "), ErrorCode::InvalidRequest),
        (
            ClientMessage::OfferFile {
                channel_id: None,
                session_id: Some(ben_id),
                name: "x".into(),
                size: 0,
                token: 0,
                folder: false,
            },
            ErrorCode::InvalidRequest,
        ),
        (ClientMessage::AcceptFile { offer_id: 42 }, ErrorCode::NotFound),
        (ClientMessage::CancelFile { offer_id: 42 }, ErrorCode::NotFound),
    ] {
        anna.send(&message).await;
        assert_eq!(anna.error().await, code, "{message:?}");
    }
}

//! Users who are away are moved to the AFK channel, and back when they return.

mod common;

use common::{AFK, Client, LOBBY, TALK, start_server};
use openspeak_protocol::{ClientMessage, ErrorCode, ServerMessage};

async fn set_away(client: &mut Client, away: bool) {
    client.ws.send(&ClientMessage::SetState { muted: false, deafened: false, away }).await;
}

/// Where the client has been moved to since the last call, in this order.
async fn moves(client: &mut Client) -> Vec<u32> {
    // Asking for something impossible: the error comes after everything else.
    client.ws.send(&ClientMessage::join(99)).await;
    let me = client.id;
    let mut moves = vec![];
    client
        .ws
        .recv_until(|m| match m {
            ServerMessage::UserMoved { session_id, channel_id } if session_id == me => {
                moves.push(channel_id);
                None
            }
            ServerMessage::Error { code: ErrorCode::UnknownChannel, .. } => Some(()),
            _ => None,
        })
        .await;
    moves
}

#[tokio::test]
async fn away_users_go_to_the_afk_channel_and_come_back() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    a.join(TALK).await;

    set_away(&mut a, true).await;
    let id = a.id;
    let away =
        b.ws.recv_until(|m| match m {
            ServerMessage::UserState { session_id, away, .. } if session_id == id => Some(away),
            _ => None,
        })
        .await;
    assert!(away);
    assert_eq!(moves(&mut a).await, [AFK]);
    // Saying it again changes nothing.
    set_away(&mut a, true).await;
    assert_eq!(moves(&mut a).await, [] as [u32; 0]);

    set_away(&mut a, false).await;
    assert_eq!(moves(&mut a).await, [TALK]);
}

#[tokio::test]
async fn whoever_moves_while_away_stays_there() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    a.join(TALK).await;
    set_away(&mut a, true).await;
    assert_eq!(moves(&mut a).await, [AFK]);
    a.join(LOBBY).await;
    set_away(&mut a, false).await;
    assert_eq!(moves(&mut a).await, [] as [u32; 0]);

    // Nobody is moved who is in the AFK channel already.
    a.join(AFK).await;
    set_away(&mut a, true).await;
    set_away(&mut a, false).await;
    assert_eq!(moves(&mut a).await, [] as [u32; 0]);
}

#[tokio::test]
async fn sharers_stay_and_gone_channels_stay_gone() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    a.ws.send(&ClientMessage::SetSharing { sharing: true }).await;
    set_away(&mut a, true).await;
    assert_eq!(moves(&mut a).await, [] as [u32; 0]);
    a.ws.send(&ClientMessage::SetSharing { sharing: false }).await;
    set_away(&mut a, false).await;

    // A temporary channel disappears with the last user, so there is no way back.
    let den = ClientMessage::CreateChannel { name: "Den".into(), temporary: true, parent_id: None };
    a.ws.send(&den).await;
    let [_] = moves(&mut a).await[..] else { panic!("not moved to the new channel") };
    set_away(&mut a, true).await;
    assert_eq!(moves(&mut a).await, [AFK]);
    set_away(&mut a, false).await;
    assert_eq!(moves(&mut a).await, [] as [u32; 0]);
}

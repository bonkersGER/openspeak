//! Clients find a server in the local network by asking for it.

mod common;

use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::time::Duration;

use common::{Signaling, WAIT, start_server_config};
use openspeak_protocol::ServerMessage;
use openspeak_server::detect_ip;
use openspeak_server::discovery::Discovery;
use openspeak_server::tls::{Identity, Tls};
use serde_json::{Value, json};
use tokio::net::UdpSocket;
use tokio::time::timeout;

/// Asks as clients do, with a datagram of `length` bytes.
async fn ask(client: &UdpSocket, place: SocketAddr, id: &str, length: usize) {
    let bare = json!({"openspeak": "find", "id": id, "padding": ""}).to_string().len();
    let padding = "x".repeat(length - bare);
    let question = json!({"openspeak": "find", "id": id, "padding": padding}).to_string();
    assert_eq!(question.len(), length);
    client.send_to(question.as_bytes(), place).await.unwrap();
}

async fn answer(client: &UdpSocket) -> (Value, SocketAddr) {
    let mut buffer = [0; 2048];
    let received = timeout(WAIT, client.recv_from(&mut buffer)).await;
    let (length, from) = received.expect("no answer").unwrap();
    assert!(length <= 512, "{length}");
    (serde_json::from_slice(&buffer[..length]).unwrap(), from)
}

/// A server that listens for questions on loopback, where nobody else hears them.
async fn start(tls: bool) -> (SocketAddr, SocketAddr, SocketAddr, Identity) {
    let identity = Identity::make(None).unwrap();
    let own = if tls { Some(Tls::new(&identity, false).await.unwrap()) } else { None };
    let questions = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let answers = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let (place, from) = (questions.local_addr().unwrap(), answers.local_addr().unwrap());
    let server = start_server_config(None, None, |config| {
        config.name = "LAN-Party \"Süd\"".into();
        config.tls = own;
        config.discovery = Some(Discovery { questions, answers: Some(answers), port: 4711 });
    })
    .await;
    (server, place, from, identity)
}

#[tokio::test]
async fn a_server_answers_who_looks_for_it() {
    let (server, place, answers, identity) = start(true).await;
    let client = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();

    ask(&client, place, "first", 512).await;
    let (found, from) = answer(&client).await;
    assert_eq!(from, answers, "clients connect to where the answer comes from");
    let expected = json!({
        "openspeak": "here", "id": "first", "name": "LAN-Party \"Süd\"", "port": 4711,
        "key": identity.fingerprint(), "people": 0,
    });
    assert_eq!(found, expected);

    let mut anna = Signaling::open(server).await;
    let welcome = anna.login("Anna", None).await;
    assert!(matches!(welcome, ServerMessage::Welcome { .. }), "{welcome:?}");
    // The answer is made up anew once a second.
    tokio::time::sleep(Duration::from_millis(1100)).await;
    // What is no question gets no answer, so the next one belongs to the question after it.
    client.send_to(b"{}", place).await.unwrap();
    client.send_to(&[0; 60_000], place).await.unwrap();
    ask(&client, place, "short", 511).await;
    ask(&client, place, "second", 700).await;
    let (found, _) = answer(&client).await;
    assert_eq!((&found["id"], &found["people"]), (&json!("second"), &json!(1)));
}

#[tokio::test]
async fn the_answer_goes_to_where_the_client_says_it_is() {
    let ip = detect_ip().await;
    if ip.is_loopback() || !matches!(ip, IpAddr::V4(ip) if ip.is_private()) {
        eprintln!("no private address here");
        return;
    }
    let tls = Tls::new(&Identity::make(None).unwrap(), false).await.unwrap();
    let questions = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).await.unwrap();
    let place = SocketAddr::from((Ipv4Addr::LOCALHOST, questions.local_addr().unwrap().port()));
    start_server_config(None, None, |config| {
        config.tls = Some(tls);
        config.discovery = Some(Discovery { questions, answers: None, port: 9870 });
    })
    .await;
    // As Docker does it, which passes a question on with an address of its own.
    let docker = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let client = UdpSocket::bind((ip, 0)).await.unwrap();
    let question = json!({
        "openspeak": "find", "id": "first", "reply_to": client.local_addr().unwrap(),
        "padding": "x".repeat(500),
    });
    docker.send_to(question.to_string().as_bytes(), place).await.unwrap();
    let (found, _) = answer(&client).await;
    assert_eq!(found["id"], json!("first"));
}

#[tokio::test]
async fn a_server_without_a_certificate_of_its_own_stays_silent() {
    let (_, place, _, _) = start(false).await;
    let client = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    ask(&client, place, "first", 512).await;
    let silent = timeout(Duration::from_millis(500), client.recv_from(&mut [0; 2048])).await;
    assert!(silent.is_err(), "{silent:?}");
}

#[tokio::test]
async fn only_servers_that_others_reach_listen_for_questions() {
    for listen in ["127.0.0.1:9870", "[::1]:9870", "[fd00::1]:9870"] {
        assert!(Discovery::bind(listen.parse().unwrap()).await.unwrap().is_none(), "{listen}");
    }
}

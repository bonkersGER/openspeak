//! From where the web interface and the API may be used, see `--admin-from`.

mod common;

use std::net::SocketAddr;

use common::{start_server, start_server_config};
use openspeak_server::Config;
use openspeak_server::tls::{Identity, Tls};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;

/// What only those who manage the server need, and what everybody does.
const MANAGING: [&str; 6] = [
    "GET /admin",
    "GET /admin/",
    "GET /admin/index.html",
    "GET /api/v1/me",
    "POST /api/v1/login",
    "POST /api/v1/restore",
];
const FOR_ALL: [&str; 4] = ["GET /", "GET /talk/", "GET /healthz", "POST /api/v1/messages"];

/// With a certificate, though the tests come without encryption, as this machine may.
async fn start(change: impl FnOnce(&mut Config)) -> SocketAddr {
    let tls = Tls::new(&Identity::make(None).unwrap(), false).await.unwrap();
    start_server_config(None, None, |c| {
        c.tls = Some(tls);
        change(c);
    })
    .await
}

async fn ask(server: SocketAddr, what: &str, headers: &str) -> (u16, String) {
    let mut tcp = TcpStream::connect(server).await.unwrap();
    let request = format!("{what} HTTP/1.1\r\nHost: test\r\nConnection: close\r\n{headers}\r\n");
    tcp.write_all(request.as_bytes()).await.unwrap();
    let mut answer = String::new();
    tcp.read_to_string(&mut answer).await.unwrap();
    let (head, body) = answer.split_once("\r\n\r\n").unwrap();
    (head.split(' ').nth(1).unwrap().parse().unwrap(), body.to_owned())
}

async fn assert_refused(server: SocketAddr, headers: &str, refused: bool) {
    for what in MANAGING {
        let (status, body) = ask(server, what, headers).await;
        assert_eq!(status == 403, refused, "{what} {headers}: {status} {body}");
        assert_eq!(body.contains("certain addresses"), refused, "{what} {headers}: {body}");
        // Pages are for people, answers of the API for programs.
        assert_eq!(refused && what.contains("/api/"), body.contains("permission_denied"), "{body}");
    }
    for what in FOR_ALL {
        let (status, body) = ask(server, what, headers).await;
        assert_ne!(status, 403, "{what} {headers}: {body}");
    }
}

#[tokio::test]
async fn everywhere_unless_somebody_says_where() {
    assert_refused(start_server(None).await, "", false).await;
    assert_refused(start(|_| {}).await, "X-Forwarded-For: 203.0.113.5\r\n", false).await;
}

#[tokio::test]
async fn this_machine_always_may() {
    let places = ["127.0.0.1", "10.0.0.5"].map(|place| place.parse().unwrap());
    let server = start(|c| c.admin_from = places.to_vec()).await;
    assert_refused(server, "", false).await;
    // Nobody told the server about this proxy, so it is not known who that is.
    for header in ["X-Forwarded-For: 10.0.0.5\r\n", "Via: 1.1 proxy\r\n"] {
        assert_refused(server, header, true).await;
    }
    // Without a certificate there has to be a proxy, wherever it is.
    let unencrypted = start_server_config(None, None, |c| c.admin_from = places.to_vec()).await;
    assert_refused(unencrypted, "", true).await;
}

#[tokio::test]
async fn only_from_the_addresses_given() {
    let places = ["10.0.0.5", "192.168.7.0/24", "127.0.0.1"].map(|p| p.parse().unwrap());
    let server = start(|c| {
        c.trusted_proxies = vec![[127, 0, 0, 1].into()];
        c.admin_from = places.to_vec();
    })
    .await;
    let from = |address: &str| format!("X-Forwarded-For: {address}\r\n");
    for address in ["10.0.0.5", "::ffff:10.0.0.5", "192.168.7.200"] {
        assert_refused(server, &from(address), false).await;
    }
    // What comes before the last one may be made up.
    for address in ["10.0.0.6", "192.168.8.1", "2001:db8::1", "10.0.0.5, 10.0.0.6", "nonsense"] {
        assert_refused(server, &from(address), true).await;
    }
    // The proxy itself is on the list, but does not say who it is for.
    assert_refused(server, "", true).await;
}

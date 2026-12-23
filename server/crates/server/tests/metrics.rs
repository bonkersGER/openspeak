//! `/metrics`: its format, what it counts, and who may read it.

mod common;

use std::collections::{HashMap, HashSet};
use std::net::SocketAddr;
use std::time::Duration;

use common::{Client, say, start_server, start_server_config};
use openspeak_server::Config;
use openspeak_server::tls::{Identity, Tls};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;

/// Status and body of `GET /metrics`, with extra header lines.
async fn get_metrics(server: SocketAddr, headers: &str) -> (u16, String) {
    let request =
        format!("GET /metrics HTTP/1.1\r\nHost: test\r\nConnection: close\r\n{headers}\r\n");
    let mut tcp = TcpStream::connect(server).await.unwrap();
    tcp.write_all(request.as_bytes()).await.unwrap();
    let mut answer = String::new();
    tcp.read_to_string(&mut answer).await.unwrap();
    let (head, body) = answer.split_once("\r\n\r\n").unwrap();
    (head.split(' ').nth(1).unwrap().parse().unwrap(), body.to_owned())
}

/// Only the status, as the connection may stay open after it.
async fn status(server: SocketAddr, what: &str, headers: &str, body: &str) -> u16 {
    let mut tcp = TcpStream::connect(server).await.unwrap();
    let request = format!("{what} HTTP/1.1\r\nHost: test\r\n{headers}\r\n{body}");
    tcp.write_all(request.as_bytes()).await.unwrap();
    let mut start = [0; 12];
    let read = tcp.read_exact(&mut start);
    tokio::time::timeout(Duration::from_secs(5), read).await.expect("an answer").unwrap();
    std::str::from_utf8(&start).unwrap().strip_prefix("HTTP/1.1 ").unwrap().parse().unwrap()
}

/// Checks the text format of Prometheus and returns the values by name and labels.
fn parse(text: &str) -> HashMap<String, f64> {
    let (mut helped, mut typed, mut values) = (HashSet::new(), HashMap::new(), HashMap::new());
    for line in text.lines() {
        if let Some(rest) = line.strip_prefix("# HELP ") {
            let (name, help) = rest.split_once(' ').unwrap();
            assert!(!help.is_empty() && helped.insert(name.to_owned()), "{line}");
        } else if let Some(rest) = line.strip_prefix("# TYPE ") {
            let (name, kind) = rest.split_once(' ').unwrap();
            assert!(["counter", "gauge", "histogram"].contains(&kind), "{line}");
            typed.insert(name.to_owned(), kind.to_owned());
        } else {
            let (series, value) = line.rsplit_once(' ').unwrap();
            let name = series.split('{').next().unwrap();
            let family = ["_bucket", "_sum", "_count"]
                .iter()
                .find_map(|suffix| name.strip_suffix(suffix))
                .filter(|family| typed.get(*family).is_some_and(|k| k == "histogram"))
                .unwrap_or(name);
            assert!(typed.contains_key(family) && helped.contains(family), "undeclared: {line}");
            assert!(name.starts_with("openspeak_"), "{line}");
            values.insert(series.to_owned(), value.parse().unwrap());
        }
    }
    values
}

/// With a certificate, as servers without a proxy have it.
async fn start(change: impl FnOnce(&mut Config)) -> SocketAddr {
    let tls = Tls::new(&Identity::make(None).unwrap(), false).await.unwrap();
    start_server_config(None, None, |config| {
        config.tls = Some(tls);
        change(config);
    })
    .await
}

#[tokio::test]
async fn counts_what_happens() {
    let server = start(|_| {}).await;
    let (status, text) = get_metrics(server, "").await;
    assert_eq!(status, 200, "from this machine without a token");
    let before = parse(&text);
    assert_eq!(before["openspeak_people"], 0.0);
    assert_eq!(before["openspeak_channels"], 3.0);
    assert!(before.keys().any(|k| k.starts_with("openspeak_build_info{version=")));

    let mut alice = Client::connect(server, "alice").await;
    let mut bob = Client::connect(server, "bob").await;
    for _ in 0..3 {
        say(&mut alice, b"hello", [&mut bob]).await;
    }
    let after = parse(&get_metrics(server, "").await.1);
    assert_eq!(after["openspeak_people"], 2.0);
    assert_eq!(after["openspeak_bots"], 0.0);
    assert_eq!(after["openspeak_voice_packets_received_total"], 3.0);
    assert_eq!(after["openspeak_voice_packets_sent_total"], 3.0);
    let all = after["openspeak_voice_forward_seconds_bucket{le=\"+Inf\"}"];
    assert_eq!(all, 3.0);
    assert_eq!(after["openspeak_voice_forward_seconds_count"], all);
    let fast = after["openspeak_voice_forward_seconds_bucket{le=\"0.00005\"}"];
    assert!(fast <= all, "buckets are cumulative");
}

#[tokio::test]
async fn others_need_the_token() {
    // Behind a proxy on this machine, the request seems to come from elsewhere.
    let another = [192, 0, 2, 1].into();
    let proxied = start(|c| c.trusted_proxies = vec![another, [127, 0, 0, 1].into()]).await;
    let elsewhere = "X-Forwarded-For: 203.0.113.5\r\n";
    assert_eq!(get_metrics(proxied, elsewhere).await.0, 401, "nobody else without a token");
    assert_eq!(get_metrics(proxied, "").await.0, 401, "the proxy may not say who it is for");

    // Without a certificate there has to be a proxy, wherever it is.
    let unencrypted = start_server(None).await;
    assert_eq!(get_metrics(unencrypted, "").await.0, 401);

    // Also if nobody told the server about the proxy.
    let server = start(|_| {}).await;
    for header in [elsewhere, "X-Real-IP: 203.0.113.5\r\n", "Via: 1.1 proxy\r\n"] {
        assert_eq!(get_metrics(server, header).await.0, 401, "{header}");
    }

    // The one of another machine does not come from here.
    for no_tls in [false, true] {
        let server = start(|c| {
            c.trusted_proxies = vec![another];
            if no_tls {
                c.tls = None;
            }
        })
        .await;
        assert_eq!(get_metrics(server, "").await.0, 200, "{no_tls}");
    }

    let server = start_server_config(None, None, |c| c.metrics_token = Some("s3cret".into())).await;
    assert_eq!(get_metrics(server, "").await.0, 401, "with a token, even here");
    assert_eq!(get_metrics(server, "Authorization: Bearer wrong\r\n").await.0, 401);
    let (status, text) = get_metrics(server, "Authorization: Bearer s3cret\r\n").await;
    assert_eq!(status, 200);
    parse(&text);
}

/// The dashboard and the alerts in deploy/ must not ask for anything the server does not have.
#[tokio::test]
async fn the_dashboard_asks_for_what_exists() {
    let server = start(|_| {}).await;
    let values = parse(&get_metrics(server, "").await.1);
    let known: HashSet<&str> = values.keys().map(|k| k.split('{').next().unwrap()).collect();
    let deploy = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../deploy");
    let mut asked = 0;
    for file in ["grafana/openspeak.json", "prometheus/alerts.yml"] {
        let text = std::fs::read_to_string(deploy.join(file)).unwrap();
        for (start, _) in text.match_indices("openspeak_") {
            let name: String = text[start..]
                .chars()
                .take_while(|c| c.is_ascii_alphanumeric() || *c == '_')
                .collect();
            assert!(known.contains(name.as_str()), "{file} asks for {name}");
            asked += 1;
        }
    }
    assert!(asked > 10);
}

#[tokio::test]
async fn pages_of_others_cannot_connect() {
    let server = start_server(None).await;
    let upgrade = "Connection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\n\
        Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n";
    for origin in ["https://evil.example.org", "https://test.example.org", "null", ""] {
        let headers = format!("{upgrade}Origin: {origin}\r\n");
        assert_eq!(status(server, "GET /ws", &headers, "").await, 403, "{origin:?}");
    }
    // Its own pages may, and programs, which name none.
    for origin in ["", "Origin: http://test\r\n"] {
        let headers = format!("{upgrade}{origin}");
        assert_eq!(status(server, "GET /ws", &headers, "").await, 101, "{origin:?}");
    }
}

#[tokio::test]
async fn nobody_sends_much_without_a_login() {
    let server = start_server(None).await;
    let headers = "Content-Type: application/json\r\nContent-Length: 1000000\r\n";
    let start = format!("{{\"name\":\"{}", "a".repeat(17 * 1024));
    let refused = status(server, "POST /api/v1/login", headers, &start).await;
    assert!([400, 413].contains(&refused), "before it is all there: {refused}");
    // The key counts first, before anything of the message is read. This one has no database.
    let key = format!("{headers}Authorization: Bot osbot_wrong\r\n");
    let refused = status(server, "POST /api/v1/messages", &key, "").await;
    assert!([401, 503].contains(&refused), "{refused}");
}

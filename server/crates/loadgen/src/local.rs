//! A server in this process, to try the load generator without a real one.

use std::net::{Ipv4Addr, SocketAddr};
use std::time::Duration;

use anyhow::{Context, Result};

/// Without a certificate, the server takes this machine for one with a proxy and wants a token.
pub const METRICS_TOKEN: &str = "local";

/// A server on this machine, in a thread of its own so that it does not share the clients'
/// runtime. Returns where it listens.
pub fn start(clients: usize) -> Result<SocketAddr> {
    let (tx, rx) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        let runtime =
            tokio::runtime::Builder::new_multi_thread().enable_all().build().expect("a runtime");
        runtime.block_on(async move {
            let result = async {
                let udp = tokio::net::UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await?;
                let media = udp.local_addr()?;
                let config = openspeak_server::Config {
                    name: "loadgen".into(),
                    channels: vec!["Lobby".into(), "Talk".into(), "AFK".into()],
                    afk_channel: Some("AFK".into()),
                    password: None,
                    // One address only gets three quarters of the places.
                    max_users: clients * 2,
                    max_per_person: 0,
                    max_per_address: 0,
                    // Screens on, for the sound of screens in scenario i.
                    max_screen_kbps: 8000,
                    store: None,
                    trusted_proxies: vec![],
                    admin_from: vec![],
                    files: None,
                    discovery: None,
                    metrics_token: Some(METRICS_TOKEN.into()),
                    icon_search: false,
                    tls: None,
                    public_hosts: vec![],
                    refuse_old_logins: false,
                    web_client: true,
                    hsts: false,
                    stats_interval: Duration::from_secs(10),
                };
                let app = openspeak_server::app(config, udp, media).await?;
                let app = app.into_make_service_with_connect_info::<SocketAddr>();
                let listener = tokio::net::TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await?;
                let address = listener.local_addr()?;
                anyhow::Ok((app, listener, address))
            }
            .await;
            match result {
                Ok((app, listener, address)) => {
                    let _ = tx.send(Ok(address));
                    let _ = axum::serve(listener, app).await;
                }
                Err(e) => {
                    let _ = tx.send(Err(e));
                }
            }
        });
    });
    rx.recv().context("the local server did not start")?
}

//! Control plane: accepts WebSocket connections and drives the media plane.

pub mod access;
mod api;
pub mod backups;
pub mod discovery;
mod guesses;
mod hub;
mod icon;
mod icon_search;
mod machine;
mod metrics;
pub mod network;
pub mod password;
mod private;
mod refusal;
mod relay;
mod server;
mod session;
pub mod store;
mod text;
pub mod tls;
pub mod two_factor;
mod web;

use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::sync::Arc;

use axum::Router;
use axum::extract::{ConnectInfo, FromRequestParts, Request, State, WebSocketUpgrade};
use axum::http::header::{
    AUTHORIZATION, CONTENT_TYPE, HOST, LOCATION, ORIGIN, STRICT_TRANSPORT_SECURITY,
};
use axum::http::request::Parts;
use axum::http::{HeaderMap, HeaderValue, StatusCode};
use axum::middleware::{self, Next};
use axum::response::{IntoResponse, Response};
use axum::routing::get;
use openspeak_media::{MediaEvent, MediaHandle};
use openspeak_protocol::ErrorCode;
use subtle::ConstantTimeEq;
use tokio::net::UdpSocket;

use crate::refusal::{Refusal, refuse};
use crate::server::Server;
pub use crate::server::{Config, FileRelay, new_bot_key};

/// Large enough for any SDP offer, small enough to be harmless.
const MAX_MESSAGE_BYTES: usize = 64 * 1024;

/// 30 days from every visit on. Longer would only make it harder to go back.
const ONLY_HTTPS: HeaderValue = HeaderValue::from_static("max-age=2592000");

/// Starts the media plane on `socket` and returns the HTTP application. It has to be
/// served with [`ConnectInfo`], as bans and login limits need the client's address.
pub async fn app(
    mut config: Config,
    socket: UdpSocket,
    advertised: SocketAddr,
) -> anyhow::Result<Router> {
    let (media, mut events) = MediaHandle::start(socket, advertised, config.max_screen_kbps);
    // Not with a certificate the server made, which has a fingerprint: browsers warn about it, and
    // after this nobody could tell them to go on.
    let hsts = config.hsts && config.tls.as_ref().is_some_and(|tls| tls.fingerprint().is_none());
    let discovery = config.discovery.take();
    let server = Server::start(config, media).await?;
    if let Some(discovery) = discovery {
        tokio::spawn(discovery.run(Arc::downgrade(&server)));
    }

    let sampled = Arc::downgrade(&server);
    let interval = server.history.interval;
    tokio::spawn(async move {
        let mut every = tokio::time::interval(interval);
        loop {
            every.tick().await;
            let Some(server) = sampled.upgrade() else { return };
            server.history.sample(&server);
        }
    });

    let on_event = server.clone();
    tokio::spawn(async move {
        while let Some(MediaEvent::Lost(session)) = events.recv().await {
            on_event.hub.remove(session);
        }
    });

    let mut router = Router::new()
        .route("/healthz", get(|| async { "ok" }))
        .route("/metrics", get(metrics))
        .route("/ws", get(upgrade))
        .nest(
            "/api/v1",
            api::routes()
                .layer(middleware::from_fn_with_state(server.clone(), api_for_managers))
                .merge(api::for_bots()),
        )
        .merge(
            web::management()
                .layer(middleware::from_fn_with_state(server.clone(), pages_for_managers)),
        )
        .merge(web::routes())
        .layer(middleware::from_fn(require_encryption));
    if hsts {
        router = router.layer(middleware::from_fn(only_https));
    }
    Ok(router.with_state(server))
}

/// Whether a request came in without encryption from another machine. Only clients from before
/// 0.1.6 and browsers that typed http do that; on this machine, tests and tools may.
fn plain(request: &Request) -> bool {
    let unencrypted = matches!(request.extensions().get(), Some(tls::Encrypted(false)));
    let peer = request.extensions().get::<ConnectInfo<SocketAddr>>();
    unencrypted && !peer.is_some_and(|ConnectInfo(peer)| peer.ip().to_canonical().is_loopback())
}

/// Sends browsers on to https. Old clients still reach `/ws`, to learn that they need an update.
async fn require_encryption(request: Request, next: Next) -> Response {
    if !plain(&request) || request.uri().path() == "/ws" {
        return next.run(request).await;
    }
    // A script has sent its password or key in the clear by now. Sent on, it would work, and
    // nobody would notice that it does so every time.
    if request.uri().path().starts_with("/api/") {
        return refuse(ErrorCode::InvalidRequest, "this server only takes https").into_response();
    }
    let host = request.headers().get(HOST).and_then(|h| h.to_str().ok());
    let Some(host) = host.filter(|h| !h.contains(['/', '@', '\\'])) else {
        return (StatusCode::BAD_REQUEST, "this server only takes https\n").into_response();
    };
    let path = request.uri().path_and_query().map_or("/", |p| p.as_str());
    (StatusCode::PERMANENT_REDIRECT, [(LOCATION, format!("https://{host}{path}"))]).into_response()
}

/// Tells browsers that they may never use http for this name again. They only believe it over https.
async fn only_https(request: Request, next: Next) -> Response {
    let encrypted = matches!(request.extensions().get(), Some(tls::Encrypted(true)));
    let mut response = next.run(request).await;
    if encrypted {
        response.headers_mut().insert(STRICT_TRANSPORT_SECURITY, ONLY_HTTPS);
    }
    response
}

async fn upgrade(
    ws: WebSocketUpgrade,
    ClientIp(ip): ClientIp,
    State(server): State<Arc<Server>>,
    request: Request,
) -> Response {
    // Only browsers say which page wants to connect. None of another site may do it, in the name
    // and with the address of whoever looks at that page.
    let headers = request.headers();
    let text = |name| headers.get(name).map(|value: &HeaderValue| value.to_str().unwrap_or(""));
    if let Some(origin) = text(ORIGIN)
        && !server.is_own_page(origin, text(HOST).unwrap_or_default())
    {
        return (StatusCode::FORBIDDEN, "not from the pages of another server\n").into_response();
    }
    // Also for pages that are still open from before.
    if headers.contains_key(ORIGIN) && server.web_client() != Some(true) {
        return (StatusCode::FORBIDDEN, web::TURNED_OFF).into_response();
    }
    let plain = plain(&request);
    let encrypted = !matches!(request.extensions().get(), Some(tls::Encrypted(false)));
    ws.max_message_size(MAX_MESSAGE_BYTES).max_frame_size(MAX_MESSAGE_BYTES).on_upgrade(
        move |socket| async move {
            if plain {
                session::refuse_unencrypted(socket).await;
            } else {
                session::run(socket, server, ip, encrypted).await;
            }
        },
    )
}

/// Where a request comes from, seen through the trusted proxy if there is one.
struct ClientIp(IpAddr);

impl FromRequestParts<Arc<Server>> for ClientIp {
    type Rejection = axum::extract::rejection::ExtensionRejection;

    async fn from_request_parts(
        parts: &mut Parts,
        server: &Arc<Server>,
    ) -> Result<Self, Self::Rejection> {
        let ConnectInfo(peer) =
            ConnectInfo::<SocketAddr>::from_request_parts(parts, server).await?;
        let peer = peer.ip().to_canonical();
        Ok(Self(client(peer, &server.trusted_proxies, &parts.headers)))
    }
}

/// Every proxy appends the address it sees, so that of the client is the last one that is not a
/// proxy. Everything before may be made up.
fn client(peer: IpAddr, proxies: &[IpAddr], headers: &HeaderMap) -> IpAddr {
    let values: Vec<_> = headers.get_all("x-forwarded-for").iter().collect();
    let mut hops =
        values.iter().rev().flat_map(|v| v.to_str().unwrap_or_default().rsplit(',')).map(str::trim);
    let mut client = peer;
    while proxies.contains(&client) {
        let Some(hop) = hops.next() else { break };
        // Some add the port.
        let address = hop
            .parse::<IpAddr>()
            .or_else(|_| hop.parse::<SocketAddr>().map(|a| a.ip()))
            .or_else(|_| hop.trim_matches(['[', ']']).parse());
        let Ok(address) = address else {
            static ONCE: std::sync::Once = std::sync::Once::new();
            ONCE.call_once(|| {
                tracing::warn!(
                    "the proxy {client} names no address in X-Forwarded-For but {hop:?}; everybody \
                     behind it shares the limits for one address"
                );
            });
            break;
        };
        client = address.to_canonical();
    }
    client
}

/// Whether requests from this machine can be those of a proxy on it, which come from anywhere:
/// if a trusted one is here, or if there has to be one that nobody told us about.
fn proxy_here(server: &Server) -> bool {
    let proxies = &server.trusted_proxies;
    proxies.iter().any(IpAddr::is_loopback) || (proxies.is_empty() && server.tls.is_none())
}

/// Whether a request comes from this machine itself and not from a proxy on it.
fn from_here(server: &Server, ip: IpAddr, headers: &HeaderMap) -> bool {
    // Not every proxy adds one of these headers. Without any we only know that there is no proxy
    // if the settings say so.
    let proxied = ["x-forwarded-for", "x-real-ip", "forwarded", "via"];
    ip.is_loopback()
        && !proxy_here(server)
        && !proxied.iter().any(|name| headers.contains_key(*name))
}

/// Refuses whoever is somewhere the server must not be managed from, before anybody looks at a
/// password or token.
fn check_place(server: &Server, ip: IpAddr, headers: &HeaderMap) -> Result<(), Refusal> {
    let places = &server.admin_from;
    // Whoever seems to be a proxy can be anybody, as it did not say who it is for. That may also be
    // one on this machine nobody told us about, even if this machine is on the list.
    let known = !ip.is_loopback() && !server.trusted_proxies.contains(&ip);
    let listed = || known && places.iter().any(|place| place.contains(ip));
    if places.is_empty() || from_here(server, ip, headers) || listed() {
        return Ok(());
    }
    let message = format!(
        "this server can only be managed from certain addresses, and yours, {ip}, is none of them"
    );
    Err(Refusal { code: ErrorCode::PermissionDenied, message: message.into() })
}

async fn api_for_managers(
    State(server): State<Arc<Server>>,
    ClientIp(ip): ClientIp,
    request: Request,
    next: Next,
) -> Result<Response, Refusal> {
    check_place(&server, ip, request.headers())?;
    Ok(next.run(request).await)
}

async fn pages_for_managers(
    State(server): State<Arc<Server>>,
    ClientIp(ip): ClientIp,
    request: Request,
    next: Next,
) -> Response {
    match check_place(&server, ip, request.headers()) {
        Ok(()) => next.run(request).await,
        Err(refusal) => (StatusCode::FORBIDDEN, format!("{refusal}\n")).into_response(),
    }
}

/// With a token configured, only for whoever sends it; otherwise only from this machine.
async fn metrics(
    State(server): State<Arc<Server>>,
    ClientIp(ip): ClientIp,
    headers: HeaderMap,
) -> Response {
    let allowed = match &server.metrics_token {
        Some(token) => headers
            .get(AUTHORIZATION)
            .and_then(|h| h.to_str().ok())
            .and_then(|h| h.strip_prefix("Bearer "))
            .is_some_and(|given| bool::from(given.as_bytes().ct_eq(token.as_bytes()))),
        None => from_here(&server, ip, &headers),
    };
    if !allowed {
        return (StatusCode::UNAUTHORIZED, "set --metrics-token and send it as a bearer token\n")
            .into_response();
    }
    let content = [(CONTENT_TYPE, "text/plain; version=0.0.4; charset=utf-8")];
    (content, metrics::prometheus(&server)).into_response()
}

/// The address this machine uses for outgoing traffic. No packet is sent.
pub async fn detect_ip() -> IpAddr {
    let probe = async {
        let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).await?;
        // TEST-NET-1, reserved for documentation; only the routing table is consulted.
        socket.connect((Ipv4Addr::new(192, 0, 2, 1), 9)).await?;
        socket.local_addr()
    };
    probe.await.map_or(Ipv4Addr::LOCALHOST.into(), |a| a.ip())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_the_client_behind_proxies() {
        let ip = |text: &str| text.parse::<IpAddr>().unwrap();
        let proxies = [ip("10.0.0.1"), ip("10.0.0.2")];
        let seen = |peer: &str, headers: &[&str]| {
            let mut map = HeaderMap::new();
            for value in headers {
                map.append("x-forwarded-for", HeaderValue::from_str(value).unwrap());
            }
            client(ip(peer), &proxies, &map).to_string()
        };
        assert_eq!(seen("192.0.2.9", &["198.51.100.1"]), "192.0.2.9", "no proxy");
        assert_eq!(seen("10.0.0.1", &["6.6.6.6, 198.51.100.1"]), "198.51.100.1");
        assert_eq!(seen("10.0.0.1", &["198.51.100.1:5678"]), "198.51.100.1");
        assert_eq!(seen("10.0.0.1", &["[2001:db8::1]:5678"]), "2001:db8::1");
        assert_eq!(seen("10.0.0.1", &["[2001:db8::1]"]), "2001:db8::1");
        assert_eq!(seen("10.0.0.1", &["6.6.6.6, 198.51.100.1, 10.0.0.2"]), "198.51.100.1");
        assert_eq!(seen("10.0.0.1", &["198.51.100.1", "10.0.0.2"]), "198.51.100.1");
        assert_eq!(seen("10.0.0.1", &["nonsense"]), "10.0.0.1");
        assert_eq!(seen("10.0.0.1", &[]), "10.0.0.1");
    }
}

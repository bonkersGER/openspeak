//! Serves the web interface, which is embedded by `build.rs`.

use axum::Router;
use axum::extract::Path;
use axum::http::{HeaderValue, StatusCode, header};
use axum::response::{IntoResponse, Redirect, Response};
use axum::routing::get;

static FILES: &[(&str, &[u8])] = include!(concat!(env!("OUT_DIR"), "/web.rs"));

/// Nothing but our own files may run or be loaded, and no other site may embed the page
/// to trick people into clicking something. `blob:` is for pictures the page has itself, to
/// choose an icon from.
const POLICY: &str = "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' blob:; \
    connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'";

pub fn routes<S: Clone + Send + Sync + 'static>() -> Router<S> {
    Router::new()
        .route("/", get(|| async { Redirect::temporary("/admin/") }))
        .route("/admin", get(|| async { Redirect::temporary("/admin/") }))
        .route("/admin/", get(|| async { file("index.html") }))
        .route("/admin/{*path}", get(|Path(path): Path<String>| async move { file(&path) }))
        // The web client, see docs/webclient-plan.md. Nothing leads there yet.
        .route("/talk", get(|| async { Redirect::temporary("/talk/") }))
        .route("/talk/", get(|| async { file("talk/talk.html") }))
        .route(
            "/talk/{*path}",
            get(|Path(path): Path<String>| async move { file(&format!("talk/{path}")) }),
        )
}

fn file(path: &str) -> Response {
    if FILES.is_empty() {
        let text = "This server was built without the web interface.";
        return (StatusCode::NOT_FOUND, text).into_response();
    }
    let Some((_, content)) = FILES.iter().find(|(name, _)| *name == path) else {
        return StatusCode::NOT_FOUND.into_response();
    };
    let kind = match path.rsplit('.').next() {
        Some("html") => "text/html; charset=utf-8",
        Some("js") => "text/javascript; charset=utf-8",
        Some("css") => "text/css; charset=utf-8",
        Some("svg") => "image/svg+xml",
        _ => "application/octet-stream",
    };
    // Names in assets/ contain a hash of the content.
    let cache = match path.trim_start_matches("talk/").starts_with("assets/") {
        true => "public, max-age=31536000, immutable",
        false => "no-cache",
    };
    let headers = [
        (header::CONTENT_TYPE, kind),
        (header::CACHE_CONTROL, cache),
        (header::CONTENT_SECURITY_POLICY, POLICY),
        (header::X_CONTENT_TYPE_OPTIONS, "nosniff"),
        (header::REFERRER_POLICY, "no-referrer"),
    ];
    (headers.map(|(name, value)| (name, HeaderValue::from_static(value))), *content).into_response()
}

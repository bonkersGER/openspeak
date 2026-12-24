//! The options of the program itself, started as people do.

mod common;

use std::net::{SocketAddr, TcpListener};
use std::path::Path;
use std::process::{Command, Stdio};
use std::time::Duration;

use common::*;
use openspeak_protocol::{ErrorCode, ServerMessage};
use tokio::net::TcpStream;

fn server(listen: SocketAddr, options: &[&str]) -> Command {
    let mut command = Command::new(env!("CARGO_BIN_EXE_openspeak-server"));
    command
        .args(["--no-database", "--no-files", "--media-port", "0"])
        .args(["--listen", &listen.to_string()])
        .args(options)
        .env_remove("OPENSPEAK_PASSWORD")
        .env_remove("OPENSPEAK_PASSWORD_FILE")
        .stdout(Stdio::null())
        .stderr(Stdio::piped());
    command
}

fn file(folder: &Path, name: &str, content: &str) -> String {
    let path = folder.join(name);
    std::fs::write(&path, content).unwrap();
    path.to_str().unwrap().to_owned()
}

#[tokio::test]
async fn the_password_can_come_from_a_file() {
    let mut random = [0; 8];
    getrandom::fill(&mut random).unwrap();
    let folder =
        std::env::temp_dir().join(format!("openspeak_options_{:016x}", u64::from_ne_bytes(random)));
    std::fs::create_dir_all(&folder).unwrap();
    let listen = TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap();

    // The line break at the end does not belong to it, a space does.
    let good = file(&folder, "good", "open sesame \r\n");
    let mut running = server(listen, &["--password-file", &good]).spawn().unwrap();
    for _ in 0..100 {
        if TcpStream::connect(listen).await.is_ok() {
            break;
        }
        tokio::time::sleep(Duration::from_millis(100)).await;
    }
    let login = async |password| Signaling::open(listen).await.login("Anna", password).await;
    for wrong in [None, Some("open sesame"), Some("open sesame \r\n")] {
        match login(wrong).await {
            ServerMessage::Error { code, .. } => assert_eq!(code, ErrorCode::AuthenticationFailed),
            other => panic!("let in with {wrong:?}: {other:?}"),
        }
    }
    let welcome = login(Some("open sesame ")).await;
    assert!(matches!(welcome, ServerMessage::Welcome { .. }), "{welcome:?}");
    running.kill().unwrap();
    running.wait().unwrap();

    // Anything that looks like a mistake ends the server: without a password, anyone could join.
    let empty = file(&folder, "empty", "\n");
    let lines = file(&folder, "lines", "one\ntwo\n");
    let missing = folder.join("missing").to_str().unwrap().to_owned();
    for (options, why) in [
        (vec!["--password-file", &empty], "one line"),
        (vec!["--password-file", &lines], "one line"),
        (vec!["--password-file", &missing], "cannot read"),
        (vec!["--password-file", &good, "--password", "other"], "not both"),
        (vec!["--metrics-token-file", &empty], "one line"),
        (vec!["--admin-from", "10.0.0.5,10.0.0.0/33"], "expected 0 to 32"),
        (vec!["--admin-from", "10.0.0.5", "--no-tls"], "needs --trusted-proxy"),
    ] {
        let ended = server(listen, &options).output().unwrap();
        let said = String::from_utf8_lossy(&ended.stderr);
        assert!(!ended.status.success() && said.contains(why), "{options:?}: {said}");
    }
    drop(std::fs::remove_dir_all(&folder));
}

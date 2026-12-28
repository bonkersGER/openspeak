//! Answers clients that ask the local network for servers, so that nobody has to type an address.
//! See "Finding servers" in docs/protocol.md.

use std::io;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr};
use std::sync::Weak;
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};
use tokio::net::UdpSocket;

use crate::server::Server;

/// Where clients ask, whatever port the server itself is on.
pub const PORT: u16 = 9870;
/// Questions are at least this long and answers never longer. Whoever asks in the name of somebody
/// else then gets no more sent to them than what it took to ask.
const QUESTION_BYTES: usize = 512;
const MAX_ID_BYTES: usize = 64;
/// As many as a name may have that is set in the web interface.
const MAX_NAME_CHARS: usize = 32;
/// Many may ask at once, so the answer is made up anew only this often.
const FRESH: Duration = Duration::from_secs(1);

pub struct Discovery {
    /// Where questions arrive.
    pub questions: UdpSocket,
    /// Where answers come from, as clients connect to that address; `None` for the same.
    pub answers: Option<UdpSocket>,
    /// TCP port of the server.
    pub port: u16,
}

#[derive(Deserialize)]
struct Question<'a> {
    openspeak: &'a str,
    id: &'a str,
}

#[derive(Serialize)]
struct Answer<'a> {
    openspeak: &'static str,
    id: &'a str,
    name: &'a str,
    port: u16,
    key: &'a str,
    people: usize,
}

struct Status {
    since: Instant,
    name: String,
    key: String,
    people: usize,
}

impl Discovery {
    /// For a server on `listen`. `None` if nobody could find it anyway: on an address only this
    /// machine reaches, or on a single one of IPv6, which has no broadcasts.
    pub async fn bind(listen: SocketAddr) -> io::Result<Option<Self>> {
        let ip = listen.ip();
        // Linux delivers no broadcasts to a socket on a single address.
        let all: IpAddr = match ip {
            _ if ip.is_loopback() => return Ok(None),
            IpAddr::V4(_) => Ipv4Addr::UNSPECIFIED.into(),
            IpAddr::V6(ip) if ip.is_unspecified() => Ipv6Addr::UNSPECIFIED.into(),
            IpAddr::V6(_) => return Ok(None),
        };
        let questions = UdpSocket::bind((all, PORT)).await?;
        let answers = match ip.is_unspecified() {
            true => None,
            false => Some(UdpSocket::bind((ip, 0)).await?),
        };
        Ok(Some(Self { questions, answers, port: listen.port() }))
    }

    /// Answers until the server is gone.
    pub(crate) async fn run(self, server: Weak<Server>) {
        let answers = self.answers.as_ref().unwrap_or(&self.questions);
        let mut buffer = vec![0; 64 * 1024];
        let mut status: Option<Status> = None;
        loop {
            let (length, from) = match self.questions.recv_from(&mut buffer).await {
                Ok(received) => received,
                // Windows says so if a client is gone before its answer arrives.
                Err(e) if e.kind() == io::ErrorKind::ConnectionReset => continue,
                Err(_) => {
                    tokio::time::sleep(Duration::from_millis(100)).await;
                    continue;
                }
            };
            if !is_local(from.ip()) {
                continue;
            }
            let Some(id) = question(&buffer[..length]) else { continue };
            if status.as_ref().is_none_or(|s| s.since.elapsed() >= FRESH) {
                let Some(server) = server.upgrade() else { return };
                // Only the server's own certificate is trusted by its key, whatever the address.
                status = server.tls.as_ref().and_then(|tls| tls.fingerprint()).map(|key| {
                    let (name, people) = server.hub.name_and_people();
                    let name = name.chars().take(MAX_NAME_CHARS).collect();
                    Status { since: Instant::now(), name, key, people }
                });
            }
            let Some(Status { name, key, people, .. }) = &status else { continue };
            let answer =
                Answer { openspeak: "here", id, name, port: self.port, key, people: *people };
            let answer = serde_json::to_vec(&answer).expect("only text and numbers");
            if answer.len() <= length {
                // Whoever asked asks again if this gets lost.
                drop(answers.send_to(&answer, from).await);
            }
        }
    }
}

/// The id of a question, which the answer repeats.
fn question(datagram: &[u8]) -> Option<&str> {
    if datagram.len() < QUESTION_BYTES {
        return None;
    }
    let question: Question = serde_json::from_slice(datagram).ok()?;
    (question.openspeak == "find" && question.id.len() <= MAX_ID_BYTES).then_some(question.id)
}

/// Broadcasts do not leave the local network, so whoever asks from elsewhere is no client.
fn is_local(ip: IpAddr) -> bool {
    match ip.to_canonical() {
        IpAddr::V4(ip) => ip.is_private() || ip.is_link_local() || ip.is_loopback(),
        IpAddr::V6(ip) => ip.is_unique_local() || ip.is_unicast_link_local() || ip.is_loopback(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn takes_only_long_questions() {
        let ask = |what: &str, id: &str, length: usize| {
            let start = format!(r#"{{"openspeak":"{what}","id":"{id}","padding":""#);
            format!("{start}{}\"}}", "x".repeat(length - start.len() - 2)).into_bytes()
        };
        assert_eq!(question(&ask("find", "abc", 512)), Some("abc"));
        assert_eq!(question(&ask("find", "abc", 1200)), Some("abc"));
        assert_eq!(question(&ask("find", "abc", 511)), None);
        assert_eq!(question(&ask("here", "abc", 512)), None);
        assert_eq!(question(&ask("find", &"a".repeat(65), 512)), None);
        assert_eq!(question(&[b'x'; 600]), None);
    }

    #[test]
    fn the_longest_answer_fits_a_question() {
        let answer = Answer {
            openspeak: "here",
            id: &"a".repeat(MAX_ID_BYTES),
            // The most a character takes in JSON.
            name: &"\u{1}".repeat(MAX_NAME_CHARS),
            port: u16::MAX,
            key: &"k".repeat(43),
            people: usize::MAX,
        };
        let length = serde_json::to_vec(&answer).unwrap().len();
        assert!(length <= QUESTION_BYTES, "{length}");
    }

    #[test]
    fn answers_only_the_local_network() {
        for (ip, local) in [
            ("192.168.1.20", true),
            ("10.10.80.104", true),
            ("172.18.0.1", true),
            ("169.254.3.4", true),
            ("127.0.0.1", true),
            ("::ffff:192.168.1.20", true),
            ("fe80::1", true),
            ("fd00::1", true),
            ("198.51.100.7", false),
            ("172.32.0.1", false),
            ("2001:db8::1", false),
        ] {
            assert_eq!(is_local(ip.parse().unwrap()), local, "{ip}");
        }
    }
}

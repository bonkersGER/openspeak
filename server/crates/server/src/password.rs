//! Password hashing with Argon2id.

use std::sync::LazyLock;

use argon2::Argon2;
use argon2::password_hash::{PasswordHasher, PasswordVerifier, phc::PasswordHash};
use openspeak_protocol::ErrorCode;
use tokio::sync::Semaphore;

use crate::refusal::{Refusal, refuse};

const MIN_CHARS: usize = 8;
const MAX_BYTES: usize = 1024;
/// Shared by many and typed in often, and guessing is limited.
const SHARED_CHARS: std::ops::RangeInclusive<usize> = 4..=128;

/// Hashing is slow and needs 19 MiB on purpose. Without a limit, a flood of logins
/// would take memory and processor time away from voice.
static PERMITS: Semaphore = Semaphore::const_new(2);

/// Compared against if an account does not exist, so that the answer takes as long.
static DUMMY: LazyLock<String> = LazyLock::new(|| hash_now("no such account").unwrap_or_default());

pub async fn hash(password: &str) -> Result<String, Refusal> {
    if password.chars().count() < MIN_CHARS || password.len() > MAX_BYTES {
        return Err(refuse(ErrorCode::InvalidRequest, "passwords need at least 8 characters"));
    }
    hash_any(password).await
}

/// One that is passed on to others: the one guests need to get in, or that of a channel.
pub async fn hash_shared(password: &str) -> Result<String, Refusal> {
    check_shared(password)?;
    hash_any(password).await
}

/// Whether [`hash_shared`] would take it.
pub fn check_shared(password: &str) -> Result<(), Refusal> {
    if !SHARED_CHARS.contains(&password.chars().count())
        || password.trim() != password
        || password.chars().any(char::is_control)
    {
        return Err(refuse(
            ErrorCode::InvalidRequest,
            "passwords for servers and channels have 4 to 128 characters and no spaces around them",
        ));
    }
    Ok(())
}

async fn hash_any(password: &str) -> Result<String, Refusal> {
    let password = password.to_owned();
    run(move || hash_now(&password))
        .await
        .flatten()
        .ok_or_else(|| refuse(ErrorCode::Unavailable, "cannot hash the password"))
}

/// `hash` is `None` if there is no such account.
pub async fn verify(password: &str, hash: Option<String>) -> bool {
    if password.len() > MAX_BYTES {
        return false;
    }
    let password = password.to_owned();
    run(move || {
        // Bots and profiles have one that fits nothing. That must take as long as a wrong password,
        // or the time would tell which names are theirs.
        let hash = hash.filter(|hash| PasswordHash::new(hash).is_ok());
        let known = hash.is_some();
        let hash = hash.unwrap_or_else(|| DUMMY.clone());
        let correct = PasswordHash::new(&hash).is_ok_and(|hash| {
            Argon2::default().verify_password(password.as_bytes(), &hash).is_ok()
        });
        correct && known
    })
    .await
    .unwrap_or(false)
}

async fn run<T: Send + 'static>(work: impl FnOnce() -> T + Send + 'static) -> Option<T> {
    let permit = PERMITS.acquire().await.ok()?;
    // Goes along, as the work does not end when whoever asked for it goes away.
    let work = move || {
        let _permit = permit;
        work()
    };
    tokio::task::spawn_blocking(work).await.ok()
}

fn hash_now(password: &str) -> Option<String> {
    Argon2::default().hash_password(password.as_bytes()).ok().map(|hash| hash.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn giving_up_does_not_make_room_for_more() {
        let (started, wait) = std::sync::mpsc::channel();
        let (go, end) = std::sync::mpsc::channel::<()>();
        let work = tokio::spawn(run(move || {
            started.send(()).unwrap();
            let _ = end.recv();
        }));
        tokio::task::spawn_blocking(move || wait.recv()).await.unwrap().unwrap();
        work.abort();
        assert!(work.await.unwrap_err().is_cancelled());
        assert!(PERMITS.available_permits() < 2, "it still works");
        drop(go);
    }

    #[tokio::test]
    async fn only_the_right_password_matches() {
        let stored = hash("correct horse").await.unwrap();
        assert!(stored.starts_with("$argon2id$"), "{stored}");
        assert_ne!(stored, hash("correct horse").await.unwrap(), "must be salted");
        assert!(verify("correct horse", Some(stored.clone())).await);
        assert!(!verify("wrong horse", Some(stored)).await);
        assert!(!verify("no such account", None).await);
        assert!(hash("short").await.is_err());
    }
}

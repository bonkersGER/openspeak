//! Wrong passwords per account, whatever addresses they come from. An address may only fail a few
//! times a minute anyway, but somebody with many addresses could go on for days.
//!
//! The account itself is never locked, or anybody could keep its owner out: once there were many
//! wrong passwords, each address gets only a few attempts at it. One that has not tried yet still
//! has them, and those the account has logged in from before keep the usual limit.

use std::collections::{HashMap, HashSet};
use std::time::{Duration, Instant};

use crate::server::NETWORK_SHARE;

/// Wrong passwords for one account, from all addresses together, until it gets slower.
pub const MANY: u32 = 20;
/// How many each address then has within [`WINDOW`]. A network of IPv6 has [`NETWORK_SHARE`] times
/// that.
const FEW: u32 = 3;
/// How long a wrong password counts.
const WINDOW: Duration = Duration::from_secs(15 * 60);

struct Wrong {
    /// When the first one within the window came.
    since: Instant,
    count: u32,
    /// The one of IPv6 that the address belongs to.
    network: Option<String>,
}

#[derive(Default)]
pub struct Guesses {
    /// By account name and address. Also for names nobody has: an answer of its own would tell
    /// which ones exist.
    wrong: HashMap<(String, String), Wrong>,
    /// Where the right password came from since the start of the server.
    known: HashSet<(String, String)>,
}

impl Guesses {
    /// Counts an attempt as a wrong one, in advance like all others, and returns how many there
    /// are for this name now. None if this address has to wait.
    pub fn attempt(
        &mut self,
        name: &str,
        address: &str,
        network: Option<String>,
        now: Instant,
    ) -> Option<u32> {
        self.wrong.retain(|_, wrong| now.duration_since(wrong.since) < WINDOW);
        let (mut all, mut own, mut near) = (0, 0, 0);
        for ((_, from), wrong) in self.wrong.iter().filter(|((n, _), _)| n == name) {
            all += wrong.count;
            if from == address {
                own = wrong.count;
            }
            if network.is_some() && wrong.network == network {
                near += wrong.count;
            }
        }
        let key = (name.to_owned(), address.to_owned());
        let enough = own >= FEW || near >= FEW * NETWORK_SHARE;
        if all >= MANY && enough && !self.known.contains(&key) {
            return None;
        }
        self.wrong.entry(key).or_insert(Wrong { since: now, count: 0, network }).count += 1;
        Some(all + 1)
    }

    /// The last attempt was the right one.
    pub fn right(&mut self, name: &str, address: &str) {
        let key = (name.to_owned(), address.to_owned());
        if let Some(wrong) = self.wrong.get_mut(&key) {
            wrong.count = wrong.count.saturating_sub(1);
        }
        self.known.insert(key);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// How many of `count` attempts from this address are taken.
    fn try_often(guesses: &mut Guesses, address: &str, count: u32, now: Instant) -> usize {
        (0..count).filter(|_| guesses.attempt("admin", address, None, now).is_some()).count()
    }

    #[test]
    fn many_wrong_passwords_slow_down_each_address_but_lock_nobody_out() {
        let mut guesses = Guesses::default();
        let now = Instant::now();
        assert_eq!(guesses.attempt("admin", "home", None, now), Some(1));
        guesses.right("admin", "home");
        // Few enough change nothing.
        assert_eq!(try_often(&mut guesses, "a", 10, now), 10);
        assert_eq!(try_often(&mut guesses, "b", 10, now), 10);
        assert_eq!(try_often(&mut guesses, "a", 10, now), 0);
        for new in ["c", "d", "e"] {
            assert_eq!(try_often(&mut guesses, new, 10, now), 3, "{new}");
        }
        assert_eq!(try_often(&mut guesses, "home", 10, now), 10);
        // Other accounts have nothing to do with it.
        assert_eq!(guesses.attempt("bea", "a", None, now), Some(1));

        let later = now + WINDOW;
        assert_eq!(guesses.attempt("admin", "a", None, later), Some(1));
        assert_eq!(guesses.wrong.len(), 1, "old ones are forgotten");
    }

    #[test]
    fn a_network_does_not_get_around_it_with_many_addresses() {
        let mut guesses = Guesses::default();
        let now = Instant::now();
        assert_eq!(try_often(&mut guesses, "far away", MANY, now), MANY as usize);
        let mut tries = |network: &str| {
            let mut one = |i: u32| {
                guesses.attempt("admin", &format!("{network}{i}"), Some(network.to_owned()), now)
            };
            (0..100).filter_map(&mut one).count()
        };
        assert_eq!(tries("a"), (FEW * NETWORK_SHARE) as usize);
        assert_eq!(tries("b"), (FEW * NETWORK_SHARE) as usize, "others still have theirs");
    }

    #[test]
    fn the_right_password_does_not_count() {
        let mut guesses = Guesses::default();
        let now = Instant::now();
        for _ in 0..2 * MANY {
            assert_eq!(guesses.attempt("admin", "home", None, now), Some(1));
            guesses.right("admin", "home");
        }
    }
}

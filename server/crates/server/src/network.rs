//! Ranges of addresses, to say who may open the web interface.

use std::fmt;
use std::net::IpAddr;
use std::str::FromStr;

/// All addresses with the same first bits, such as `10.0.0.0/24`, or a single one.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Network {
    address: IpAddr,
    bits: u8,
}

impl Network {
    pub fn contains(&self, ip: IpAddr) -> bool {
        // Shifting by all bits there are gives `None` instead of 0.
        let first = |bits: u32, all: u128| all.checked_shr(bits - u32::from(self.bits));
        match (self.address, ip.to_canonical()) {
            (IpAddr::V4(own), IpAddr::V4(ip)) => {
                first(32, own.to_bits().into()) == first(32, ip.to_bits().into())
            }
            (IpAddr::V6(own), IpAddr::V6(ip)) => {
                first(128, own.to_bits()) == first(128, ip.to_bits())
            }
            _ => false,
        }
    }
}

const fn length(address: IpAddr) -> u8 {
    if address.is_ipv4() { 32 } else { 128 }
}

impl FromStr for Network {
    type Err = String;

    fn from_str(text: &str) -> Result<Self, String> {
        let (address, bits) = match text.split_once('/') {
            Some((address, bits)) => (address, Some(bits)),
            None => (text, None),
        };
        let parsed: IpAddr = address.parse().map_err(|_| format!("{address} is no IP address"))?;
        // Clients are compared as IPv4, so written like this it would never match.
        let address = parsed.to_canonical();
        if address != parsed && bits.is_some() {
            return Err(format!("write it as IPv4, such as {address}/24"));
        }
        let most = length(address);
        let bits = match bits {
            Some(bits) => bits
                .parse()
                .ok()
                .filter(|bits| *bits <= most)
                .ok_or_else(|| format!("expected 0 to {most} after the /, not {bits}"))?,
            None => most,
        };
        Ok(Self { address, bits })
    }
}

impl fmt::Display for Network {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.bits == length(self.address) {
            return write!(f, "{}", self.address);
        }
        write!(f, "{}/{}", self.address, self.bits)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn contains_what_starts_alike() {
        let contains = |network: &str, ip: &str| {
            network.parse::<Network>().unwrap().contains(ip.parse().unwrap())
        };
        assert!(contains("10.0.0.5", "10.0.0.5"));
        assert!(contains("10.0.0.5", "::ffff:10.0.0.5"));
        assert!(contains("::ffff:10.0.0.5", "10.0.0.5"));
        assert!(!contains("10.0.0.5", "10.0.0.6"));
        assert!(contains("10.0.0.0/24", "10.0.0.255"));
        assert!(!contains("10.0.0.0/24", "10.0.1.0"));
        // Whatever comes after the bits that count does not matter.
        assert!(contains("10.0.0.77/24", "10.0.0.5"));
        assert!(contains("10.0.0.128/25", "10.0.0.129"));
        assert!(!contains("10.0.0.128/25", "10.0.0.127"));
        assert!(contains("0.0.0.0/0", "192.0.2.1"));
        assert!(!contains("0.0.0.0/0", "2001:db8::1"));
        assert!(!contains("::/0", "192.0.2.1"));
        assert!(contains("::/0", "2001:db8::1"));
        assert!(contains("2001:db8::/32", "2001:db8:1::1"));
        assert!(!contains("2001:db8::/32", "2001:db9::1"));
        assert!(contains("2001:db8::1", "2001:db8::1"));
        assert!(!contains("2001:db8::1", "2001:db8::2"));
    }

    #[test]
    fn refuses_what_is_no_network() {
        for text in [
            "",
            "admin",
            "10.0.0",
            "10.0.0.0/33",
            "10.0.0.0/-1",
            "10.0.0.0/",
            "10.0.0.0/24/8",
            "::/129",
            "::ffff:10.0.0.0/120",
            " 10.0.0.1",
        ] {
            assert!(text.parse::<Network>().is_err(), "{text}");
        }
        for text in ["10.0.0.5", "10.0.0.0/24", "2001:db8::/32", "::1"] {
            assert_eq!(text.parse::<Network>().unwrap().to_string(), text);
        }
    }
}

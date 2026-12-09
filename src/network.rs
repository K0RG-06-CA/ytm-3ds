//! Small network helpers (LAN IPv4 detection).

use std::net::{Ipv4Addr, UdpSocket};

/// Best-effort LAN IPv4 address of this machine.
///
/// Uses a UDP `connect` (sends no traffic) to pick the outward-facing
/// interface, then loopback as fallback.
pub fn detect_lan_ip() -> String {
    // Prefer a private LAN address; keep the first non-private result
    // only as a last resort before loopback.
    let mut fallback: Option<String> = None;
    for target in ["8.8.8.8:80", "1.1.1.1:80", "192.168.0.1:80"] {
        if let Ok(sock) = UdpSocket::bind("0.0.0.0:0") {
            if sock.connect(target).is_ok() {
                if let Ok(addr) = sock.local_addr() {
                    if let std::net::IpAddr::V4(v4) = addr.ip() {
                        let s = v4.to_string();
                        if is_private_lan_ipv4(&s) {
                            return s;
                        }
                        if fallback.is_none() {
                            fallback = Some(s);
                        }
                    }
                }
            }
        }
    }
    fallback.unwrap_or_else(|| "127.0.0.1".to_string())
}

pub fn is_valid_ipv4(value: &str) -> bool {
    // Reject empty/whitespace-padded insides; allow surrounding whitespace trim.
    let v = value.trim();
    if v.is_empty() || v.contains(char::is_whitespace) {
        return false;
    }
    v.parse::<Ipv4Addr>().is_ok()
}

/// True only for loopback or private/LAN IPv4 ranges (RFC 1918, link-local,
/// CGNAT). Used to refuse sending credentials to public addresses.
pub fn is_private_lan_ipv4(value: &str) -> bool {
    let Ok(ip) = value.trim().parse::<Ipv4Addr>() else {
        return false;
    };
    let [a, b, ..] = ip.octets();
    ip.is_loopback()
        || a == 10
        || (a == 172 && (16..=31).contains(&b))
        || (a == 192 && b == 168)
        || (a == 169 && b == 254)
        || (a == 100 && (64..=127).contains(&b))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ipv4_validation() {
        assert!(is_valid_ipv4("192.168.1.42"));
        assert!(is_valid_ipv4("127.0.0.1"));
        assert!(is_valid_ipv4(" 10.0.0.1 "));
        assert!(!is_valid_ipv4("256.0.0.1"));
        assert!(!is_valid_ipv4("192.168.1"));
        assert!(!is_valid_ipv4("192.168.1.1.1"));
        assert!(!is_valid_ipv4("not-an-ip"));
        assert!(!is_valid_ipv4(""));
        assert!(!is_valid_ipv4("1.2.3.4/24"));
        assert!(!is_valid_ipv4("::1"));
    }

    #[test]
    fn private_lan_ipv4_ranges() {
        assert!(is_private_lan_ipv4("127.0.0.1"));
        assert!(is_private_lan_ipv4("10.0.0.5"));
        assert!(is_private_lan_ipv4("172.16.0.1"));
        assert!(is_private_lan_ipv4("172.31.255.255"));
        assert!(is_private_lan_ipv4("192.168.1.42"));
        assert!(is_private_lan_ipv4("169.254.1.1"));
        assert!(is_private_lan_ipv4("100.64.0.1"));
        assert!(is_private_lan_ipv4("100.127.255.254"));
        assert!(!is_private_lan_ipv4("172.32.0.1"));
        assert!(!is_private_lan_ipv4("100.128.0.1"));
        assert!(!is_private_lan_ipv4("8.8.8.8"));
        assert!(!is_private_lan_ipv4("1.2.3.4"));
        assert!(!is_private_lan_ipv4("0.0.0.0"));
        assert!(!is_private_lan_ipv4("255.255.255.255"));
        assert!(!is_private_lan_ipv4("not-an-ip"));
        assert!(!is_private_lan_ipv4(""));
    }

    #[test]
    fn detect_returns_parseable_ipv4() {
        let ip = detect_lan_ip();
        assert!(ip.parse::<Ipv4Addr>().is_ok(), "got {ip}");
    }
}

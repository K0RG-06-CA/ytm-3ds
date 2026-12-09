//! Small network helpers (LAN IPv4 detection).

use std::net::{Ipv4Addr, UdpSocket};

/// Best-effort LAN IPv4 address of this machine.
///
/// Uses a UDP `connect` (sends no traffic) to pick the outward-facing
/// interface, then loopback as fallback.
pub fn detect_lan_ip() -> String {
    for target in ["8.8.8.8:80", "1.1.1.1:80"] {
        if let Ok(sock) = UdpSocket::bind("0.0.0.0:0") {
            if sock.connect(target).is_ok() {
                if let Ok(addr) = sock.local_addr() {
                    let ip = addr.ip();
                    if let std::net::IpAddr::V4(v4) = ip {
                        return v4.to_string();
                    }
                }
            }
        }
    }
    "127.0.0.1".to_string()
}

pub fn is_valid_ipv4(value: &str) -> bool {
    // Reject empty/whitespace-padded insides; allow surrounding whitespace trim.
    let v = value.trim();
    if v.is_empty() || v.contains(char::is_whitespace) {
        return false;
    }
    v.parse::<Ipv4Addr>().is_ok()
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
    fn detect_returns_parseable_ipv4() {
        let ip = detect_lan_ip();
        assert!(ip.parse::<Ipv4Addr>().is_ok(), "got {ip}");
    }
}

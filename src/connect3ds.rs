//! 1-click connect: `POST http://<3DS-IP>:8080/login`.
//!
//! Wire contract (mirrors YTM-3DS v1.1.0):
//! * `Content-Type: application/x-www-form-urlencoded`
//! * Exact `Host: <3DS-IP>:8080` header (the URL authority gives this)
//! * Fields: `pin` (6 digits), `proxy_url` (no trailing slash),
//!   `proxy_token`, `cookies`
//!
//! Expected replies: `200` connected, `403` wrong PIN, `400` bad
//! request. Anything else is reported cleanly in [`ConnectResult`].

use std::io::Read;
use std::time::Duration;

use crate::network::is_valid_ipv4;

pub const LOGIN_PORT: u16 = 8080;
pub const LOGIN_PATH: &str = "/login";
pub const DEFAULT_TIMEOUT_SECS: u64 = 15;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ConnectResult {
    pub ok: bool,
    pub status: Option<u16>,
    pub message: String,
}

pub fn is_valid_pin(pin: &str) -> bool {
    pin.len() == 6 && pin.chars().all(|c| c.is_ascii_digit())
}

pub fn normalize_proxy_url(proxy_url: &str) -> String {
    proxy_url.trim().trim_end_matches('/').to_string()
}

/// Percent-encode one form field value (`application/x-www-form-urlencoded`).
fn form_encode(value: &str) -> String {
    let mut out = String::with_capacity(value.len());
    for b in value.bytes() {
        match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'*' => {
                out.push(b as char)
            }
            b' ' => out.push('+'),
            _ => out.push_str(&format!("%{b:02X}")),
        }
    }
    out
}

/// Encode the exact form fields for the login POST.
pub fn build_login_body(
    pin: &str,
    proxy_url: &str,
    proxy_token: &str,
    cookies: &str,
    include_proxy: bool,
    include_cookies: bool,
) -> Vec<u8> {
    let mut fields: Vec<(String, String)> = vec![("pin".into(), pin.to_string())];
    if include_proxy {
        fields.push(("proxy_url".into(), normalize_proxy_url(proxy_url)));
        fields.push(("proxy_token".into(), proxy_token.to_string()));
    }
    if include_cookies {
        fields.push(("cookies".into(), cookies.to_string()));
    }
    fields
        .iter()
        .map(|(k, v)| format!("{}={}", form_encode(k), form_encode(v)))
        .collect::<Vec<_>>()
        .join("&")
        .into_bytes()
}

/// Decode a form body captured by a test server (`a=1&b=x+y%3Dz`).
#[cfg(test)]
fn form_decode(body: &str) -> std::collections::HashMap<String, String> {
    fn pct_decode(s: &str) -> String {
        let bytes = s.as_bytes();
        let mut out = Vec::new();
        let mut i = 0;
        while i < bytes.len() {
            match bytes[i] {
                b'+' => {
                    out.push(b' ');
                    i += 1;
                }
                b'%' if i + 2 < bytes.len() => {
                    let h = std::str::from_utf8(&bytes[i + 1..i + 3]).unwrap_or("0");
                    out.push(u8::from_str_radix(h, 16).unwrap_or(0));
                    i += 3;
                }
                b => {
                    out.push(b);
                    i += 1;
                }
            }
        }
        String::from_utf8_lossy(&out).to_string()
    }
    body.split('&')
        .filter(|p| !p.is_empty())
        .filter_map(|p| p.split_once('='))
        .map(|(k, v)| (pct_decode(k), pct_decode(v)))
        .collect()
}

/// Turn an HTML page returned by the 3DS portal into a clean one-line message.
pub fn summarize_reply(raw: &str) -> String {
    // Keep the Python `_summarize_reply` name available to callers/tests.
    summarize_reply_inner(raw)
}

/// Backwards-friendly private alias (mirrors the Python helper name).
pub fn summarize_reply_inner(raw: &str) -> String {
    if raw.is_empty() {
        return String::new();
    }
    if !raw.contains('<') {
        return raw.chars().take(140).collect();
    }
    let lower = raw.to_lowercase();
    // <div class="err">...</div>
    if let Some(start) = find_err_div(&lower) {
        if let Some(end) = lower[start..].find("</div>") {
            let inner = &raw[start..start + end];
            return truncate140(clean_text(inner));
        }
    }
    // first <p>...</p>
    if let Some(start) = lower.find("<p>") {
        let after = &raw[start + 3..];
        if let Some(end) = after.to_lowercase().find("</p>") {
            return truncate140(clean_text(&after[..end]));
        }
    }
    // Strip style/script blocks, then all tags (preserve original case).
    let mut text = raw.to_string();
    for tag in ["style", "script"] {
        loop {
            let lower_text = text.to_lowercase();
            let open = format!("<{tag}");
            let Some(i) = lower_text.find(&open) else { break };
            let Some(gt) = lower_text[i..].find('>') else { break };
            let close = format!("</{tag}>");
            let Some(ci) = lower_text[i + gt..].find(&close) else { break };
            let end = i + gt + ci + close.len();
            text.replace_range(i..end, " ");
        }
    }
    truncate140(clean_text(&text))
}

fn find_err_div(lower: &str) -> Option<usize> {
    // Find `class="err"` / `class='err'` inside a div, return index just past `>`.
    for pat in ["class=\"err\"", "class='err'"] {
        if let Some(i) = lower.find(pat) {
            if let Some(gt) = lower[i..].find('>') {
                return Some(i + gt + 1);
            }
        }
    }
    None
}

fn clean_text(s: &str) -> String {
    let mut stripped = String::with_capacity(s.len());
    let mut in_tag = false;
    for c in s.chars() {
        match c {
            '<' => {
                in_tag = true;
                stripped.push(' ');
            }
            '>' => in_tag = false,
            _ if !in_tag => stripped.push(c),
            _ => {}
        }
    }
    stripped.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn truncate140(s: String) -> String {
    s.chars().take(140).collect()
}

/// POST the login form to the 3DS on the standard port (8080).
#[allow(clippy::too_many_arguments)]
pub fn send_connect(
    ip: &str,
    pin: &str,
    proxy_url: &str,
    proxy_token: &str,
    cookies: &str,
    include_proxy: bool,
    include_cookies: bool,
) -> ConnectResult {
    send_connect_with_port(
        ip,
        pin,
        proxy_url,
        proxy_token,
        cookies,
        include_proxy,
        include_cookies,
        LOGIN_PORT,
        DEFAULT_TIMEOUT_SECS,
    )
}

#[allow(clippy::too_many_arguments)]
pub fn send_connect_with_port(
    ip: &str,
    pin: &str,
    proxy_url: &str,
    proxy_token: &str,
    cookies: &str,
    include_proxy: bool,
    include_cookies: bool,
    port: u16,
    timeout_secs: u64,
) -> ConnectResult {
    let ip = ip.trim();
    let pin = pin.trim();
    if !is_valid_ipv4(ip) {
        return ConnectResult {
            ok: false,
            status: None,
            message: format!("invalid 3DS IP address: {ip:?}"),
        };
    }
    if !is_valid_pin(pin) {
        return ConnectResult {
            ok: false,
            status: None,
            message: "PIN must be exactly 6 digits".into(),
        };
    }
    if include_proxy && normalize_proxy_url(proxy_url).is_empty() {
        return ConnectResult {
            ok: false,
            status: None,
            message: "proxy URL is empty (start the proxy first)".into(),
        };
    }

    let body = build_login_body(
        pin,
        proxy_url,
        proxy_token,
        cookies,
        include_proxy,
        include_cookies,
    );
    let url = format!("http://{ip}:{port}{LOGIN_PATH}");
    let agent = ureq::AgentBuilder::new()
        .timeout_connect(Duration::from_secs(timeout_secs))
        .timeout_read(Duration::from_secs(timeout_secs))
        .timeout_write(Duration::from_secs(timeout_secs))
        .build();
    let resp = agent
        .post(&url)
        .set("Content-Type", "application/x-www-form-urlencoded")
        .set("Host", &format!("{ip}:{port}"))
        .send_bytes(&body);
    let (status, raw) = match resp {
        Ok(r) => {
            let status = r.status();
            let mut s = String::new();
            let _ = r.into_reader().read_to_string(&mut s);
            (status, s)
        }
        Err(ureq::Error::Status(code, r)) => {
            let mut s = String::new();
            let _ = r.into_reader().read_to_string(&mut s);
            (code, s)
        }
        Err(e) => {
            return ConnectResult {
                ok: false,
                status: None,
                message: format!("could not reach 3DS at {ip}: {e}"),
            }
        }
    };

    let clean = truncate140(summarize_reply(&raw.trim()));
    match status {
        200 => ConnectResult {
            ok: true,
            status: Some(200),
            message: if clean.is_empty() {
                "Connected! Saved on 3DS.".into()
            } else {
                clean
            },
        },
        403 => ConnectResult {
            ok: false,
            status: Some(403),
            message: if clean.is_empty() {
                "wrong PIN (403)".into()
            } else {
                clean
            },
        },
        400 => ConnectResult {
            ok: false,
            status: Some(400),
            message: if clean.is_empty() {
                "bad request (400) — check IP/PIN fields".into()
            } else {
                clean
            },
        },
        code => ConnectResult {
            ok: false,
            status: Some(code),
            message: if clean.is_empty() {
                format!("unexpected reply ({code})")
            } else {
                clean
            },
        },
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write as _;
    use std::net::TcpListener;

    #[test]
    fn body_fields_and_no_trailing_slash() {
        let body = build_login_body("123456", "http://192.168.1.5:8787///", "tok", "SID=x", true, true);
        let fields = form_decode(std::str::from_utf8(&body).unwrap());
        assert_eq!(fields["pin"], "123456");
        assert_eq!(fields["proxy_url"], "http://192.168.1.5:8787");
        assert_eq!(fields["proxy_token"], "tok");
        assert_eq!(fields["cookies"], "SID=x");
        assert_eq!(normalize_proxy_url("http://h:1/"), "http://h:1");
        assert_eq!(normalize_proxy_url("  http://h:1///  "), "http://h:1");
    }

    #[test]
    fn body_respects_toggles() {
        let body = build_login_body("123456", "http://h:8787", "tok", "SID=x", false, false);
        let text = std::str::from_utf8(&body).unwrap();
        assert_eq!(text, "pin=123456");
        let body2 = build_login_body("123456", "http://h:8787", "tok", "SID=x", true, false);
        let f2 = form_decode(std::str::from_utf8(&body2).unwrap());
        assert!(!f2.contains_key("cookies"));
        assert!(f2.contains_key("proxy_url"));
        let body3 = build_login_body("123456", "http://h:8787", "tok", "SID=x y+z", false, true);
        let f3 = form_decode(std::str::from_utf8(&body3).unwrap());
        assert_eq!(f3["cookies"], "SID=x y+z");
    }

    #[test]
    fn validation_errors_are_clean_results() {
        let r = send_connect("not-an-ip", "123456", "http://h:1", "t", "", true, true);
        assert!(!r.ok);
        assert_eq!(r.status, None);
        assert!(r.message.contains("invalid 3DS IP"), "{}", r.message);

        let r = send_connect("192.168.1.9", "12345", "http://h:1", "t", "", true, true);
        assert!(!r.ok);
        assert!(r.message.contains("6 digits"), "{}", r.message);

        let r = send_connect("192.168.1.9", "123456", "", "t", "", true, true);
        assert!(!r.ok);
        assert!(r.message.contains("proxy URL is empty"), "{}", r.message);

        assert!(is_valid_pin("123456"));
        assert!(!is_valid_pin("12345a"));
        assert!(!is_valid_pin("1234567"));
        assert!(!is_valid_pin(""));
    }

    #[test]
    fn summarize_reply_strips_html() {
        let err_html = "<!doctype html><html><body><div class=\"err\">Wrong PIN (3 left)</div></body></html>";
        assert_eq!(summarize_reply(err_html), "Wrong PIN (3 left)");
        let ok_html = "<!doctype html><html><head><style>body{color:red}</style></head><body><h2>Connected!</h2><p>Saved settings.</p></body></html>";
        assert_eq!(summarize_reply(ok_html), "Saved settings.");
        let generic = "<html><head><style>x{}</style></head><body><div>All done</div></body></html>";
        assert_eq!(summarize_reply(generic), "All done");
        assert_eq!(summarize_reply("plain text reply"), "plain text reply");
        assert_eq!(summarize_reply(""), "");
        let long = summarize_reply(&"x".repeat(300));
        assert_eq!(long.chars().count(), 140);
    }

    #[test]
    fn wire_format_host_header_and_statuses() {
        // Mock 3DS portal: raw TCP server capturing the exact request.
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let captured = std::sync::Arc::new(std::sync::Mutex::new(String::new()));
        let captured2 = captured.clone();
        let server = std::thread::spawn(move || {
            for _ in 0..2 {
                let (mut stream, _) = listener.accept().unwrap();
                let mut buf = Vec::new();
                let mut chunk = [0u8; 4096];
                // Read headers first.
                loop {
                    let n = stream.read(&mut chunk).unwrap();
                    if n == 0 {
                        break;
                    }
                    buf.extend_from_slice(&chunk[..n]);
                    let text = String::from_utf8_lossy(&buf).to_string();
                    if let Some(pos) = text.find("\r\n\r\n") {
                        let head = &text[..pos];
                        let len: usize = head
                            .lines()
                            .find(|l| l.to_lowercase().starts_with("content-length:"))
                            .and_then(|l| l.split(':').nth(1))
                            .and_then(|v| v.trim().parse().ok())
                            .unwrap_or(0);
                        if text.len() >= pos + 4 + len {
                            break;
                        }
                    }
                }
                let raw = String::from_utf8_lossy(&buf).to_string();
                *captured2.lock().unwrap() = raw.clone();
                let pin_ok = raw.contains("pin=123456");
                let (code, word) = if pin_ok { (200, "ok") } else { (403, "no") };
                let resp = format!(
                    "HTTP/1.1 {code} X\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{word}",
                    word.len()
                );
                let _ = stream.write_all(resp.as_bytes());
            }
        });

        let ok = send_connect_with_port(
            "127.0.0.1",
            "123456",
            "http://192.168.1.5:8787/",
            "tok",
            "SID=x",
            true,
            true,
            port,
            10,
        );
        assert!(ok.ok, "{}", ok.message);
        assert_eq!(ok.status, Some(200));
        let raw = captured.lock().unwrap().clone();
        assert!(raw.starts_with("POST /login"), "raw: {raw}");
        assert!(
            raw.to_lowercase().contains(&format!("host: 127.0.0.1:{port}")),
            "raw: {raw}"
        );
        assert!(
            raw.to_lowercase()
                .contains("content-type: application/x-www-form-urlencoded"),
            "raw: {raw}"
        );
        let body = raw.split("\r\n\r\n").nth(1).unwrap_or("");
        let fields = form_decode(body);
        assert_eq!(fields["pin"], "123456");
        assert_eq!(fields["proxy_url"], "http://192.168.1.5:8787");
        assert_eq!(fields["proxy_token"], "tok");
        assert_eq!(fields["cookies"], "SID=x");

        let bad = send_connect_with_port(
            "127.0.0.1",
            "000000",
            "http://192.168.1.5:8787",
            "tok",
            "SID=x",
            true,
            true,
            port,
            10,
        );
        assert!(!bad.ok);
        assert_eq!(bad.status, Some(403));
        let _ = server.join();
    }
}

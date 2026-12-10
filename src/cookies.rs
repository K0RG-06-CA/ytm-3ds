//! YouTube auth-cookie extraction for the 3DS login POST.
//!
//! Only `.youtube.com` / `music.youtube.com` cookies with allowlisted
//! names are kept. The resulting `Cookie:` header value is always at
//! most 64 KB; oversized cookies are dropped whole (never truncated
//! mid-value).
//!
//! Sources: a local Netscape `cookies.txt` (parsed directly), or a
//! browser via `yt-dlp --cookies-from-browser <browser>` (handles each
//! browser's own cookie decryption).

use std::fmt;
use std::path::{Path, PathBuf};
use std::process::Command;

use crate::config::generate_proxy_token;
use crate::proxy::run_with_timeout;

/// Auth cookie names the 3DS client / Innertube layer needs (spec list).
pub const ALLOWED_COOKIE_NAMES: [&str; 13] = [
    "SAPISID",
    "__Secure-3PAPISID",
    "SID",
    "HSID",
    "SSID",
    "APISID",
    "__Secure-1PAPISID",
    "__Secure-1PSID",
    "__Secure-3PSID",
    "LOGIN_INFO",
    "SIDCC",
    "__Secure-1PSIDCC",
    "__Secure-3PSIDCC",
];

pub const MAX_COOKIE_HEADER_BYTES: usize = 64 * 1024;
pub const BROWSER_SOURCES: [&str; 3] = ["Firefox", "Chrome", "Edge"];

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cookie {
    pub domain: String,
    pub name: String,
    pub value: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CookieError(pub String);

impl fmt::Display for CookieError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.0)
    }
}
impl std::error::Error for CookieError {}

pub fn is_allowed_domain(domain: &str) -> bool {
    let host = domain.trim().trim_start_matches('.').to_lowercase();
    host == "youtube.com"
        || host.ends_with(".youtube.com")
        || host == "music.youtube.com"
        || host.ends_with(".music.youtube.com")
}

pub fn is_allowed_cookie_name(name: &str) -> bool {
    ALLOWED_COOKIE_NAMES.contains(&name)
}

/// A cookie value is safe to emit raw only when it cannot break out of
/// its `name=value` pair (no separators, whitespace, or controls).
fn is_safe_cookie_value(value: &str) -> bool {
    !value.is_empty()
        && value
            .chars()
            .all(|c| c != ';' && !c.is_whitespace() && !c.is_control())
}

/// Filter to allowed auth cookies and render `name=value; ...`.
///
/// Order follows [`ALLOWED_COOKIE_NAMES`] so the 64 KB cap drops the
/// least important cookies first.
pub fn build_cookie_header(cookies: &[Cookie]) -> String {
    let mut by_name: Vec<(&str, &str)> = Vec::new();
    for c in cookies {
        if is_allowed_cookie_name(&c.name)
            && is_allowed_domain(&c.domain)
            && is_safe_cookie_value(&c.value)
            && !by_name.iter().any(|(n, _)| *n == c.name.as_str()) {
                by_name.push((c.name.as_str(), c.value.as_str()));
            }
    }
    let mut parts: Vec<String> = Vec::new();
    let mut size = 0usize;
    for name in ALLOWED_COOKIE_NAMES {
        let Some(&(_, value)) = by_name.iter().find(|(n, _)| *n == name) else {
            continue;
        };
        let piece = format!("{name}={value}");
        let extra = piece.len() + if parts.is_empty() { 0 } else { 2 };
        if size + extra > MAX_COOKIE_HEADER_BYTES {
            continue;
        }
        size += extra;
        parts.push(piece);
    }
    parts.join("; ")
}

/// Parse Netscape `cookies.txt` content (tab- or whitespace-separated).
pub fn parse_cookies_txt(text: &str) -> Vec<Cookie> {
    let mut cookies = Vec::new();
    for raw_line in text.lines() {
        let mut line = raw_line.trim();
        if line.is_empty() {
            continue;
        }
        if let Some(rest) = line.strip_prefix("#HttpOnly_") {
            line = rest.trim();
        } else if line.starts_with('#') {
            continue;
        }
        let fields: Vec<&str> = if line.contains('\t') {
            line.split('\t').collect()
        } else {
            line.split_whitespace().collect()
        };
        if fields.len() < 7 {
            continue;
        }
        cookies.push(Cookie {
            domain: fields[0].to_string(),
            name: fields[5].to_string(),
            value: fields[6].to_string(),
        });
    }
    cookies
}

/// Refuse absurd cookie files before reading them into memory.
const MAX_COOKIES_FILE_BYTES: u64 = 1024 * 1024;

pub fn load_cookies_txt(path: &Path) -> Result<String, CookieError> {
    if !path.is_file() {
        return Err(CookieError(format!(
            "cookies file not found: {}",
            path.display()
        )));
    }
    if let Ok(m) = std::fs::metadata(path) {
        if m.len() > MAX_COOKIES_FILE_BYTES {
            return Err(CookieError(format!(
                "cookies file too large ({} bytes): {}",
                m.len(),
                path.display()
            )));
        }
    }
    // Read through a capped handle (metadata alone can be raced).
    use std::io::Read as _;
    let mut f = std::fs::File::open(path).map_err(|e| {
        CookieError(format!("could not read cookies file {}: {e}", path.display()))
    })?;
    let mut text = String::new();
    f.by_ref()
        .take(MAX_COOKIES_FILE_BYTES + 1)
        .read_to_string(&mut text)
        .map_err(|e| {
            CookieError(format!("could not read cookies file {}: {e}", path.display()))
        })?;
    if text.len() as u64 > MAX_COOKIES_FILE_BYTES {
        return Err(CookieError(format!(
            "cookies file too large: {}",
            path.display()
        )));
    }
    Ok(build_cookie_header(&parse_cookies_txt(&text)))
}

fn fresh_cookie_temp_dir() -> Result<PathBuf, CookieError> {
    for _ in 0..8 {
        let dir = std::env::temp_dir().join(format!(
            "ytm3ds-cookies-{}-{}",
            std::process::id(),
            &generate_proxy_token()[..8]
        ));
        match std::fs::create_dir(&dir) {
            Ok(()) => {
                #[cfg(unix)]
                {
                    use std::os::unix::fs::PermissionsExt;
                    if let Err(e) = std::fs::set_permissions(
                        &dir,
                        std::fs::Permissions::from_mode(0o700),
                    ) {
                        let _ = std::fs::remove_dir_all(&dir);
                        return Err(CookieError(format!(
                            "could not restrict cookie temp dir permissions: {e}"
                        )));
                    }
                }
                return Ok(dir);
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => {
                return Err(CookieError(format!(
                    "could not create temp dir: {e}"
                )))
            }
        }
    }
    Err(CookieError(
        "could not create a fresh temp dir for cookies".into(),
    ))
}

fn remove_cookie_temp_dir(dir: &Path) -> Result<(), CookieError> {
    std::fs::remove_dir_all(dir).map_err(|e| {
        CookieError(format!(
            "could not remove cookie temp dir {}: {e}",
            dir.display()
        ))
    })
}

/// Extract via `yt-dlp --cookies-from-browser <source>` into a temp file.
pub fn browser_cookie_header(source: &str) -> Result<String, CookieError> {
    let tmp_dir = fresh_cookie_temp_dir()?;
    let cookies_file = tmp_dir.join("cookies.txt");
    let argv: Vec<String> = vec![
        "--cookies-from-browser".into(),
        source.to_lowercase(),
        "--cookies".into(),
        cookies_file.to_string_lossy().to_string(),
        "--skip-download".into(),
        "--no-warnings".into(),
        "https://music.youtube.com/".into(),
    ];
    let mut cmd = Command::new("yt-dlp");
    cmd.current_dir(&tmp_dir);
    cmd.arg("--ignore-config");
    cmd.args(argv);
    let result = run_with_timeout(&mut cmd, std::time::Duration::from_secs(60), None);
    match result {
        Err(e) => {
            let _ = remove_cookie_temp_dir(&tmp_dir);
            Err(CookieError(format!(
                "could not read {source} cookies: {e}"
            )))
        }
        Ok(out) => {
            let combined = String::from_utf8_lossy(&out.stderr).to_string()
                + &String::from_utf8_lossy(&out.stdout);
            let tail = combined
                .lines().rfind(|l| !l.trim().is_empty())
                .unwrap_or("yt-dlp produced no cookies file")
                .to_string();
            if !out.status.success() {
                let _ = remove_cookie_temp_dir(&tmp_dir);
                return Err(CookieError(format!(
                    "could not read {source} cookies (exit {}): {tail}",
                    out.status.code().unwrap_or(-1)
                )));
            }
            if !cookies_file.is_file() {
                let _ = remove_cookie_temp_dir(&tmp_dir);
                return Err(CookieError(format!(
                    "could not read {source} cookies: {tail}"
                )));
            }
            if let Ok(m) = std::fs::metadata(&cookies_file) {
                if m.len() > MAX_COOKIES_FILE_BYTES {
                    let _ = remove_cookie_temp_dir(&tmp_dir);
                    return Err(CookieError(format!(
                        "could not read {source} cookies: exported file too large ({} bytes)",
                        m.len()
                    )));
                }
            }
            match std::fs::read_to_string(&cookies_file) {
                Ok(text) => {
                    let header = build_cookie_header(&parse_cookies_txt(&text));
                    // Auth cookies must not linger in temp storage on
                    // the success path; report cleanup failure.
                    remove_cookie_temp_dir(&tmp_dir)?;
                    Ok(header)
                }
                Err(e) => {
                    let _ = remove_cookie_temp_dir(&tmp_dir);
                    Err(CookieError(format!(
                        "could not read {source} cookies: {e}"
                    )))
                }
            }
        }
    }
}

/// Return the filtered `Cookie:` header value for `source`.
pub fn extract_cookie_header(
    source: &str,
    cookies_txt_path: Option<&Path>,
) -> Result<String, CookieError> {
    let header = if source == "cookies.txt" {
        let Some(p) = cookies_txt_path else {
            return Err(CookieError("choose a cookies.txt file first".into()));
        };
        load_cookies_txt(p)?
    } else if BROWSER_SOURCES.contains(&source) {
        browser_cookie_header(source)?
    } else {
        return Err(CookieError(format!("unknown cookie source: {source:?}")));
    };
    if header.is_empty() {
        return Err(CookieError(
            "no YouTube auth cookies found for this source; \
             sign in to music.youtube.com in that browser first"
                .into(),
        ));
    }
    Ok(header)
}

#[cfg(test)]
mod tests {
    use super::*;

    const COOKIE_FILE: &str = "\
# Netscape HTTP Cookie File\n\
.youtube.com\tTRUE\t/\tTRUE\t1893456000\tSAPISID\tsapisid-value\n\
.youtube.com\tTRUE\t/\tTRUE\t1893456000\tSID\tsid-value\n\
music.youtube.com\tTRUE\t/\tTRUE\t1893456000\t__Secure-3PAPISID\tsecure-value\n\
.google.com\tTRUE\t/\tTRUE\t1893456000\tSID\tgoogle-sid\n\
.youtube.com\tTRUE\t/\tTRUE\t1893456000\tNOTALLOWED\tnope\n\
.example.com\tTRUE\t/\tTRUE\t1893456000\tLOGIN_INFO\tother\n\
.youtube.com\tTRUE\t/\tTRUE\t1893456000\tCONSENT\tconsent-val\n";

    #[test]
    fn parse_and_filter_allowlist() {
        let cookies = parse_cookies_txt(COOKIE_FILE);
        assert_eq!(cookies.len(), 7);
        let header = build_cookie_header(&cookies);
        assert!(header.contains("SAPISID=sapisid-value"), "{header}");
        assert!(header.contains("SID=sid-value"), "{header}");
        assert!(header.contains("__Secure-3PAPISID=secure-value"), "{header}");
        assert!(!header.contains("google-sid"));
        assert!(!header.contains("NOTALLOWED"));
        assert!(!header.contains("LOGIN_INFO")); // example.com only
        assert!(!header.contains("CONSENT")); // not on the spec allowlist
        // Order follows ALLOWED_COOKIE_NAMES (SAPISID first).
        assert!(header.starts_with("SAPISID="), "{header}");
    }

    #[test]
    fn domain_allowlist_edges() {
        assert!(is_allowed_domain(".youtube.com"));
        assert!(is_allowed_domain("youtube.com"));
        assert!(is_allowed_domain("music.youtube.com"));
        assert!(is_allowed_domain(".music.youtube.com"));
        assert!(is_allowed_domain("www.youtube.com"));
        assert!(!is_allowed_domain(".google.com"));
        assert!(!is_allowed_domain("evil-youtube.com"));
        assert!(!is_allowed_domain("youtube.com.evil.com"));
        assert!(!is_allowed_domain("notyoutube.com"));
        assert!(!is_allowed_domain(""));
    }

    #[test]
    fn all_spec_names_allowed() {
        for name in [
            "SAPISID", "__Secure-3PAPISID", "SID", "HSID", "SSID", "APISID",
            "__Secure-1PAPISID", "__Secure-1PSID", "__Secure-3PSID", "LOGIN_INFO",
            "SIDCC", "__Secure-1PSIDCC", "__Secure-3PSIDCC",
        ] {
            assert!(is_allowed_cookie_name(name), "{name}");
            let header = build_cookie_header(&[Cookie {
                domain: ".youtube.com".into(),
                name: name.into(),
                value: "v".into(),
            }]);
            assert_eq!(header, format!("{name}=v"));
        }
        assert!(!is_allowed_cookie_name("SOCS"));
        assert!(!is_allowed_cookie_name("sid")); // case-sensitive
    }

    #[test]
    fn header_under_64kb_oversized_dropped_whole() {
        let cookies = vec![
            Cookie {
                domain: ".youtube.com".into(),
                name: "__Secure-3PSID".into(),
                value: "x".repeat(70 * 1024),
            },
            Cookie {
                domain: ".youtube.com".into(),
                name: "SAPISID".into(),
                value: "s".repeat(100),
            },
        ];
        let header = build_cookie_header(&cookies);
        assert!(header.len() <= MAX_COOKIE_HEADER_BYTES);
        assert!(header.contains("SAPISID="));
        assert!(!header.contains("__Secure-3PSID=")); // dropped whole, not truncated
        assert_eq!(MAX_COOKIE_HEADER_BYTES, 64 * 1024);
    }

    #[test]
    fn load_cookies_txt_file() {
        let dir = std::env::temp_dir().join(format!(
            "ytm3ds-cookies-test-{}",
            std::process::id()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("cookies.txt");
        std::fs::write(&path, COOKIE_FILE).unwrap();
        let header = load_cookies_txt(&path).unwrap();
        assert!(header.starts_with("SAPISID="), "{header}");
        let _ = std::fs::remove_dir_all(&dir);
        assert!(load_cookies_txt(&path).is_err());
    }

    #[test]
    fn unsafe_cookie_values_dropped() {
        for bad in ["x; SID=evil", "a b", "a\tb", "a\rb", "line\nbreak", ""] {
            let header = build_cookie_header(&[Cookie {
                domain: ".youtube.com".into(),
                name: "SID".into(),
                value: bad.to_string(),
            }]);
            assert!(header.is_empty(), "value {bad:?} must be dropped, got {header:?}");
        }
        let ok = build_cookie_header(&[Cookie {
            domain: ".youtube.com".into(),
            name: "SAPISID".into(),
            value: "abc-DEF_123".into(),
        }]);
        assert_eq!(ok, "SAPISID=abc-DEF_123");
    }

    #[test]
    fn httponly_prefix_parsed_comments_skipped() {
        let text = "#HttpOnly_.youtube.com\tTRUE\t/\tTRUE\t1\tSID\thttp-val\n# comment\nshort line\n";
        let cookies = parse_cookies_txt(text);
        assert_eq!(cookies.len(), 1);
        assert_eq!(cookies[0].value, "http-val");
    }
}

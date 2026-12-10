//! Persistent user configuration.
//!
//! Config lives in the OS application-data directory — never in `System32`
//! and never in the repository root. The proxy token is generated once with
//! a CSPRNG (`rand` OS entropy, 16 bytes, base64url => 22 chars, mirroring
//! Python `secrets.token_urlsafe(16)`) and persisted in `config.json`.

use std::fs;
use std::io::{self, Write as _};
use std::path::PathBuf;

use rand::RngCore;
use serde::{Deserialize, Serialize};

use crate::proxy::MIN_TOKEN_LEN;

pub const APP_DIR_NAME: &str = "YTM-3DS Companion";
pub const DEFAULT_PORT: u16 = 8787;
pub const DEFAULT_COOKIE_SOURCE: &str = "cookies.txt";
pub const COOKIE_SOURCES: [&str; 4] = ["Firefox", "Chrome", "Edge", "cookies.txt"];
pub const UI_THEMES: [&str; 2] = ["win_vista", "metro"];

pub fn default_config_dir() -> PathBuf {
    if let Some(dirs) = directories::ProjectDirs::from("", "", APP_DIR_NAME) {
        return dirs.config_dir().to_path_buf();
    }
    // Fallback: home directory (still never repo root / System32).
    let home = directories::UserDirs::new()
        .map(|u| u.home_dir().to_path_buf())
        .unwrap_or_else(|| PathBuf::from("."));
    home.join(APP_DIR_NAME)
}

/// Base64url-encode bytes without padding.
fn base64url_no_pad(bytes: &[u8]) -> String {
    const ALPHABET: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    let mut out = String::with_capacity(bytes.len().div_ceil(3) * 4);
    for chunk in bytes.chunks(3) {
        let mut buf = [0u8; 3];
        buf[..chunk.len()].copy_from_slice(chunk);
        let n = u32::from_be_bytes([0, buf[0], buf[1], buf[2]]);
        out.push(ALPHABET[(n >> 18) as usize & 63] as char);
        out.push(ALPHABET[(n >> 12) as usize & 63] as char);
        if chunk.len() > 1 {
            out.push(ALPHABET[(n >> 6) as usize & 63] as char);
        }
        if chunk.len() > 2 {
            out.push(ALPHABET[n as usize & 63] as char);
        }
    }
    out
}

pub fn generate_proxy_token() -> String {
    let mut bytes = [0u8; 16];
    rand::thread_rng().fill_bytes(&mut bytes);
    base64url_no_pad(&bytes)
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AppConfig {
    pub port: u16,
    pub proxy_token: String,
    pub cookie_source: String,
    pub include_proxy: bool,
    pub include_cookies: bool,
    pub last_3ds_ip: String,
    pub lan_ip: String,
    pub download_folder: String,
    pub ui_theme: String,
    #[serde(skip)]
    pub config_dir: PathBuf,
}

impl Default for AppConfig {
    fn default() -> Self {
        Self {
            port: DEFAULT_PORT,
            proxy_token: generate_proxy_token(),
            cookie_source: DEFAULT_COOKIE_SOURCE.to_string(),
            include_proxy: true,
            include_cookies: true,
            last_3ds_ip: String::new(),
            lan_ip: String::new(),
            download_folder: String::new(),
            ui_theme: "win_vista".to_string(),
            config_dir: default_config_dir(),
        }
    }
}

impl AppConfig {
    pub fn new(config_dir: PathBuf) -> Self {
        Self {
            config_dir,
            ..Self::default()
        }
    }

    pub fn config_path(&self) -> PathBuf {
        self.config_dir.join("config.json")
    }

    pub fn cache_dir(&self) -> PathBuf {
        self.config_dir.join("cache")
    }

    /// Load from disk if present; tolerate missing/corrupt files and
    /// invalid individual fields (fall back to defaults field-by-field).
    pub fn load(&mut self) -> &mut Self {
        // Capped read from an open handle: a growing/huge file cannot
        // exhaust memory before parsing. Missing file = first run.
        let mut raw = String::new();
        match fs::File::open(self.config_path()) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => return self,
            Err(_) => {
                self.backup_corrupt_config();
                return self;
            }
            Ok(mut f) => {
                use std::io::Read as _;
                const MAX_CONFIG_BYTES: u64 = 1024 * 1024;
                if std::io::Read::by_ref(&mut f).take(MAX_CONFIG_BYTES + 1).read_to_string(&mut raw).is_err()
                    || raw.len() as u64 > MAX_CONFIG_BYTES
                {
                    self.backup_corrupt_config();
                    return self;
                }
            }
        }
        let data: serde_json::Value = match serde_json::from_str(&raw) {
            Ok(v) => v,
            Err(_) => {
                self.backup_corrupt_config();
                return self;
            }
        };
        let Some(obj) = data.as_object() else {
            self.backup_corrupt_config();
            return self;
        };
        if let Some(p) = obj.get("port").and_then(|v| v.as_u64()) {
            if (1..=65535).contains(&p) {
                self.port = p as u16;
            }
        }
        if let Some(t) = obj.get("proxy_token").and_then(|v| v.as_str()) {
            // Fail closed: never adopt an empty/too-short stored token.
            if t.len() >= MIN_TOKEN_LEN {
                self.proxy_token = t.to_string();
            }
        }
        if let Some(s) = obj.get("cookie_source").and_then(|v| v.as_str()) {
            if COOKIE_SOURCES.contains(&s) {
                self.cookie_source = s.to_string();
            }
        }
        if let Some(b) = obj.get("include_proxy").and_then(|v| v.as_bool()) {
            self.include_proxy = b;
        }
        if let Some(b) = obj.get("include_cookies").and_then(|v| v.as_bool()) {
            self.include_cookies = b;
        }
        if let Some(s) = obj.get("last_3ds_ip").and_then(|v| v.as_str()) {
            self.last_3ds_ip = s.to_string();
        }
        if let Some(s) = obj.get("lan_ip").and_then(|v| v.as_str()) {
            self.lan_ip = s.to_string();
        }
        if let Some(s) = obj.get("download_folder").and_then(|v| v.as_str()) {
            self.download_folder = s.to_string();
        }
        if let Some(s) = obj.get("ui_theme").and_then(|v| v.as_str()) {
            if UI_THEMES.contains(&s) {
                self.ui_theme = s.to_string();
            }
        }
        self
    }

    /// Move an unparseable config aside (timestamped) so a later save
    /// never silently destroys the only copy of a token-bearing file.
    fn backup_corrupt_config(&self) {
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0);
        let backup = self
            .config_dir
            .join(format!("config.json.corrupt-{stamp}"));
        let _ = fs::rename(self.config_path(), backup);
    }

    pub fn save(&self) -> io::Result<PathBuf> {
        fs::create_dir_all(&self.config_dir)?;
        fs::create_dir_all(self.cache_dir())?;
        let payload = serde_json::to_string_pretty(self)
            .map_err(io::Error::other)?;
        let path = self.config_path();
        // Unique temp name + create_new: never follow a pre-planted file
        // or symlink at a predictable `config.tmp` path.
        let mut last_err: Option<io::Error> = None;
        for _ in 0..4 {
            let tmp = self
                .config_dir
                .join(format!("config-{}.tmp", &generate_proxy_token()[..8]));
            let mut file = match fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(&tmp)
            {
                Ok(f) => f,
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {
                    last_err = Some(e);
                    continue;
                }
                Err(e) => return Err(e),
            };
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                if let Err(e) = file.set_permissions(fs::Permissions::from_mode(0o600)) {
                    let _ = fs::remove_file(&tmp);
                    return Err(e);
                }
            }
            if let Err(e) = file.write_all(format!("{payload}\n").as_bytes()) {
                let _ = fs::remove_file(&tmp);
                return Err(e);
            }
            drop(file);
            match fs::rename(&tmp, &path) {
                Ok(()) => return Ok(path),
                Err(e) => {
                    let _ = fs::remove_file(&tmp);
                    return Err(e);
                }
            }
        }
        Err(last_err.unwrap_or_else(|| {
            io::Error::new(io::ErrorKind::AlreadyExists, "could not create config temp file")
        }))
    }

    pub fn regenerate_token(&mut self) -> &str {
        self.proxy_token = generate_proxy_token();
        &self.proxy_token
    }
}

pub fn load_config(config_dir: Option<PathBuf>) -> AppConfig {
    let mut cfg = match config_dir {
        Some(d) => AppConfig::new(d),
        None => AppConfig::default(),
    };
    cfg.load();
    cfg
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn tmp_dir(tag: &str) -> PathBuf {
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!(
            "ytm3ds-cfg-test-{tag}-{}-{stamp}",
            std::process::id()
        ));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn roundtrip_persists_all_fields() {
        let dir = tmp_dir("roundtrip");
        let mut cfg = AppConfig::new(dir.clone());
        assert_eq!(cfg.ui_theme, "win_vista");
        cfg.port = 9001;
        cfg.last_3ds_ip = "192.168.1.42".into();
        cfg.cookie_source = "Chrome".into();
        cfg.download_folder = "D:/music".into();
        cfg.ui_theme = "metro".into();
        cfg.include_proxy = false;
        let token = cfg.proxy_token.clone();
        cfg.save().unwrap();

        // config.json on disk must not embed config_dir.
        let raw = fs::read_to_string(cfg.config_path()).unwrap();
        assert!(!raw.contains("config_dir"), "raw: {raw}");

        let loaded = load_config(Some(dir.clone()));
        assert_eq!(loaded.port, 9001);
        assert_eq!(loaded.proxy_token, token);
        assert_eq!(loaded.last_3ds_ip, "192.168.1.42");
        assert_eq!(loaded.cookie_source, "Chrome");
        assert_eq!(loaded.download_folder, "D:/music");
        assert_eq!(loaded.ui_theme, "metro");
        assert!(!loaded.include_proxy);
        assert_eq!(loaded.cache_dir(), dir.join("cache"));
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn token_generated_and_regenerated() {
        let mut cfg = AppConfig::new(PathBuf::from("unused"));
        assert_eq!(cfg.proxy_token.len(), 22); // token_urlsafe(16)
        assert!(cfg
            .proxy_token
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_'));
        let old = cfg.proxy_token.clone();
        cfg.regenerate_token();
        assert_ne!(cfg.proxy_token, old);
        assert_ne!(generate_proxy_token(), generate_proxy_token());
    }

    #[test]
    fn default_dir_never_repo_or_system32() {
        let path = default_config_dir();
        let text = path.to_string_lossy().to_lowercase().replace('\\', "/");
        assert!(!text.contains("system32"), "{text}");
        assert!(path.is_absolute(), "{text}");
        // Must be under the user profile / APPDATA, not the checkout.
        let repo = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .to_string_lossy()
            .to_lowercase()
            .replace('\\', "/");
        assert!(!text.starts_with(&repo), "{text} vs {repo}");
    }

    #[test]
    fn load_tolerates_corrupt_and_invalid_fields() {
        let dir = tmp_dir("corrupt");
        fs::write(
            dir.join("config.json"),
            r#"{"port": 99999, "proxy_token": "", "ui_theme": "nope", "cookie_source": "Safari", "include_proxy": false}"#,
        )
        .unwrap();
        let cfg = load_config(Some(dir.clone()));
        assert_eq!(cfg.port, DEFAULT_PORT);
        assert_eq!(cfg.proxy_token.len(), 22);
        assert_eq!(cfg.ui_theme, "win_vista");
        assert_eq!(cfg.cookie_source, "cookies.txt");
        assert!(!cfg.include_proxy);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn base64url_vectors() {
        assert_eq!(base64url_no_pad(b""), "");
        assert_eq!(base64url_no_pad(b"\xff\xff\xff"), "____");
        assert_eq!(base64url_no_pad(&[0u8; 16]).len(), 22);
    }
}

//! Built-in stream proxy — must match YTM-3DS v1.1.0 exactly.
//!
//! * `GET /health` -> `200 {"ok": true, "service": "ytm-3ds-proxy"}`
//! * `GET /stream/<videoId>` with header `X-Proxy-Token`:
//!   - `videoId` must match `^[A-Za-z0-9_-]{11}$` (else 400)
//!   - token compared in constant time (else 401)
//!   - never 301/302 — success is always `200` with raw audio bytes and
//!     an exact `Content-Length`
//!   - audio extracted with `yt-dlp` behind a per-videoId lock + disk cache
//!   - only WebM/Opus (`1A 45 DF A3`), Ogg (`OggS`), MP3 (`ID3` /
//!     `FF FB`|`FF F3`|`FF F2`), or WAV (`RIFF....WAVE`) bytes served,
//!     max 64 MB — raw M4A/AAC rejected (415)
//!
//! YouTube extraction is delegated to `yt-dlp` via `std::process::Command`.

use std::collections::HashMap;
use std::fmt;
use std::fs;
use std::io::Read;
use std::net::{TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;

use subtle::ConstantTimeEq;
use tiny_http::{Header, Method, Response, Server, StatusCode};

pub const VIDEO_ID_LEN: usize = 11;
pub const YTDLP_FORMAT: &str =
    "bestaudio[ext=webm]/bestaudio[acodec=opus]/bestaudio[ext=mp3]/bestaudio";
pub const MAX_STREAM_BYTES: u64 = 64 * 1024 * 1024;
pub const SERVICE_NAME: &str = "ytm-3ds-proxy";
pub const AUDIO_SUFFIXES: [&str; 5] = [".webm", ".opus", ".ogg", ".mp3", ".wav"];

pub fn has_audio_suffix(path: &Path) -> bool {
    let ext = path
        .extension()
        .map(|x| x.to_string_lossy().to_lowercase())
        .unwrap_or_default();
    AUDIO_SUFFIXES.contains(&format!(".{ext}").as_str())
}

fn content_type_for_kind(kind: &str) -> &'static str {
    match kind {
        "webm" => "audio/webm",
        "ogg" => "audio/ogg",
        "mp3" => "audio/mpeg",
        "wav" => "audio/wav",
        _ => "application/octet-stream",
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ProxyError {
    /// yt-dlp failed or is unavailable.
    Extract(String),
    /// Bytes are not WebM/Ogg/MP3/WAV (e.g. raw M4A).
    Unsupported(String),
    /// Audio exceeds the 64 MB cap.
    TooLarge(String),
}

impl fmt::Display for ProxyError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            ProxyError::Extract(m) | ProxyError::Unsupported(m) | ProxyError::TooLarge(m) => {
                write!(f, "{m}")
            }
        }
    }
}
impl std::error::Error for ProxyError {}

pub fn is_valid_video_id(video_id: &str) -> bool {
    video_id.len() == VIDEO_ID_LEN
        && video_id
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-')
}

/// Constant-time token comparison (lengths may leak; values must not).
pub fn token_matches(provided: &str, expected: &str) -> bool {
    provided.as_bytes().ct_eq(expected.as_bytes()).into()
}

// ---------------------------------------------------------------------------
// Audio validation
// ---------------------------------------------------------------------------

/// Return `webm|ogg|mp3|wav` for supported magic bytes, else None.
pub fn sniff_audio_kind(data: &[u8]) -> Option<&'static str> {
    if data.len() >= 4 && data[0..4] == [0x1A, 0x45, 0xDF, 0xA3] {
        return Some("webm");
    }
    if data.len() >= 4 && &data[0..4] == b"OggS" {
        return Some("ogg");
    }
    if data.len() >= 3 && &data[0..3] == b"ID3" {
        return Some("mp3");
    }
    if data.len() >= 2 && data[0] == 0xFF && matches!(data[1], 0xFB | 0xF3 | 0xF2) {
        return Some("mp3");
    }
    if data.len() >= 12 && &data[0..4] == b"RIFF" && &data[8..12] == b"WAVE" {
        return Some("wav");
    }
    None
}

/// Validate a file on disk; return its kind or raise.
pub fn validate_audio_file(path: &Path) -> Result<&'static str, ProxyError> {
    let size = fs::metadata(path)
        .map(|m| m.len())
        .map_err(|e| ProxyError::Extract(format!("cannot stat {}: {e}", path.display())))?;
    if size == 0 {
        return Err(ProxyError::Unsupported(format!(
            "empty audio file: {}",
            path.display()
        )));
    }
    if size > MAX_STREAM_BYTES {
        return Err(ProxyError::TooLarge(format!(
            "audio exceeds 64 MB cap ({size} bytes): {}",
            path.display()
        )));
    }
    let mut head = [0u8; 12];
    let mut f = fs::File::open(path)
        .map_err(|e| ProxyError::Extract(format!("cannot read {}: {e}", path.display())))?;
    let n = f
        .read(&mut head)
        .map_err(|e| ProxyError::Extract(format!("cannot read {}: {e}", path.display())))?;
    sniff_audio_kind(&head[..n]).ok_or_else(|| {
        ProxyError::Unsupported(format!(
            "unsupported audio container in {} (expected WebM/Ogg/MP3/WAV; raw M4A/AAC not allowed)",
            path.display()
        ))
    })
}

// ---------------------------------------------------------------------------
// yt-dlp plumbing
// ---------------------------------------------------------------------------

/// Command prefix for yt-dlp (plain executable on PATH).
pub fn ytdlp_command() -> Vec<String> {
    vec!["yt-dlp".to_string()]
}

pub fn yt_dlp_available() -> bool {
    Command::new("yt-dlp")
        .arg("--version")
        .output()
        .map(|o| o.status.success())
        .unwrap_or(false)
}

pub fn get_yt_dlp_version() -> String {
    match Command::new("yt-dlp").arg("--version").output() {
        Ok(out) => {
            let v = String::from_utf8_lossy(&out.stdout).trim().to_string();
            if v.is_empty() {
                "unknown".to_string()
            } else {
                v
            }
        }
        Err(_) => "not installed".to_string(),
    }
}

/// Self-update yt-dlp (`yt-dlp -U`); return a short human-readable result.
pub fn update_yt_dlp() -> String {
    match Command::new("yt-dlp").arg("-U").output() {
        Ok(out) => {
            let combined = String::from_utf8_lossy(&out.stdout).to_string()
                + &String::from_utf8_lossy(&out.stderr);
            combined
                .lines()
                .filter(|l| !l.trim().is_empty())
                .last()
                .map(|l| l.to_string())
                .unwrap_or_else(|| format!("yt-dlp updated (exit {})", out.status.code().unwrap_or(-1)))
        }
        Err(e) => format!("yt-dlp is not installed; run: pip install -U yt-dlp ({e})"),
    }
}

// ---------------------------------------------------------------------------
// Extractor (per-videoId lock + disk cache)
// ---------------------------------------------------------------------------

type LogFn = Arc<dyn Fn(&str) + Send + Sync>;
type ExtractHook =
    Arc<dyn Fn(&str, &Path) -> Result<PathBuf, ProxyError> + Send + Sync>;

pub struct StreamExtractor {
    pub cache_dir: PathBuf,
    log: LogFn,
    locks: Mutex<HashMap<String, Arc<Mutex<()>>>>,
    /// Test seam: replaces the yt-dlp extraction step.
    hook: Option<ExtractHook>,
}

impl StreamExtractor {
    pub fn new(cache_dir: impl Into<PathBuf>) -> Self {
        let cache_dir = cache_dir.into();
        let _ = fs::create_dir_all(&cache_dir);
        Self {
            cache_dir,
            log: Arc::new(|_| {}),
            locks: Mutex::new(HashMap::new()),
            hook: None,
        }
    }

    pub fn with_log(cache_dir: impl Into<PathBuf>, log: LogFn) -> Self {
        let mut s = Self::new(cache_dir);
        s.log = log;
        s
    }

    fn lock_for(&self, video_id: &str) -> Arc<Mutex<()>> {
        let mut guard = self.locks.lock().unwrap();
        guard
            .entry(video_id.to_string())
            .or_insert_with(|| Arc::new(Mutex::new(())))
            .clone()
    }

    pub fn cached_path(&self, video_id: &str) -> Option<PathBuf> {
        let mut candidates: Vec<PathBuf> = Vec::new();
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                let p = e.path();
                if p.is_file()
                    && p.file_stem().map(|s| s == video_id).unwrap_or(false)
                    && has_audio_suffix(&p)
                {
                    candidates.push(p);
                }
            }
        }
        candidates.sort();
        candidates
            .into_iter()
            .find(|p| validate_audio_file(p).is_ok())
    }

    pub fn extract(&self, video_id: &str) -> Result<PathBuf, ProxyError> {
        if !is_valid_video_id(video_id) {
            return Err(ProxyError::Extract(format!("invalid videoId: {video_id:?}")));
        }
        if let Some(p) = self.cached_path(video_id) {
            return Ok(p);
        }
        let lock = self.lock_for(video_id);
        let _guard = lock.lock().unwrap();
        if let Some(p) = self.cached_path(video_id) {
            return Ok(p);
        }
        self.extract_uncached(video_id)
    }

    fn extract_uncached(&self, video_id: &str) -> Result<PathBuf, ProxyError> {
        if let Some(hook) = &self.hook {
            return hook(video_id, &self.cache_dir);
        }
        let url = format!("https://music.youtube.com/watch?v={video_id}");
        let template = self
            .cache_dir
            .join(format!("{video_id}.%(ext)s"))
            .to_string_lossy()
            .to_string();
        let mut cmd = Command::new("yt-dlp");
        cmd.args(["-f", YTDLP_FORMAT, "-o", &template, "--no-playlist", "--restrict-filenames"])
            .arg(&url);
        (self.log)(&format!("extracting {video_id} with yt-dlp..."));
        let out = cmd.output().map_err(|e| {
            ProxyError::Extract(format!(
                "yt-dlp is not installed; run: pip install -U yt-dlp ({e})"
            ))
        })?;
        let mut candidates: Vec<PathBuf> = Vec::new();
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                let p = e.path();
                if p.is_file()
                    && p.file_stem().map(|s| s == video_id).unwrap_or(false)
                    && has_audio_suffix(&p)
                {
                    candidates.push(p);
                }
            }
        }
        candidates.sort();
        if !out.status.success() || candidates.is_empty() {
            let combined = String::from_utf8_lossy(&out.stderr).to_string()
                + &String::from_utf8_lossy(&out.stdout);
            let tail = combined
                .lines()
                .filter(|l| !l.trim().is_empty())
                .last()
                .map(|l| l.to_string())
                .unwrap_or_else(|| format!("exit {}", out.status.code().unwrap_or(-1)));
            return Err(ProxyError::Extract(format!(
                "yt-dlp extraction failed for {video_id}: {tail}"
            )));
        }
        let path = candidates[0].clone();
        match validate_audio_file(&path) {
            Ok(_) => Ok(path),
            Err(e) => {
                let _ = fs::remove_file(&path);
                Err(e)
            }
        }
    }

    pub fn cache_size_bytes(&self) -> u64 {
        let mut total = 0u64;
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                if let Ok(m) = e.metadata() {
                    if m.is_file() {
                        total += m.len();
                    }
                }
            }
        }
        total
    }

    /// Delete cached stream files; return freed byte count.
    pub fn clear_cache(&self) -> u64 {
        let mut freed = 0u64;
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                let p = e.path();
                if p.is_file() {
                    if let Ok(m) = e.metadata() {
                        freed += m.len();
                    }
                    let _ = fs::remove_file(&p);
                }
            }
        }
        freed
    }
}

// ---------------------------------------------------------------------------
// HTTP server
// ---------------------------------------------------------------------------

fn close_header() -> Header {
    // One request per connection: tiny_http is a single-threaded accept
    // loop, so a pooled keep-alive socket would otherwise block it (and
    // block shutdown) while new connections wait in the backlog.
    Header::from_bytes(b"Connection", b"close").unwrap()
}

fn json_response(status: u16, body: String) -> Response<std::io::Cursor<Vec<u8>>> {
    let header = Header::from_bytes(b"Content-Type", b"application/json").unwrap();
    Response::from_string(body)
        .with_status_code(StatusCode(status))
        .with_header(header)
        .with_header(close_header())
}

fn error_response(status: u16, message: &str) -> Response<std::io::Cursor<Vec<u8>>> {
    // Manual JSON escape for the message (quotes/backslash/control).
    let mut esc = String::new();
    for c in message.chars() {
        match c {
            '"' => esc.push_str("\\\""),
            '\\' => esc.push_str("\\\\"),
            '\n' => esc.push_str("\\n"),
            '\r' => esc.push_str("\\r"),
            '\t' => esc.push_str("\\t"),
            c if (c as u32) < 0x20 => esc.push_str(&format!("\\u{:04x}", c as u32)),
            c => esc.push(c),
        }
    }
    json_response(status, format!("{{\"ok\": false, \"error\": \"{esc}\"}}"))
}

struct HandlerState {
    token: String,
    extractor: Arc<StreamExtractor>,
    log: LogFn,
}

fn handle_request(request: tiny_http::Request, state: &HandlerState) {
    let method = request.method().clone();
    let url = request.url().to_string();
    let path = url.split('?').next().unwrap_or("").to_string();
    (state.log)(&format!("{method} {path}"));

    if path == "/health" && matches!(method, Method::Get | Method::Head) {
        let _ = request.respond(json_response(
            200,
            "{\"ok\": true, \"service\": \"ytm-3ds-proxy\"}".to_string(),
        ));
        return;
    }

    if let Some(video_id) = path.strip_prefix("/stream/") {
        if video_id.contains('/') || !matches!(method, Method::Get | Method::Head) {
            let _ = request.respond(error_response(404, "not found"));
            return;
        }
        if !is_valid_video_id(video_id) {
            let _ = request.respond(error_response(400, "invalid videoId"));
            return;
        }
        let provided = request
            .headers()
            .iter()
            .find(|h| h.field.as_str().as_str().eq_ignore_ascii_case("X-Proxy-Token"))
            .map(|h| h.value.as_str().to_string())
            .unwrap_or_default();
        if !token_matches(&provided, &state.token) {
            let _ = request.respond(error_response(401, "invalid proxy token"));
            return;
        }
        let result = state
            .extractor
            .extract(video_id)
            .and_then(|p| validate_audio_file(&p).map(|k| (p, k)))
            .and_then(|(p, k)| {
                fs::read(&p)
                    .map(|d| (d, k))
                    .map_err(|e| ProxyError::Extract(format!("cache read failed: {e}")))
            });
        match result {
            Ok((data, kind)) => {
                let ct = Header::from_bytes(b"Content-Type", content_type_for_kind(kind).as_bytes())
                    .unwrap();
                let is_head = method == Method::Head;
                let resp = if is_head {
                    Response::from_data(Vec::new())
                        .with_status_code(StatusCode(200))
                        .with_header(close_header())
                        .with_header(ct)
                } else {
                    Response::from_data(data)
                        .with_status_code(StatusCode(200))
                        .with_header(close_header())
                        .with_header(ct)
                };
                let _ = request.respond(resp);
            }
            Err(ProxyError::Unsupported(m)) => {
                let _ = request.respond(error_response(415, &m));
            }
            Err(ProxyError::TooLarge(m)) => {
                let _ = request.respond(error_response(413, &m));
            }
            Err(ProxyError::Extract(m)) => {
                let _ = request.respond(error_response(502, &m));
            }
        }
        return;
    }

    let _ = request.respond(error_response(404, "not found"));
}

fn free_port(host: &str) -> u16 {
    let bind_addr = match host {
        "0.0.0.0" => "127.0.0.1:0".to_string(),
        h if h.contains(':') => h.to_string(),
        h => format!("{h}:0"),
    };
    TcpListener::bind(bind_addr.as_str())
        .and_then(|l| l.local_addr())
        .map(|a| a.port())
        .unwrap_or(0)
}

/// Start/stop wrapper around the proxy HTTP server.
pub struct StreamProxy {
    pub host: String,
    pub port: u16,
    pub token: String,
    pub extractor: Arc<StreamExtractor>,
    log: LogFn,
    running: Arc<AtomicBool>,
    bound_port: u16,
    handle: Option<JoinHandle<()>>,
}

impl StreamProxy {
    pub fn new(
        host: &str,
        port: u16,
        token: &str,
        cache_dir: impl Into<PathBuf>,
        log: Option<LogFn>,
        extractor: Option<Arc<StreamExtractor>>,
    ) -> Self {
        let log: LogFn = log.unwrap_or_else(|| Arc::new(|_| {}));
        let extractor = extractor.unwrap_or_else(|| {
            Arc::new(StreamExtractor::with_log(cache_dir.into(), log.clone()))
        });
        Self {
            host: host.to_string(),
            port,
            token: token.to_string(),
            extractor,
            log,
            running: Arc::new(AtomicBool::new(false)),
            bound_port: port,
            handle: None,
        }
    }

    pub fn with_extractor(
        host: &str,
        port: u16,
        token: &str,
        extractor: Arc<StreamExtractor>,
    ) -> Self {
        Self::new(host, port, token, extractor.cache_dir.clone(), None, Some(extractor))
    }

    pub fn is_running(&self) -> bool {
        self.handle.is_some()
    }

    pub fn bound_port(&self) -> u16 {
        self.bound_port
    }

    pub fn proxy_url(&self, lan_ip: &str) -> String {
        format!("http://{lan_ip}:{}", self.bound_port())
    }

    pub fn start(&mut self) -> Result<(), ProxyError> {
        if self.is_running() {
            return Ok(());
        }
        let port = if self.port == 0 {
            free_port(&self.host)
        } else {
            self.port
        };
        let addr = format!("{}:{port}", self.host);
        let server = Server::http(&addr)
            .map_err(|e| ProxyError::Extract(format!("could not bind {addr}: {e}")))?;
        self.bound_port = port;
        self.running.store(true, Ordering::SeqCst);
        let state = HandlerState {
            token: self.token.clone(),
            extractor: self.extractor.clone(),
            log: self.log.clone(),
        };
        let running = self.running.clone();
        let log = self.log.clone();
        self.handle = Some(std::thread::spawn(move || {
            for request in server.incoming_requests() {
                if !running.load(Ordering::SeqCst) {
                    break;
                }
                handle_request(request, &state);
            }
            let _ = log;
        }));
        (self.log)(&format!("proxy listening on {}:{}", self.host, self.bound_port));
        Ok(())
    }

    pub fn stop(&mut self) {
        if self.handle.is_none() {
            return;
        }
        self.running.store(false, Ordering::SeqCst);
        // Wake the blocking accept loop with a complete dummy request
        // (a bare TCP connect would leave tiny_http waiting for a request).
        if let Ok(mut s) = TcpStream::connect(format!("127.0.0.1:{}", self.bound_port)) {
            use std::io::Write as _;
            let _ = s.write_all(b"GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
            let _ = s.flush();
        }
        if let Some(h) = self.handle.take() {
            let _ = h.join();
        }
        (self.log)("proxy stopped");
    }

    pub fn cache_size_bytes(&self) -> u64 {
        self.extractor.cache_size_bytes()
    }

    pub fn clear_cache(&self) -> u64 {
        self.extractor.clear_cache()
    }
}

impl Drop for StreamProxy {
    fn drop(&mut self) {
        self.stop();
    }
}

/// Backwards-friendly alias.
pub type ProxyServer = StreamProxy;

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicUsize;

    const WEBM: &[u8] = b"\x1a\x45\xdf\xa3rest-of-webm-frame";
    const M4A: &[u8] = b"\x00\x00\x00\x18ftypM4A \x00\x00\x00\x00";
    const TOKEN: &str = "test-token-123";

    fn tmp_dir(tag: &str) -> PathBuf {
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!(
            "ytm3ds-proxy-test-{tag}-{}-{stamp}",
            std::process::id()
        ));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    struct FakeExtractor {
        extractor: Arc<StreamExtractor>,
        calls: Arc<AtomicUsize>,
    }

    fn fake_extractor(dir: &Path) -> FakeExtractor {
        let calls = Arc::new(AtomicUsize::new(0));
        let mut ex = StreamExtractor::new(dir.to_path_buf());
        let calls2 = calls.clone();
        ex.hook = Some(Arc::new(move |video_id: &str, cache_dir: &Path| {
            calls2.fetch_add(1, Ordering::SeqCst);
            let (name, data): (&str, &[u8]) = if video_id == "m4aTrack001" {
                ("m4aTrack001.m4a", M4A)
            } else {
                // Layout: "<videoId>.webm"
                let owned = format!("{video_id}.webm");
                let p = cache_dir.join(&owned);
                fs::write(&p, WEBM).unwrap();
                return Ok(p);
            };
            let p = cache_dir.join(name);
            fs::write(&p, data).unwrap();
            Ok(p)
        }));
        FakeExtractor {
            extractor: Arc::new(ex),
            calls,
        }
    }

    fn http_get(port: u16, path: &str, token: Option<&str>) -> (u16, Vec<u8>, String) {
        let mut req = ureq::get(&format!("http://127.0.0.1:{port}{path}")).set("Connection", "close");
        if let Some(t) = token {
            req = req.set("X-Proxy-Token", t);
        }
        match req.call() {
            Ok(resp) => {
                let status = resp.status();
                let len = resp
                    .header("Content-Length")
                    .unwrap_or("0")
                    .to_string();
                let mut body = Vec::new();
                resp.into_reader().read_to_end(&mut body).unwrap();
                (status, body, len)
            }
            Err(ureq::Error::Status(code, resp)) => {
                let mut body = Vec::new();
                let _ = resp.into_reader().read_to_end(&mut body);
                (code, body, String::new())
            }
            Err(e) => panic!("request failed: {e}"),
        }
    }

    #[test]
    fn sniff_magic_bytes() {
        assert_eq!(sniff_audio_kind(b"\x1a\x45\xdf\xa3rest"), Some("webm"));
        assert_eq!(sniff_audio_kind(b"OggSrest"), Some("ogg"));
        assert_eq!(sniff_audio_kind(b"ID3rest"), Some("mp3"));
        assert_eq!(sniff_audio_kind(b"\xff\xfb\x90\x00"), Some("mp3"));
        assert_eq!(sniff_audio_kind(b"\xff\xf3\x90\x00"), Some("mp3"));
        assert_eq!(sniff_audio_kind(b"\xff\xf2\x90\x00"), Some("mp3"));
        assert_eq!(sniff_audio_kind(b"RIFF\x24\x00\x00\x00WAVE"), Some("wav"));
        assert_eq!(sniff_audio_kind(b"\x00\x00\x00\x18ftypM4A "), None);
        assert_eq!(sniff_audio_kind(b"<html>nope</html>"), None);
        assert_eq!(sniff_audio_kind(b"RIFF\x24\x00\x00\x00AVI "), None);
        assert_eq!(sniff_audio_kind(b""), None);
        assert_eq!(sniff_audio_kind(b"\xff"), None);
    }

    #[test]
    fn validate_rejects_m4a_and_empty() {
        let dir = tmp_dir("validate");
        let m4a = dir.join("x.m4a");
        fs::write(&m4a, M4A).unwrap();
        assert!(matches!(
            validate_audio_file(&m4a),
            Err(ProxyError::Unsupported(_))
        ));
        let empty = dir.join("e.webm");
        fs::write(&empty, b"").unwrap();
        assert!(validate_audio_file(&empty).is_err());
        let ok = dir.join("ok.webm");
        fs::write(&ok, WEBM).unwrap();
        assert_eq!(validate_audio_file(&ok).unwrap(), "webm");
        assert_eq!(MAX_STREAM_BYTES, 64 * 1024 * 1024);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn video_id_validation() {
        assert!(is_valid_video_id("abc123XYZ_0"));
        assert!(is_valid_video_id("dQw4w9WgXcQ"));
        assert!(!is_valid_video_id("bad!"));
        assert!(!is_valid_video_id("shrt"));
        assert!(!is_valid_video_id(&"x".repeat(17)));
        assert!(!is_valid_video_id(&"x".repeat(10)));
        assert!(token_matches("tok", "tok"));
        assert!(!token_matches("tok", "nope"));
        assert!(!token_matches("", "tok"));
    }

    #[test]
    fn proxy_http_contract() {
        let dir = tmp_dir("contract");
        let fake = fake_extractor(&dir);
        let mut proxy =
            StreamProxy::with_extractor("127.0.0.1", 0, TOKEN, fake.extractor.clone());
        proxy.start().unwrap();
        let port = proxy.bound_port();
        assert_ne!(port, 0);

        // /health
        let (status, body, _) = http_get(port, "/health", None);
        assert_eq!(status, 200);
        assert_eq!(
            serde_json::from_slice::<serde_json::Value>(&body).unwrap(),
            serde_json::json!({"ok": true, "service": "ytm-3ds-proxy"})
        );

        // /stream ok + exact length + cache hit on second request
        let (status, body, len) = http_get(port, "/stream/abc123XYZ_0", Some(TOKEN));
        assert_eq!(status, 200, "{}", String::from_utf8_lossy(&body));
        assert_eq!(body, WEBM);
        assert_eq!(len.parse::<usize>().unwrap(), WEBM.len());
        let (status2, body2, _) = http_get(port, "/stream/abc123XYZ_0", Some(TOKEN));
        assert_eq!(status2, 200);
        assert_eq!(body2, WEBM);
        assert_eq!(fake.calls.load(Ordering::SeqCst), 1, "second hit must use cache");

        // 401 bad / missing token
        let (s, _, _) = http_get(port, "/stream/abc123XYZ_0", Some("wrong"));
        assert_eq!(s, 401);
        let (s, _, _) = http_get(port, "/stream/abc123XYZ_0", None);
        assert_eq!(s, 401);

        // 400 bad ids (with valid token)
        for path in ["/stream/bad!", "/stream/shrt", "/stream/xxxxxxxxxxxxxxxxx"] {
            let (s, _, _) = http_get(port, path, Some(TOKEN));
            assert_eq!(s, 400, "{path}");
        }

        // 415 M4A rejection
        let (s, _, _) = http_get(port, "/stream/m4aTrack001", Some(TOKEN));
        assert_eq!(s, 415);

        // 404 unknown
        let (s, _, _) = http_get(port, "/nope", None);
        assert_eq!(s, 404);

        // cache helpers
        assert!(proxy.cache_size_bytes() > 0);
        let freed = proxy.clear_cache();
        assert!(freed > 0);
        assert_eq!(proxy.cache_size_bytes(), 0);

        proxy.stop();
        assert!(!proxy.is_running());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn ytdlp_helpers_do_not_panic() {
        let _ = get_yt_dlp_version();
        let _ = yt_dlp_available();
    }
}

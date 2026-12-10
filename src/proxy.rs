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

use std::fmt;
use std::fs;
use std::io::{Read, Write as _};
use std::net::{TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use subtle::ConstantTimeEq;

pub const VIDEO_ID_LEN: usize = 11;
pub const YTDLP_FORMAT: &str =
    "bestaudio[ext=webm]/bestaudio[acodec=opus]/bestaudio[ext=mp3]/bestaudio";
pub const MAX_STREAM_BYTES: u64 = 64 * 1024 * 1024;
pub const MAX_CACHE_BYTES: u64 = 512 * 1024 * 1024;
/// yt-dlp extraction deadline; a hung subprocess is killed after this.
pub const EXTRACT_TIMEOUT: Duration = Duration::from_secs(180);
/// Minimum accepted proxy-token length (generated tokens are 22 chars).
pub const MIN_TOKEN_LEN: usize = 16;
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
/// Empty or too-short expected tokens never match (fail closed).
pub fn token_matches(provided: &str, expected: &str) -> bool {
    if expected.len() < MIN_TOKEN_LEN {
        return false;
    }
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
    let mut f = fs::File::open(path)
        .map_err(|e| ProxyError::Extract(format!("cannot read {}: {e}", path.display())))?;
    let mut head = Vec::new();
    Read::by_ref(&mut f)
        .take(12)
        .read_to_end(&mut head)
        .map_err(|e| ProxyError::Extract(format!("cannot read {}: {e}", path.display())))?;
    sniff_audio_kind(&head).ok_or_else(|| {
        ProxyError::Unsupported(format!(
            "unsupported audio container in {} (expected WebM/Ogg/MP3/WAV; raw M4A/AAC not allowed)",
            path.display()
        ))
    })
}

/// Open once, read at most `MAX_STREAM_BYTES + 1`, and validate the exact
/// bytes that will be sent (no stat/read race).
pub fn read_validated_audio(path: &Path) -> Result<(Vec<u8>, &'static str), ProxyError> {
    let mut f = fs::File::open(path)
        .map_err(|e| ProxyError::Extract(format!("cannot read {}: {e}", path.display())))?;
    let mut data = Vec::new();
    Read::by_ref(&mut f)
        .take(MAX_STREAM_BYTES + 1)
        .read_to_end(&mut data)
        .map_err(|e| ProxyError::Extract(format!("cannot read {}: {e}", path.display())))?;
    if data.len() as u64 > MAX_STREAM_BYTES {
        return Err(ProxyError::TooLarge(format!(
            "audio exceeds 64 MB cap ({} bytes): {}",
            data.len(),
            path.display()
        )));
    }
    if data.is_empty() {
        return Err(ProxyError::Unsupported(format!(
            "empty audio file: {}",
            path.display()
        )));
    }
    let kind = sniff_audio_kind(&data).ok_or_else(|| {
        ProxyError::Unsupported(format!(
            "unsupported audio container in {} (expected WebM/Ogg/MP3/WAV; raw M4A/AAC not allowed)",
            path.display()
        ))
    })?;
    Ok((data, kind))
}

pub(crate) fn max_filesize_arg() -> String {
    format!("{}M", MAX_STREAM_BYTES / 1024 / 1024)
}

// ---------------------------------------------------------------------------
// yt-dlp plumbing
// ---------------------------------------------------------------------------

/// Command prefix for yt-dlp (plain executable on PATH).
pub fn ytdlp_command() -> Vec<String> {
    vec!["yt-dlp".to_string()]
}

pub fn yt_dlp_available() -> bool {
    let mut cmd = Command::new("yt-dlp");
    cmd.current_dir(std::env::temp_dir());
    cmd.args(["--ignore-config", "--version"]);
    run_with_timeout(&mut cmd, Duration::from_secs(10), None)
        .map(|o| o.status.success())
        .unwrap_or(false)
}

pub fn get_yt_dlp_version() -> String {
    let mut cmd = Command::new("yt-dlp");
    cmd.current_dir(std::env::temp_dir());
    cmd.args(["--ignore-config", "--version"]);
    match run_with_timeout(&mut cmd, Duration::from_secs(10), None) {
        Ok(out) if out.status.success() => {
            let v = String::from_utf8_lossy(&out.stdout).trim().to_string();
            if v.is_empty() {
                "unknown".to_string()
            } else {
                v
            }
        }
        Ok(out) => format!("unknown (exit {})", out.status.code().unwrap_or(-1)),
        Err(ProxyError::Extract(m)) if m.contains("timed out") => "unknown (timeout)".into(),
        Err(_) => "not installed".to_string(),
    }
}

/// Self-update yt-dlp (`yt-dlp -U`); return a short human-readable result.
pub fn update_yt_dlp(cancel: Option<&AtomicBool>) -> String {
    let mut cmd = Command::new("yt-dlp");
    cmd.current_dir(std::env::temp_dir());
    cmd.args(["--ignore-config", "-U"]);
    match run_with_timeout(&mut cmd, Duration::from_secs(600), cancel) {
        Ok(out) if out.status.success() => {
            let combined = String::from_utf8_lossy(&out.stdout).to_string()
                + &String::from_utf8_lossy(&out.stderr);
            combined
                .lines().rfind(|l| !l.trim().is_empty())
                .map(|l| l.to_string())
                .unwrap_or_else(|| format!("yt-dlp updated (exit {})", out.status.code().unwrap_or(-1)))
        }
        Ok(out) => {
            let combined = String::from_utf8_lossy(&out.stderr).to_string()
                + &String::from_utf8_lossy(&out.stdout);
            let tail = combined
                .lines().rfind(|l| !l.trim().is_empty())
                .unwrap_or("no output")
                .to_string();
            format!(
                "yt-dlp update failed (exit {}): {tail}",
                out.status.code().unwrap_or(-1)
            )
        }
        Err(e) => e.to_string(),
    }
}

/// Retained output cap per stream (tail kept; excess drained+discarded so
/// a verbose child can never deadlock on a full OS pipe buffer).
const IO_CAPTURE_CAP: usize = 1024 * 1024;

/// Kill a child and (on Windows) its whole process tree so grandchildren
/// cannot linger holding inherited pipe ends past the deadline.
fn kill_child_tree(child: &mut std::process::Child) {
    #[cfg(windows)]
    {
        let _ = Command::new("taskkill")
            .args(["/PID", &child.id().to_string(), "/T", "/F"])
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .status();
    }
    let _ = child.kill();
}

/// Run a command with a hard deadline; kill the child on expiry or cancel.
/// Both output streams are drained concurrently into capped buffers.
pub(crate) fn run_with_timeout(
    cmd: &mut Command,
    timeout: Duration,
    cancel: Option<&AtomicBool>,
) -> Result<std::process::Output, ProxyError> {
    cmd.stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped());
    let mut child = cmd.spawn().map_err(|e| {
        if e.kind() == std::io::ErrorKind::NotFound {
            ProxyError::Extract(format!(
                "yt-dlp is not installed; run: pip install -U yt-dlp ({e})"
            ))
        } else {
            ProxyError::Extract(format!("could not run yt-dlp ({e})"))
        }
    })?;
    fn drain<R: Read + Send + 'static>(
        mut pipe: R,
        tx: std::sync::mpsc::Sender<(bool, Vec<u8>)>,
        is_stdout: bool,
    ) {
        std::thread::spawn(move || {
            let mut buf: Vec<u8> = Vec::new();
            let mut chunk = [0u8; 8192];
            loop {
                match pipe.read(&mut chunk) {
                    Ok(0) | Err(_) => break,
                    Ok(n) => {
                        buf.extend_from_slice(&chunk[..n]);
                        if buf.len() > 2 * IO_CAPTURE_CAP {
                            let drop_n = buf.len() - IO_CAPTURE_CAP;
                            buf.drain(..drop_n); // keep the tail
                        }
                    }
                }
            }
            if buf.len() > IO_CAPTURE_CAP {
                let excess = buf.len() - IO_CAPTURE_CAP;
                buf.drain(..excess);
            }
            let _ = tx.send((is_stdout, buf));
        });
    }
    let (tx, rx) = std::sync::mpsc::channel::<(bool, Vec<u8>)>();
    if let Some(out) = child.stdout.take() {
        drain(out, tx.clone(), true);
    }
    if let Some(err) = child.stderr.take() {
        drain(err, tx.clone(), false);
    }
    drop(tx);
    let start = Instant::now();
    let mut kill_reason: Option<String> = None;
    let status: std::process::ExitStatus;
    loop {
        match child.try_wait() {
            Ok(Some(s)) => {
                status = s;
                break;
            }
            Ok(None) => {
                if cancel.is_some_and(|c| c.load(Ordering::SeqCst)) {
                    kill_reason = Some("cancelled".into());
                    kill_child_tree(&mut child);
                    status = child.wait().map_err(|e| {
                        ProxyError::Extract(format!("yt-dlp wait failed: {e}"))
                    })?;
                    break;
                }
                if start.elapsed() >= timeout {
                    kill_reason = Some(format!("yt-dlp timed out after {}s", timeout.as_secs()));
                    kill_child_tree(&mut child);
                    status = child.wait().map_err(|e| {
                        ProxyError::Extract(format!("yt-dlp wait failed: {e}"))
                    })?;
                    break;
                }
                std::thread::sleep(Duration::from_millis(50));
            }
            Err(e) => {
                return Err(ProxyError::Extract(format!("yt-dlp wait failed: {e}")));
            }
        }
    }
    // Collect drained output with a short grace period (a descendant
    // holding a pipe end must not block us past the deadline).
    let (mut stdout, mut stderr) = (Vec::new(), Vec::new());
    for _ in 0..2 {
        match rx.recv_timeout(Duration::from_millis(500)) {
            Ok((true, buf)) => stdout = buf,
            Ok((false, buf)) => stderr = buf,
            Err(_) => break,
        }
    }
    if let Some(reason) = kill_reason {
        return Err(ProxyError::Extract(reason));
    }
    Ok(std::process::Output {
        status,
        stdout,
        stderr,
    })
}

// ---------------------------------------------------------------------------
// Extractor (per-videoId lock + disk cache)
// ---------------------------------------------------------------------------

type LogFn = Arc<dyn Fn(&str) + Send + Sync>;
type ExtractHook =
    Arc<dyn Fn(&str, &Path) -> Result<PathBuf, ProxyError> + Send + Sync>;

/// Fixed striped locks hashed by video ID (bounded memory: no per-ID map).
const LOCK_STRIPES: usize = 64;

pub struct StreamExtractor {
    pub cache_dir: PathBuf,
    log: LogFn,
    locks: [Arc<Mutex<()>>; LOCK_STRIPES],
    /// Cache-dir creation failure recorded at construction (fail fast on use).
    dir_error: Mutex<Option<String>>,
    /// Test seam: replaces the yt-dlp extraction step.
    hook: Option<ExtractHook>,
}

impl StreamExtractor {
    pub fn new(cache_dir: impl Into<PathBuf>) -> Self {
        let cache_dir = cache_dir.into();
        let dir_error = match fs::create_dir_all(&cache_dir) {
            Ok(()) => None,
            Err(e) => Some(format!(
                "could not create cache dir {}: {e}",
                cache_dir.display()
            )),
        };
        Self {
            cache_dir,
            log: Arc::new(|_| {}),
            locks: std::array::from_fn(|_| Arc::new(Mutex::new(()))),
            dir_error: Mutex::new(dir_error),
            hook: None,
        }
    }

    pub fn with_log(cache_dir: impl Into<PathBuf>, log: LogFn) -> Self {
        let mut s = Self::new(cache_dir);
        s.log = log;
        s
    }

    fn lock_for(&self, video_id: &str) -> Arc<Mutex<()>> {
        // FNV-1a over the ID bytes selects a fixed stripe.
        let mut hash: u64 = 0xcbf2_9ce4_8422_2325;
        for b in video_id.as_bytes() {
            hash ^= u64::from(*b);
            hash = hash.wrapping_mul(0x0000_0100_0000_01b3);
        }
        self.locks[(hash % LOCK_STRIPES as u64) as usize].clone()
    }

    /// True when this file's video stripe is currently held (in use).
    fn file_in_use(&self, path: &Path) -> bool {
        let Some(stem) = path.file_stem().map(|s| s.to_string_lossy().to_string()) else {
            return false;
        };
        let lock = self.lock_for(&stem);
        let held = lock.try_lock().is_err();
        held
    }

    /// Evict oldest cache files until total size is at or under the quota.
    fn enforce_cache_quota(&self) {
        let mut files: Vec<(std::time::SystemTime, u64, PathBuf)> = Vec::new();
        let mut total = 0u64;
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                let p = e.path();
                if !p.is_file() {
                    continue;
                }
                if let Ok(m) = e.metadata() {
                    total += m.len();
                    let modified = m
                        .modified()
                        .unwrap_or(std::time::SystemTime::UNIX_EPOCH);
                    files.push((modified, m.len(), p));
                }
            }
        }
        if total <= MAX_CACHE_BYTES {
            return;
        }
        files.sort_by_key(|(t, _, _)| *t);
        for (_, size, p) in files {
            if total <= MAX_CACHE_BYTES {
                break;
            }
            if self.file_in_use(&p) {
                continue; // being read by an active stream; evict later
            }
            if fs::remove_file(&p).is_ok() {
                total = total.saturating_sub(size);
            }
        }
    }

    /// Remove stale partial downloads for one video (`<id>.*.part`).
    fn clean_video_leftovers(&self, video_id: &str) {
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                let p = e.path();
                let name = p.file_name().map(|n| n.to_string_lossy().to_string());
                if let Some(name) = name {
                    if name.starts_with(&format!("{video_id}.")) && name.ends_with(".part") {
                        let _ = fs::remove_file(&p);
                    }
                }
            }
        }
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
        if let Some(msg) = self
            .dir_error
            .lock()
            .unwrap_or_else(|p| p.into_inner())
            .clone()
        {
            return Err(ProxyError::Extract(msg));
        }
        if !is_valid_video_id(video_id) {
            return Err(ProxyError::Extract(format!("invalid videoId: {video_id:?}")));
        }
        if let Some(p) = self.cached_path(video_id) {
            return Ok(p);
        }
        let lock = self.lock_for(video_id);
        let _guard = lock.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
        if let Some(p) = self.cached_path(video_id) {
            return Ok(p);
        }
        self.extract_uncached(video_id)
    }

    /// Like [`Self::extract`] but reads the validated bytes while still
    /// holding the per-video lock, so quota/clear cannot delete the file
    /// mid-read.
    pub fn extract_data(
        &self,
        video_id: &str,
    ) -> Result<(Vec<u8>, &'static str), ProxyError> {
        if let Some(msg) = self
            .dir_error
            .lock()
            .unwrap_or_else(|p| p.into_inner())
            .clone()
        {
            return Err(ProxyError::Extract(msg));
        }
        if !is_valid_video_id(video_id) {
            return Err(ProxyError::Extract(format!("invalid videoId: {video_id:?}")));
        }
        let lock = self.lock_for(video_id);
        let _guard = lock.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
        let path = match self.cached_path(video_id) {
            Some(p) => p,
            None => self.extract_uncached(video_id)?,
        };
        read_validated_audio(&path)
    }

    fn extract_uncached(&self, video_id: &str) -> Result<PathBuf, ProxyError> {
        if let Some(hook) = &self.hook {
            let path = hook(video_id, &self.cache_dir)?;
            self.enforce_cache_quota();
            return Ok(path);
        }
        let url = format!("https://music.youtube.com/watch?v={video_id}");
        let template = self
            .cache_dir
            .join(format!("{video_id}.%(ext)s"))
            .to_string_lossy()
            .to_string();
        let max_filesize = max_filesize_arg();
        let mut cmd = Command::new("yt-dlp");
        cmd.current_dir(&self.cache_dir);
        cmd.args([
            "-f",
            YTDLP_FORMAT,
            "-o",
            &template,
            "--no-playlist",
            "--restrict-filenames",
            "--ignore-config",
            "--max-filesize",
            &max_filesize,
            "--",
        ])
        .arg(&url);
        (self.log)(&format!("extracting {video_id} with yt-dlp..."));
        let out = match run_with_timeout(&mut cmd, EXTRACT_TIMEOUT, None) {
            Ok(o) => o,
            Err(e) => {
                self.clean_video_leftovers(video_id);
                self.enforce_cache_quota();
                return Err(e);
            }
        };
        let mut candidates: Vec<PathBuf> = Vec::new();
        let mut unsupported: Vec<PathBuf> = Vec::new();
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                let p = e.path();
                if !p.is_file() {
                    continue;
                }
                if p.file_stem().map(|s| s == video_id).unwrap_or(false) {
                    if has_audio_suffix(&p) {
                        candidates.push(p);
                    } else {
                        unsupported.push(p);
                    }
                }
            }
        }
        candidates.sort();
        // Return the first valid candidate; delete invalid ones and keep
        // trying other fallbacks for the same video.
        let mut first_err: Option<ProxyError> = None;
        for cand in &candidates {
            match validate_audio_file(cand) {
                Ok(_) => {
                    for u in &unsupported {
                        let _ = fs::remove_file(u);
                    }
                    self.clean_video_leftovers(video_id);
                    self.enforce_cache_quota();
                    return Ok(cand.clone());
                }
                Err(e) => {
                    let _ = fs::remove_file(cand);
                    if first_err.is_none() {
                        first_err = Some(e);
                    }
                }
            }
        }
        // No valid audio: unsupported-suffix outputs (e.g. .m4a) are a
        // clean 415, not a generic 502; remove them and partials.
        let had_unsupported = !unsupported.is_empty();
        for u in &unsupported {
            let _ = fs::remove_file(u);
        }
        self.clean_video_leftovers(video_id);
        self.enforce_cache_quota();
        if !out.status.success() {
            let combined = String::from_utf8_lossy(&out.stderr).to_string()
                + &String::from_utf8_lossy(&out.stdout);
            let tail = combined
                .lines().rfind(|l| !l.trim().is_empty())
                .map(|l| l.to_string())
                .unwrap_or_else(|| format!("exit {}", out.status.code().unwrap_or(-1)));
            return Err(ProxyError::Extract(format!(
                "yt-dlp extraction failed for {video_id}: {tail}"
            )));
        }
        if had_unsupported {
            return Err(ProxyError::Unsupported(format!(
                "unsupported audio container for {video_id} (expected WebM/Ogg/MP3/WAV; raw M4A/AAC not allowed)"
            )));
        }
        Err(first_err.unwrap_or_else(|| {
            ProxyError::Extract(format!(
                "yt-dlp produced no audio file for {video_id}"
            ))
        }))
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

    /// Delete cached stream files; return freed byte count (successful
    /// removals only; failures are logged).
    pub fn clear_cache(&self) -> u64 {
        let mut freed = 0u64;
        if let Ok(entries) = fs::read_dir(&self.cache_dir) {
            for e in entries.flatten() {
                let p = e.path();
                if p.is_file() {
                    if self.file_in_use(&p) {
                        continue; // actively streaming; skip this round
                    }
                    let size = e.metadata().map(|m| m.len()).unwrap_or(0);
                    match fs::remove_file(&p) {
                        Ok(()) => freed += size,
                        Err(err) => {
                            (self.log)(&format!(
                                "could not delete cache file {}: {err}",
                                p.display()
                            ));
                        }
                    }
                }
            }
        }
        freed
    }
}

// ---------------------------------------------------------------------------
// HTTP server
// ---------------------------------------------------------------------------

/// Per-socket deadlines: a slow/idle client can never stall the pool.
const HEADER_READ_TIMEOUT: Duration = Duration::from_secs(5);
const SOCKET_WRITE_TIMEOUT: Duration = Duration::from_secs(10);
const MAX_HEADER_BYTES: usize = 64 * 1024;
const WORKER_THREADS: usize = 8;
const JOB_QUEUE: usize = 64;
/// Concurrent stream extractions (each buffers up to 64 MiB).
const MAX_CONCURRENT_STREAMS: usize = 4;

fn reason_phrase(status: u16) -> &'static str {
    match status {
        200 => "OK",
        400 => "Bad Request",
        401 => "Unauthorized",
        404 => "Not Found",
        413 => "Payload Too Large",
        415 => "Unsupported Media Type",
        502 => "Bad Gateway",
        503 => "Service Unavailable",
        _ => "",
    }
}

fn respond(
    stream: &mut TcpStream,
    status: u16,
    content_type: &str,
    content_length: usize,
    body: &[u8],
) {
    let head = format!(
        "HTTP/1.1 {status} {}\r\nContent-Type: {content_type}\r\nContent-Length: {content_length}\r\nConnection: close\r\n\r\n",
        reason_phrase(status)
    );
    let _ = stream.write_all(head.as_bytes());
    if !body.is_empty() {
        let _ = stream.write_all(body);
    }
    let _ = stream.flush();
}

fn json_respond(stream: &mut TcpStream, status: u16, body: &str) {
    respond(stream, status, "application/json", body.len(), body.as_bytes());
}

fn error_respond(stream: &mut TcpStream, status: u16, message: &str) {
    // Manual JSON escape (quotes/backslash/control).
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
    let body = format!("{{\"ok\": false, \"error\": \"{esc}\"}}");
    json_respond(stream, status, &body);
}

struct ParsedRequest {
    method: String,
    path: String,
    token: Option<String>,
}

/// Read and parse one request head (GET/HEAD only) under the socket's
/// read timeout. Returns None on timeout, EOF, or an oversized head so
/// the caller can simply drop the connection.
fn read_request(stream: &mut TcpStream) -> Option<ParsedRequest> {
    let mut buf: Vec<u8> = Vec::new();
    let mut chunk = [0u8; 4096];
    let head_end = loop {
        if let Some(pos) = buf
            .windows(4)
            .position(|w| w == b"\r\n\r\n")
        {
            break pos;
        }
        if buf.len() > MAX_HEADER_BYTES {
            return None;
        }
        match stream.read(&mut chunk) {
            Ok(0) | Err(_) => return None,
            Ok(n) => buf.extend_from_slice(&chunk[..n]),
        }
    };
    let text = String::from_utf8_lossy(&buf[..head_end]).to_string();
    let mut lines = text.lines();
    let first = lines.next()?;
    let mut parts = first.split_whitespace();
    let method = parts.next()?.to_string();
    let target = parts.next()?;
    parts.next()?;
    let path = target.split('?').next().unwrap_or("").to_string();
    let mut token = None;
    for line in lines {
        if let Some((name, value)) = line.split_once(':') {
            if name.trim().eq_ignore_ascii_case("X-Proxy-Token") {
                token = Some(value.trim().to_string());
            }
        }
    }
    Some(ParsedRequest {
        method,
        path,
        token,
    })
}

struct HandlerState {
    token: String,
    extractor: Arc<StreamExtractor>,
    log: LogFn,
}

/// Counting semaphore bounding concurrent stream extractions so a flood
/// of slow requests cannot exhaust threads/memory (each stream buffers
/// up to 64 MiB). Health checks bypass the semaphore.
struct Semaphore {
    state: Mutex<usize>,
    cvar: std::sync::Condvar,
    max: usize,
}

impl Semaphore {
    fn new(max: usize) -> Self {
        Self {
            state: Mutex::new(0),
            cvar: std::sync::Condvar::new(),
            max,
        }
    }

    fn acquire(&self, timeout: Duration) -> bool {
        let deadline = Instant::now() + timeout;
        let mut cur = self.state.lock().unwrap_or_else(|p| p.into_inner());
        loop {
            if *cur < self.max {
                *cur += 1;
                return true;
            }
            let now = Instant::now();
            if now >= deadline {
                return false;
            }
            let remaining = deadline - now;
            cur = match self.cvar.wait_timeout(cur, remaining) {
                Ok((guard, _)) => guard,
                Err(poisoned) => poisoned.into_inner().0,
            };
        }
    }

    fn release(&self) {
        let mut cur = self.state.lock().unwrap_or_else(|p| p.into_inner());
        *cur = cur.saturating_sub(1);
        self.cvar.notify_one();
    }
}

fn handle_conn(stream: TcpStream, state: &HandlerState, semaphore: &Semaphore) {
    let mut stream = stream;
    let _ = stream.set_read_timeout(Some(HEADER_READ_TIMEOUT));
    let _ = stream.set_write_timeout(Some(SOCKET_WRITE_TIMEOUT));
    let Some(req) = read_request(&mut stream) else {
        return;
    };
    let method = req.method.as_str();
    let path = req.path.as_str();
    (state.log)(&format!("{method} {path}"));

    if path == "/health" && matches!(method, "GET" | "HEAD") {
        json_respond(
            &mut stream,
            200,
            "{\"ok\": true, \"service\": \"ytm-3ds-proxy\"}",
        );
        return;
    }

    if let Some(video_id) = path.strip_prefix("/stream/") {
        if video_id.contains('/') || !matches!(method, "GET" | "HEAD") {
            error_respond(&mut stream, 404, "not found");
            return;
        }
        if !is_valid_video_id(video_id) {
            error_respond(&mut stream, 400, "invalid videoId");
            return;
        }
        // Authenticate BEFORE spending extraction/memory resources.
        let provided = req.token.as_deref().unwrap_or_default();
        if !token_matches(provided, &state.token) {
            error_respond(&mut stream, 401, "invalid proxy token");
            return;
        }
        let _guard = if semaphore.acquire(Duration::from_secs(5)) {
            Some(SemGuardClone(semaphore))
        } else {
            error_respond(&mut stream, 503, "proxy busy; try again shortly");
            return;
        };
        let result = state.extractor.extract_data(video_id);
        match result {
            Ok((data, kind)) => {
                let ct = content_type_for_kind(kind);
                let len = data.len();
                if method == "HEAD" {
                    respond(&mut stream, 200, ct, len, &[]);
                } else {
                    respond(&mut stream, 200, ct, len, &data);
                }
            }
            Err(e @ ProxyError::Unsupported(_)) => {
                (state.log)(&format!("stream {video_id} unsupported: {e}"));
                error_respond(&mut stream, 415, "unsupported audio container");
            }
            Err(e @ ProxyError::TooLarge(_)) => {
                (state.log)(&format!("stream {video_id} too large: {e}"));
                error_respond(&mut stream, 413, "audio too large");
            }
            Err(e) => {
                (state.log)(&format!("stream {video_id} failed: {e}"));
                error_respond(&mut stream, 502, "extraction failed");
            }
        }
        return;
    }

    error_respond(&mut stream, 404, "not found");
}

/// RAII release for the shared extraction semaphore.
struct SemGuardClone<'a>(&'a Semaphore);
impl Drop for SemGuardClone<'_> {
    fn drop(&mut self) {
        self.0.release();
    }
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
        self.handle.is_some() && self.running.load(Ordering::SeqCst)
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
        if let Some(stale) = self.handle.take() {
            // Previous server thread died; reap it without blocking forever.
            std::thread::spawn(move || {
                let _ = stale.join();
            });
            self.running.store(false, Ordering::SeqCst);
        }
        if self.token.len() < MIN_TOKEN_LEN {
            return Err(ProxyError::Extract(
                "proxy token missing or too short; regenerate a token".into(),
            ));
        }
        let addr = format!("{}:{}", self.host, self.port);
        let listener = TcpListener::bind(&addr)
            .map_err(|e| ProxyError::Extract(format!("could not bind {addr}: {e}")))?;
        listener
            .set_nonblocking(true)
            .map_err(|e| ProxyError::Extract(format!("could not configure listener: {e}")))?;
        self.bound_port = listener
            .local_addr()
            .map(|a| a.port())
            .unwrap_or(self.port);
        self.running.store(true, Ordering::SeqCst);
        let state = Arc::new(HandlerState {
            token: self.token.clone(),
            extractor: self.extractor.clone(),
            log: self.log.clone(),
        });
        // Fixed worker pool over a bounded job queue (no per-request spawn).
        let (job_tx, job_rx) = mpsc::sync_channel::<TcpStream>(JOB_QUEUE);
        let job_rx = Arc::new(Mutex::new(job_rx));
        let semaphore = Arc::new(Semaphore::new(MAX_CONCURRENT_STREAMS));
        let mut workers: Vec<JoinHandle<()>> = Vec::new();
        for _ in 0..WORKER_THREADS {
            let rx = job_rx.clone();
            let st = state.clone();
            let sem = semaphore.clone();
            let handle = std::thread::Builder::new()
                .spawn(move || loop {
                    let job = {
                        let guard = rx.lock().unwrap_or_else(|p| p.into_inner());
                        guard.recv()
                    };
                    match job {
                        Ok(stream) => handle_conn(stream, &st, &sem),
                        Err(_) => break, // channel closed: shutdown
                    }
                })
                .map_err(|e| {
                    ProxyError::Extract(format!("could not spawn proxy worker: {e}"))
                });
            match handle {
                Ok(h) => workers.push(h),
                Err(e) => {
                    drop(job_tx);
                    for h in workers {
                        std::thread::spawn(move || {
                            let _ = h.join();
                        });
                    }
                    self.running.store(false, Ordering::SeqCst);
                    return Err(e);
                }
            }
        }
        let running = self.running.clone();
        let log = self.log.clone();
        self.handle = Some(std::thread::spawn(move || {
            loop {
                if !running.load(Ordering::SeqCst) {
                    break;
                }
                match listener.accept() {
                    Ok((stream, _)) => {
                        let _ = stream.set_nonblocking(false);
                        match job_tx.try_send(stream) {
                            Ok(()) => {}
                            Err(mpsc::TrySendError::Full(mut stream)) => {
                                let _ = stream.set_write_timeout(Some(SOCKET_WRITE_TIMEOUT));
                                error_respond(&mut stream, 503, "proxy busy; try again shortly");
                            }
                            Err(mpsc::TrySendError::Disconnected(_)) => break,
                        }
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                        std::thread::sleep(Duration::from_millis(25));
                    }
                    Err(_) => {
                        std::thread::sleep(Duration::from_millis(25));
                    }
                }
            }
            drop(job_tx); // workers exit once the queue drains
            for h in workers {
                let _ = h.join();
            }
            running.store(false, Ordering::SeqCst);
            let _ = log;
        }));
        (self.log)(&format!("proxy listening on {}:{}", self.host, self.bound_port));
        Ok(())
    }

    pub fn stop(&mut self) {
        self.running.store(false, Ordering::SeqCst);
        if self.handle.is_none() {
            return;
        }
        // The accept loop polls the running flag (nonblocking listener),
        // so it exits within ~25 ms and releases the bound port.
        if let Some(h) = self.handle.take() {
            let (tx, rx) = std::sync::mpsc::channel::<()>();
            std::thread::spawn(move || {
                let _ = h.join();
                let _ = tx.send(());
            });
            if rx.recv_timeout(Duration::from_secs(3)).is_err() {
                (self.log)("proxy stop timed out; listener thread may still exit");
            }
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
    const TOKEN: &str = "test-token-123456";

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
        assert!(token_matches("test-token-123456", "test-token-123456"));
        assert!(!token_matches("test-token-123456", "test-token-654321"));
        assert!(!token_matches("", "test-token-123456"));
        // Fail closed: empty or too-short expected tokens never match.
        assert!(!token_matches("", ""));
        assert!(!token_matches("tok", "tok"));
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

    #[test]
    fn empty_token_start_rejected() {
        let dir = tmp_dir("emptytoken");
        let mut proxy = StreamProxy::with_extractor(
            "127.0.0.1",
            0,
            "",
            Arc::new(StreamExtractor::new(dir.clone())),
        );
        assert!(proxy.start().is_err());
        assert!(!proxy.is_running());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn head_matches_get_content_length() {
        use std::io::Write as _;
        let dir = tmp_dir("head");
        let fake = fake_extractor(&dir);
        let mut proxy =
            StreamProxy::with_extractor("127.0.0.1", 0, TOKEN, fake.extractor.clone());
        proxy.start().unwrap();
        let port = proxy.bound_port();
        // Raw HEAD request: headers must carry the GET length, body empty.
        let mut stream =
            std::net::TcpStream::connect(format!("127.0.0.1:{port}")).unwrap();
        write!(
            stream,
            "HEAD /stream/abc123XYZ_0 HTTP/1.1\r\nHost: localhost\r\nX-Proxy-Token: {TOKEN}\r\nConnection: close\r\n\r\n"
        )
        .unwrap();
        let mut raw = Vec::new();
        stream.read_to_end(&mut raw).unwrap();
        let text = String::from_utf8_lossy(&raw);
        let (head, body) = text.split_once("\r\n\r\n").unwrap();
        assert!(head.starts_with("HTTP/1.1 200"), "{head}");
        let cls: Vec<&str> = head
            .lines()
            .filter(|l| l.to_lowercase().starts_with("content-length:"))
            .collect();
        assert_eq!(cls.len(), 1, "exactly one Content-Length: {head}");
        assert_eq!(cls[0].split(':').nth(1).unwrap().trim(), WEBM.len().to_string());
        assert!(body.is_empty(), "HEAD body must be empty, got {body:?}");
        proxy.stop();
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn invalid_first_candidate_falls_back() {
        let dir = tmp_dir("fallback");
        let mut ex = StreamExtractor::new(dir.clone());
        ex.hook = Some(Arc::new(move |video_id: &str, cache_dir: &Path| {
            // Sorted order puts .mp3 before .webm; .mp3 holds M4A bytes.
            fs::write(cache_dir.join(format!("{video_id}.mp3")), M4A).unwrap();
            let webm = cache_dir.join(format!("{video_id}.webm"));
            fs::write(&webm, WEBM).unwrap();
            Ok(webm)
        }));
        let ex = Arc::new(ex);
        let got = ex.extract("abc123XYZ_0").unwrap();
        assert!(got.extension().unwrap() == "webm", "got {}", got.display());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn read_validated_enforces_cap() {
        let dir = tmp_dir("cap");
        let big = dir.join("big.webm");
        let mut f = fs::File::create(&big).unwrap();
        use std::io::Write as _;
        f.write_all(b"\x1a\x45\xdf\xa3").unwrap();
        f.set_len(MAX_STREAM_BYTES + 1).unwrap();
        drop(f);
        assert!(matches!(
            read_validated_audio(&big),
            Err(ProxyError::TooLarge(_))
        ));
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn idle_socket_does_not_block_health() {
        let dir = tmp_dir("idle");
        let fake = fake_extractor(&dir);
        let mut proxy =
            StreamProxy::with_extractor("127.0.0.1", 0, TOKEN, fake.extractor.clone());
        proxy.start().unwrap();
        let port = proxy.bound_port();
        // Hold an idle connection open without sending a request.
        let _idle = std::net::TcpStream::connect(format!("127.0.0.1:{port}")).unwrap();
        let started = Instant::now();
        let (status, _, _) = http_get(port, "/health", None);
        assert_eq!(status, 200);
        assert!(
            started.elapsed() < Duration::from_secs(2),
            "health blocked behind idle socket"
        );
        proxy.stop();
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn health_responds_while_extract_in_flight() {
        let dir = tmp_dir("slow");
        let mut ex = StreamExtractor::new(dir.clone());
        ex.hook = Some(Arc::new(move |video_id: &str, cache_dir: &Path| {
            std::thread::sleep(Duration::from_secs(2));
            let p = cache_dir.join(format!("{video_id}.webm"));
            fs::write(&p, WEBM).unwrap();
            Ok(p)
        }));
        let mut proxy =
            StreamProxy::with_extractor("127.0.0.1", 0, TOKEN, Arc::new(ex));
        proxy.start().unwrap();
        let port = proxy.bound_port();
        let started = Instant::now();
        let slow = std::thread::spawn(move || http_get(port, "/stream/abc123XYZ_0", Some(TOKEN)));
        std::thread::sleep(Duration::from_millis(300));
        let (status, _, _) = http_get(port, "/health", None);
        assert_eq!(status, 200, "/health must not block behind extraction");
        assert!(started.elapsed() < Duration::from_secs(2));
        let (sstatus, body, _) = slow.join().unwrap();
        assert_eq!(sstatus, 200);
        assert_eq!(body, WEBM);
        proxy.stop();
        let _ = fs::remove_dir_all(&dir);
    }
}

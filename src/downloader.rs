//! Offline SD sync: download WebM/Opus tracks (or MP3) with `yt-dlp`.
//!
//! * Destination is a folder chosen in the UI (e.g. `sdmc:/music/` on the
//!   PC side this is the SD card folder, e.g. `<SD>/3ds/ytm-3ds/music`).
//! * Filenames are sanitized for 3DS FAT SD cards: illegal chars become
//!   spaces, total length (incl. extension) is capped at 80 chars.
//! * Extraction is delegated to `yt-dlp`; this module never reimplements
//!   YouTube extraction.

use std::fmt;
use std::fs;
use std::io::Read as _;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;
use std::time::Duration;

use crate::proxy::{max_filesize_arg, run_with_timeout, sniff_audio_kind, ProxyError, YTDLP_FORMAT, MAX_STREAM_BYTES};

pub const MAX_FILENAME_CHARS: usize = 80;
pub const AUDIO_SUFFIXES: [&str; 5] = [".webm", ".opus", ".ogg", ".mp3", ".wav"];

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DownloadError(pub String);

impl fmt::Display for DownloadError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.0)
    }
}
impl std::error::Error for DownloadError {}

pub fn default_sd_music_dir(sd_root: &Path) -> PathBuf {
    sd_root.join("3ds").join("ytm-3ds").join("music")
}

fn is_illegal(c: char) -> bool {
    matches!(
        c,
        '<' | '>' | ':' | '"' | '/' | '\\' | '|' | '?' | '*' | '\u{7f}'
    ) || (c as u32) < 0x20
}

/// Sanitize a filename (stem + optional extension) for FAT SD cards.
///
/// Illegal chars become spaces, whitespace collapses, leading/trailing
/// dots/spaces trim. The total result (extension included) is capped at
/// 80 chars; the extension is preserved. Empty stems become `"track"`.
pub fn sanitize_filename(title: &str) -> String {
    sanitize_filename_capped(title, MAX_FILENAME_CHARS)
}

pub fn sanitize_filename_capped(title: &str, max_chars: usize) -> String {
    let raw = title.trim();
    // Split a trailing ".ext" (1-5 chars, no spaces) so it survives the cap.
    let (stem_part, ext_part): (&str, String) = match raw.rfind('.') {
        Some(i) if i > 0 && i < raw.len() - 1 => {
            let ext = &raw[i + 1..];
            // Extension must be plain [a-z0-9] (no separators, ADS colon,
            // wildcards, or controls) or it is dropped entirely.
            if ext.len() <= 5 && ext.chars().all(|c| c.is_ascii_alphanumeric()) {
                (&raw[..i], raw[i..].to_lowercase())
            } else {
                (raw, String::new())
            }
        }
        _ => (raw, String::new()),
    };
    let mut cleaned: String = stem_part
        .chars()
        .map(|c| if is_illegal(c) { ' ' } else { c })
        .collect();
    // Collapse whitespace runs to single spaces.
    let mut collapsed = String::with_capacity(cleaned.len());
    let mut prev_space = false;
    for c in cleaned.chars() {
        if c.is_whitespace() {
            if !prev_space {
                collapsed.push(' ');
            }
            prev_space = true;
        } else {
            collapsed.push(c);
            prev_space = false;
        }
    }
    cleaned = collapsed.trim().trim_matches(|c| c == '.' || c == ' ').to_string();
    if cleaned.is_empty() {
        cleaned = "track".to_string();
    }
    let budget = max_chars.saturating_sub(ext_part.len()).max(1);
    if cleaned.chars().count() > budget {
        cleaned = cleaned
            .chars()
            .take(budget)
            .collect::<String>()
            .trim_matches(|c| c == '.' || c == ' ')
            .to_string();
        if cleaned.is_empty() {
            cleaned = "track".to_string();
        }
    }
    // Windows reserved device names (CON, NUL, COM1, ...) cannot be files.
    {
        let upper = cleaned.to_ascii_uppercase();
        let reserved = matches!(
            upper.as_str(),
            "CON" | "PRN" | "AUX" | "NUL" | "CLOCK$"
        ) || (upper.len() == 4
            && ((upper.starts_with("COM") || upper.starts_with("LPT"))
                && upper.as_bytes()[3].is_ascii_digit()
                && upper.as_bytes()[3] != b'0'));
        if reserved {
            cleaned = format!("_{cleaned}");
        }
    }
    format!("{cleaned}{ext_part}")
}

/// Sanitize a path's file name (extension preserved, lowercased).
pub fn sanitize_path(path: &Path) -> PathBuf {
    let name = path
        .file_name()
        .map(|n| n.to_string_lossy().to_string())
        .unwrap_or_default();
    let sanitized = sanitize_filename(&name);
    match path.parent() {
        Some(p) => p.join(sanitized),
        None => PathBuf::from(sanitized),
    }
}

fn unique_path(path: &Path) -> PathBuf {
    if !path.exists() {
        return path.to_path_buf();
    }
    let stem = path
        .file_stem()
        .map(|s| s.to_string_lossy().to_string())
        .unwrap_or_default();
    let suffix = path
        .extension()
        .map(|s| format!(".{}", s.to_string_lossy().to_lowercase()))
        .unwrap_or_default();
    let parent = path.parent().map(|p| p.to_path_buf()).unwrap_or_default();
    for n in 2..1000 {
        let candidate = parent.join(format!("{stem} ({n}){suffix}"));
        if !candidate.exists() {
            return candidate;
        }
    }
    path.to_path_buf()
}

fn has_audio_suffix(path: &Path) -> bool {
    let ext = path
        .extension()
        .map(|x| x.to_string_lossy().to_lowercase())
        .unwrap_or_default();
    AUDIO_SUFFIXES.contains(&format!(".{ext}").as_str())
}

/// Validate a user-supplied download URL before it reaches yt-dlp:
/// https only, YouTube hosts only, no leading dash or embedded controls.
/// Returns the trimmed URL.
pub fn validate_download_url(url: &str) -> Result<String, DownloadError> {
    let url = url.trim();
    if url.is_empty() {
        return Err(DownloadError(
            "paste a YouTube Music song or playlist URL first".into(),
        ));
    }
    if url.starts_with('-') {
        return Err(DownloadError("URL must not start with '-'".into()));
    }
    if url.chars().any(|c| c.is_control() || c.is_whitespace()) {
        return Err(DownloadError("URL contains whitespace or control characters".into()));
    }
    let Some(rest) = url.strip_prefix("https://") else {
        return Err(DownloadError("URL must start with https://".into()));
    };
    let authority = rest
        .split(['/', '?', '#'])
        .next()
        .unwrap_or_default();
    if authority.contains('@') {
        return Err(DownloadError("URL must not contain credentials".into()));
    }
    let host = authority.split(':').next().unwrap_or_default().to_lowercase();
    let allowed = host == "music.youtube.com"
        || host == "youtube.com"
        || host == "www.youtube.com"
        || host == "youtu.be"
        || host.ends_with(".youtube.com");
    if !allowed {
        return Err(DownloadError(format!(
            "only YouTube Music URLs are supported (got host {host:?})"
        )));
    }
    Ok(url.to_string())
}

/// Check one downloaded file: nonempty, within the 64 MB cap, supported
/// audio magic bytes. Returns a short reason when invalid.
fn check_downloaded_file(path: &Path) -> Result<(), String> {
    let size = fs::metadata(path)
        .map(|m| m.len())
        .map_err(|e| format!("cannot stat: {e}"))?;
    if size == 0 {
        return Err("empty file".into());
    }
    if size > MAX_STREAM_BYTES {
        return Err(format!("oversized ({size} bytes, over 64 MB cap)"));
    }
    let mut head = Vec::new();
    let mut f = fs::File::open(path).map_err(|e| format!("cannot read: {e}"))?;
    f.by_ref()
        .take(12)
        .read_to_end(&mut head)
        .map_err(|e| format!("cannot read: {e}"))?;
    sniff_audio_kind(&head)
        .map(|_| ())
        .ok_or_else(|| "unsupported audio container".to_string())
}

/// Download a single track or playlist URL to `folder` via `yt-dlp`.
///
/// Runs in the caller's thread — the GUI calls this from a worker.
/// `log` receives progress lines. Setting `cancel` kills yt-dlp promptly.
pub fn download_tracks(
    url: &str,
    folder: &Path,
    log: &dyn Fn(&str),
    cancel: &AtomicBool,
) -> Result<Vec<PathBuf>, DownloadError> {
    let url = validate_download_url(url)?;
    fs::create_dir_all(folder)
        .map_err(|e| DownloadError(format!("could not create {}: {e}", folder.display())))?;
    // Download into an isolated staging subdir so pre-existing user files
    // in `folder` are never touched; validated outputs are moved over.
    let stamp = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    // Exclusive create (never follow a pre-planted symlink at a guessed path).
    let mut staging: Option<PathBuf> = None;
    for attempt in 0..4u128 {
        let candidate = folder.join(format!(
            ".ytm-staging-{}-{stamp}-{attempt}",
            std::process::id()
        ));
        match fs::create_dir(&candidate) {
            Ok(()) => {
                staging = Some(candidate);
                break;
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => {
                return Err(DownloadError(format!(
                    "could not create staging dir {}: {e}",
                    candidate.display()
                )))
            }
        }
    }
    let staging = staging.ok_or_else(|| {
        DownloadError("could not create a fresh staging directory".into())
    })?;
    if staging
        .symlink_metadata()
        .map(|m| m.file_type().is_symlink())
        .unwrap_or(false)
    {
        let _ = fs::remove_dir(&staging);
        return Err(DownloadError(
            "staging path is a symlink; refusing to use it".into(),
        ));
    }

    let template = staging
        .join("%(title)s.%(ext)s")
        .to_string_lossy()
        .to_string();
    let max_filesize = max_filesize_arg();
    let mut cmd = Command::new("yt-dlp");
    cmd.current_dir(&staging);
    cmd.args([
        "-f",
        YTDLP_FORMAT,
        "-o",
        &template,
        "--restrict-filenames",
        "--ignore-config",
        "--max-filesize",
        &max_filesize,
    ]);
    if !url.contains("list=") {
        cmd.arg("--no-playlist");
    }
    cmd.arg("--").arg(&url);
    log(&format!("downloading: {url}"));
    let run_result = run_with_timeout(&mut cmd, Duration::from_secs(3600), Some(cancel))
        .map_err(|e| match e {
            ProxyError::Extract(m) if m == "cancelled" => {
                DownloadError("download cancelled".into())
            }
            other => DownloadError(other.to_string()),
        });
    if let Err(e) = run_result {
        let _ = fs::remove_dir_all(&staging);
        return Err(e);
    }
    let out = run_result.expect("checked above");
    if cancel.load(std::sync::atomic::Ordering::SeqCst) {
        let _ = fs::remove_dir_all(&staging);
        return Err(DownloadError("download cancelled".into()));
    }
    if !out.status.success() {
        let combined = String::from_utf8_lossy(&out.stderr).to_string()
            + &String::from_utf8_lossy(&out.stdout);
        let tail = combined
            .lines().rfind(|l| !l.trim().is_empty())
            .unwrap_or("unknown error");
        // A partly failed playlist may still have produced valid files
        // in staging; fall through and report them.
        if list_existing(&staging)
            .iter()
            .any(|p| has_audio_suffix(p))
        {
            log(&format!("download finished with errors: {tail}"));
        } else {
            let _ = fs::remove_dir_all(&staging);
            return Err(DownloadError(format!("download failed: {tail}")));
        }
    }

    let mut downloaded = Vec::new();
    let mut skipped = 0usize;
    for path in list_existing(&staging) {
        if !has_audio_suffix(&path) {
            continue;
        }
        if let Err(reason) = check_downloaded_file(&path) {
            log(&format!(
                "skipping invalid file ({reason}): {}",
                path.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default()
            ));
            let _ = fs::remove_file(&path);
            skipped += 1;
            continue;
        }
        let file_name = path
            .file_stem()
            .map(|s| s.to_string_lossy().to_string())
            .unwrap_or_default();
        let ext = path
            .extension()
            .map(|s| s.to_string_lossy().to_string())
            .unwrap_or_default();
        let wanted = folder.join(sanitize_filename(&format!("{file_name}.{ext}")));
        let final_path = unique_path(&wanted);
        match fs::rename(&path, &final_path) {
            Ok(()) => {
                log(&format!("saved: {}", final_path.display()));
                downloaded.push(final_path);
            }
            Err(e) => {
                log(&format!(
                    "could not move downloaded file {} into {}: {e}",
                    path.display(),
                    folder.display()
                ));
                skipped += 1;
            }
        }
    }
    let _ = fs::remove_dir_all(&staging);
    downloaded.sort();
    if downloaded.is_empty() {
        return Err(DownloadError(format!(
            "yt-dlp finished but no valid new audio files appeared ({skipped} invalid/oversized skipped)"
        )));
    }
    Ok(downloaded)
}

fn list_existing(folder: &Path) -> Vec<PathBuf> {
    let mut out = Vec::new();
    if let Ok(entries) = fs::read_dir(folder) {
        for e in entries.flatten() {
            let p = e.path();
            if p.is_file() {
                out.push(p);
            }
        }
    }
    out.sort();
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn illegal_chars_and_whitespace() {
        assert_eq!(
            sanitize_filename("a/b:c*d?e\"f<g>h|i"),
            "a b c d e f g h i"
        );
        assert_eq!(sanitize_filename("  spaced   out  "), "spaced out");
        assert_eq!(sanitize_filename(""), "track");
        assert_eq!(sanitize_filename("..."), "track");
        // control chars become spaces
        assert_eq!(sanitize_filename("a\tb\nc"), "a b c");
    }

    #[test]
    fn max_80_chars_including_extension() {
        let cleaned = sanitize_filename(&"x".repeat(200));
        assert_eq!(cleaned.chars().count(), 80);
        let with_ext = sanitize_filename(&format!("{}.webm", "y".repeat(200)));
        assert!(with_ext.ends_with(".webm"), "{with_ext}");
        assert_eq!(with_ext.chars().count(), 80);
        let short = sanitize_filename("short name.mp3");
        assert_eq!(short, "short name.mp3");
    }

    #[test]
    fn sanitize_path_keeps_extension() {
        assert_eq!(sanitize_filename("bad:name?.webm"), "bad name.webm");
        let p = sanitize_path(&Path::new("some").join("bad|name*.webm"));
        assert_eq!(
            p.file_name().unwrap().to_string_lossy(),
            "bad name.webm"
        );
        let p2 = sanitize_path(Path::new("A|B.MP3"));
        assert_eq!(p2.file_name().unwrap().to_string_lossy(), "A B.mp3");
    }

    #[test]
    fn download_url_validation() {
        assert!(validate_download_url("https://music.youtube.com/watch?v=abc").is_ok());
        assert!(validate_download_url("https://music.youtube.com/playlist?list=PLx").is_ok());
        assert!(validate_download_url("https://www.youtube.com/watch?v=abc").is_ok());
        assert!(validate_download_url("https://youtu.be/abc123").is_ok());
        assert!(validate_download_url("--exec=calc").is_err());
        assert!(validate_download_url("-U").is_err());
        assert!(validate_download_url("http://music.youtube.com/watch?v=x").is_err());
        assert!(validate_download_url("https://127.0.0.1/admin").is_err());
        assert!(validate_download_url("https://evil-youtube.com/x").is_err());
        assert!(validate_download_url("https://youtube.com.evil.com/x").is_err());
        assert!(validate_download_url("").is_err());
        assert!(validate_download_url("https://user@music.youtube.com/x").is_err());
        assert!(validate_download_url("https://music.youtube.com/wa tch").is_err());
    }

    #[test]
    fn downloaded_file_magic_and_size_checks() {
        let dir = std::env::temp_dir().join(format!(
            "ytm3ds-dl-test-{}",
            std::process::id()
        ));
        fs::create_dir_all(&dir).unwrap();
        let good = dir.join("good.webm");
        fs::write(&good, b"\x1a\x45\xdf\xa3rest").unwrap();
        assert!(check_downloaded_file(&good).is_ok());
        let bad = dir.join("bad.mp3");
        fs::write(&bad, b"<html>nope</html>").unwrap();
        assert!(check_downloaded_file(&bad).is_err());
        let empty = dir.join("empty.mp3");
        fs::write(&empty, b"").unwrap();
        assert!(check_downloaded_file(&empty).is_err());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn default_sd_dir_shape() {
        assert_eq!(
            default_sd_music_dir(Path::new("E:/")),
            Path::new("E:/").join("3ds").join("ytm-3ds").join("music")
        );
    }
}

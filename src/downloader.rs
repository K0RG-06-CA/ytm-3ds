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
use std::path::{Path, PathBuf};
use std::process::Command;

use crate::proxy::{YTDLP_FORMAT, MAX_STREAM_BYTES};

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
            if ext.len() <= 5 && !ext.contains(char::is_whitespace) && !ext.contains('/') {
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

/// Download a single track or playlist URL to `folder` via `yt-dlp`.
///
/// Runs in the caller's thread — the GUI calls this from a worker.
/// `log` receives progress lines.
pub fn download_tracks(
    url: &str,
    folder: &Path,
    log: &dyn Fn(&str),
) -> Result<Vec<PathBuf>, DownloadError> {
    let url = url.trim();
    if url.is_empty() {
        return Err(DownloadError(
            "paste a YouTube Music song or playlist URL first".into(),
        ));
    }
    fs::create_dir_all(folder)
        .map_err(|e| DownloadError(format!("could not create {}: {e}", folder.display())))?;
    let before: Vec<PathBuf> = list_existing(folder);

    let template = folder
        .join("%(title)s.%(ext)s")
        .to_string_lossy()
        .to_string();
    let mut cmd = Command::new("yt-dlp");
    cmd.args(["-f", YTDLP_FORMAT, "-o", &template, "--restrict-filenames"]);
    if !url.contains("list=") {
        cmd.arg("--no-playlist");
    }
    cmd.arg(url);
    log(&format!("downloading: {url}"));
    let out = cmd.output().map_err(|e| {
        DownloadError(format!(
            "yt-dlp is not installed; run: pip install -U yt-dlp ({e})"
        ))
    })?;
    if !out.status.success() {
        let combined = String::from_utf8_lossy(&out.stderr).to_string()
            + &String::from_utf8_lossy(&out.stdout);
        let tail = combined
            .lines()
            .filter(|l| !l.trim().is_empty())
            .last()
            .unwrap_or("unknown error");
        return Err(DownloadError(format!("download failed: {tail}")));
    }

    let mut downloaded = Vec::new();
    for path in list_existing(folder) {
        if before.iter().any(|b| same_path(b, &path)) {
            continue;
        }
        if !has_audio_suffix(&path) {
            continue;
        }
        let size = fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
        if size > MAX_STREAM_BYTES {
            log(&format!("skipping oversized file (>64 MB): {}", path.display()));
            continue;
        }
        let mut final_path = unique_path(&sanitize_path(&path));
        if final_path != path {
            if let Err(e) = fs::rename(&path, &final_path) {
                log(&format!("could not sanitize {}: {e}", path.display()));
                final_path = path.clone();
            }
        }
        log(&format!("saved: {}", final_path.display()));
        downloaded.push(final_path);
    }
    downloaded.sort();
    if downloaded.is_empty() {
        return Err(DownloadError(
            "yt-dlp finished but no new audio files appeared in the folder".into(),
        ));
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

fn same_path(a: &Path, b: &Path) -> bool {
    match (fs::canonicalize(a), fs::canonicalize(b)) {
        (Ok(x), Ok(y)) => x == y,
        _ => a == b,
    }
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
    fn default_sd_dir_shape() {
        assert_eq!(
            default_sd_music_dir(Path::new("E:/")),
            Path::new("E:/").join("3ds").join("ytm-3ds").join("music")
        );
    }
}

"""Offline SD sync: download WebM/Opus tracks + optional .lrc lyrics.

* Destination defaults to ``<SD-ROOT>/3ds/ytm-3ds/music/`` or a folder
  chosen in the UI.
* Filenames are sanitized (Windows-safe) and capped at 80 characters.
* Lyrics come from ``https://lrclib.net/api/get`` (synced lyrics become
  the ``.lrc`` sidecar next to the audio file).
"""

from __future__ import annotations

import json
import re
import subprocess
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Callable, Optional

from .proxy import MAX_STREAM_BYTES, YTDLP_FORMAT, ytdlp_command

LRCLIB_API = "https://lrclib.net/api/get"
MAX_FILENAME_CHARS = 80
AUDIO_SUFFIXES = {".webm", ".opus", ".ogg", ".mp3", ".wav", ".m4a"}
_ILLEGAL_CHARS_RE = re.compile(r'[<>:"/\\|?*\x00-\x1f\x7f]')
_WHITESPACE_RE = re.compile(r"\s+")


def default_sd_music_dir(sd_root: Path | str) -> Path:
    """``<SD-ROOT>/3ds/ytm-3ds/music`` — where the 3DS player looks."""
    return Path(sd_root) / "3ds" / "ytm-3ds" / "music"


def sanitize_filename(title: str, max_chars: int = MAX_FILENAME_CHARS) -> str:
    """Windows-safe filename stem, capped at ``max_chars`` characters."""
    cleaned = _ILLEGAL_CHARS_RE.sub(" ", title or "")
    cleaned = _WHITESPACE_RE.sub(" ", cleaned).strip()
    cleaned = cleaned.strip(". ")
    if not cleaned:
        cleaned = "track"
    if len(cleaned) > max_chars:
        cleaned = cleaned[:max_chars].strip(". ")
    return cleaned or "track"


def sanitize_path(path: Path, max_chars: int = MAX_FILENAME_CHARS) -> Path:
    """Return ``path`` with its stem sanitized (extension preserved)."""
    return path.with_name(sanitize_filename(path.stem, max_chars) + path.suffix.lower())


class DownloadError(Exception):
    """Download failed in a user-fixable way."""


ProgressCallback = Callable[[str], None]


def _unique_path(path: Path) -> Path:
    if not path.exists():
        return path
    stem, suffix, parent = path.stem, path.suffix, path.parent
    for n in range(2, 1000):
        candidate = parent / f"{stem} ({n}){suffix}"
        if not candidate.exists():
            return candidate
    return path


def download_tracks(
    url: str,
    folder: Path | str,
    log: Optional[ProgressCallback] = None,
    fetch_lyrics: bool = True,
) -> list[Path]:
    """Download a song/playlist URL to ``folder``; return audio paths.

    Runs in the caller's thread — the GUI calls this from a worker.
    """
    log = log or (lambda _msg: None)
    url = url.strip()
    if not url:
        raise DownloadError("paste a YouTube Music song or playlist URL first")
    cmd = ytdlp_command()
    if cmd is None:
        raise DownloadError("yt-dlp is not installed; run: pip install -U yt-dlp")

    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    before = {p.resolve() for p in folder.iterdir() if p.is_file()}

    template = str(folder / "%(title)s.%(ext)s")
    argv = [
        *cmd,
        "-f", YTDLP_FORMAT,
        "-o", template,
        "--restrict-filenames",
        "--no-playlist",  # single-song URLs; playlists: caller drops this? no —
        url,
    ]
    # Playlists: --no-playlist would silently fetch only the first entry,
    # so rebuild without it when the URL names a list.
    if "list=" in url:
        argv = [a for a in argv if a != "--no-playlist"]

    log(f"downloading: {url}")
    try:
        proc = subprocess.run(argv, capture_output=True, text=True, timeout=1800, check=False)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise DownloadError(f"yt-dlp failed to run: {exc}") from exc
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip().splitlines()
        tail = detail[-1] if detail else f"exit {proc.returncode}"
        raise DownloadError(f"download failed: {tail}")

    downloaded: list[Path] = []
    for path in sorted(folder.iterdir()):
        if not path.is_file() or path.resolve() in before:
            continue
        if path.suffix.lower() not in AUDIO_SUFFIXES:
            continue
        if path.stat().st_size > MAX_STREAM_BYTES:
            log(f"skipping oversized file (>64 MB): {path.name}")
            continue
        renamed = _unique_path(sanitize_path(path))
        if renamed != path:
            path.rename(renamed)
            path = renamed
        downloaded.append(path)
        log(f"saved: {path.name}")

    if fetch_lyrics:
        for audio in downloaded:
            lyrics_path = audio.with_suffix(".lrc")
            if lyrics_path.is_file():
                continue
            lyrics = fetch_lyrics_for_file(audio)
            if lyrics:
                lyrics_path.write_text(lyrics, encoding="utf-8")
                log(f"lyrics: {lyrics_path.name}")

    if not downloaded:
        raise DownloadError("yt-dlp finished but no new audio files appeared in the folder")
    return downloaded


# ---------------------------------------------------------------------------
# LRCLIB lyrics
# ---------------------------------------------------------------------------

def fetch_lrclib(
    track_name: str,
    artist_name: str = "",
    duration: Optional[int] = None,
    timeout: float = 15.0,
    user_agent: str = "YTM-3DS Companion (https://github.com/)",
) -> Optional[str]:
    """Return synced (preferred) or plain lyrics from LRCLIB, else None."""
    if not track_name.strip():
        return None
    params = {"track_name": track_name.strip()}
    if artist_name.strip():
        params["artist_name"] = artist_name.strip()
    if duration:
        params["duration"] = str(int(duration))
    url = f"{LRCLIB_API}?{urllib.parse.urlencode(params)}"
    request = urllib.request.Request(url, headers={"User-Agent": user_agent})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            payload = json.loads(response.read().decode("utf-8", errors="replace"))
    except (urllib.error.URLError, urllib.error.HTTPError, ValueError, OSError):
        return None
    if not isinstance(payload, dict):
        return None
    synced = payload.get("syncedLyrics")
    if isinstance(synced, str) and synced.strip():
        return synced.strip()
    plain = payload.get("plainLyrics")
    if isinstance(plain, str) and plain.strip():
        return plain.strip()
    return None


def fetch_lyrics_for_file(audio_path: Path) -> Optional[str]:
    """Best-effort lyrics lookup from a ``Title`` or ``Artist - Title`` stem."""
    stem = audio_path.stem.strip()
    if " - " in stem:
        artist, title = stem.split(" - ", 1)
        return fetch_lrclib(title.strip(), artist.strip())
    return fetch_lrclib(stem)
